#include "cry/script.hpp"

#include <windows.h>
#include <psapi.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace xm::cry {
namespace {

// Lua 5.1, as the base library calls it.
struct LuaState;
using Reader = const char* (*)(LuaState*, void*, std::size_t*);
using LuaLoad = int (*)(LuaState*, Reader, void*, const char*);
using LuaPcall = int (*)(LuaState*, int, int, int);
using LuaToLString = const char* (*)(LuaState*, int, std::size_t*);
using LuaSetTop = void (*)(LuaState*, int);
// The script system's Update; rdx, r8 and r9 passed on as they came, whatever its real parameters.
using Update = void (*)(void*, void*, void*, void*);

constexpr std::size_t kUpdateSlot = 1;       // after the destructor, as in CryEngine's IScriptSystem
constexpr std::size_t kStateOffset = 0x10;   // CScriptSystem's lua_State* (seen in its functions: [rcx+0x10])
constexpr std::uint8_t kLuaThreadType = 8;   // LUA_TTHREAD, the lua_State's own type byte at +8

struct Job {
    std::string text;
    std::string out;
    bool devMode = false; // run with the engine's dev mode on (its cheat-protected commands allowed), then back
    bool ok = false;
    bool started = false; // taken by the main thread: it runs to its end
    bool done = false;
};

LuaLoad g_load = nullptr;
LuaPcall g_pcall = nullptr;
LuaToLString g_toLString = nullptr;
LuaSetTop g_setTop = nullptr;
Update g_original = nullptr;
std::atomic<bool> g_updated{false};
std::atomic<DWORD> g_mainThread{0};
std::mutex g_mutex;
std::condition_variable g_doneSignal;
std::deque<std::shared_ptr<Job>> g_queue;

// ---- The loaded image

struct Image {
    std::uintptr_t base = 0;
    std::vector<std::span<const std::uint8_t>> code, data; // executable sections; the others with initialized data

    bool inCode(std::uintptr_t address) const { return within(code, address, 1); }
    // Whether [address, address + size) lies in one data section: what is read around a match stays in it.
    bool inData(std::uintptr_t address, std::size_t size) const { return within(data, address, size); }

    static bool within(const std::vector<std::span<const std::uint8_t>>& sections, std::uintptr_t address, std::size_t size)
    {
        for (const auto& s : sections) {
            const auto begin = reinterpret_cast<std::uintptr_t>(s.data());
            if (address >= begin && address + size <= begin + s.size())
                return true;
        }
        return false;
    }
};

// Whether every page of [begin, begin + size) can be read: a protected module (a packer, anti-tamper) may keep sections
// unreadable, and the searches below read them whole.
bool readable(const std::uint8_t* begin, std::size_t size)
{
    for (const std::uint8_t* at = begin; at < begin + size;) {
        MEMORY_BASIC_INFORMATION region{};
        constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
        if (!VirtualQuery(at, &region, sizeof(region)) || region.State != MEM_COMMIT || !(region.Protect & kRead) ||
            (region.Protect & PAGE_GUARD))
            return false;
        at = static_cast<const std::uint8_t*>(region.BaseAddress) + region.RegionSize;
    }
    return true;
}

Image image(HMODULE module)
{
    Image out{reinterpret_cast<std::uintptr_t>(module)};
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(out.base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(out.base + section->VirtualAddress),
                                                  std::min<DWORD>(section->Misc.VirtualSize, section->SizeOfRawData));
        if (!readable(bytes.data(), bytes.size()))
            continue;
        if (section->Characteristics & IMAGE_SCN_MEM_EXECUTE)
            out.code.push_back(bytes);
        else if (section->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)
            out.data.push_back(bytes);
    }
    return out;
}

// Each place in the image's data where `bytes` appear (8-aligned places only when `aligned`).
std::vector<std::uintptr_t> findData(const Image& image, std::span<const std::uint8_t> bytes, bool aligned)
{
    std::vector<std::uintptr_t> out;
    for (const auto& s : image.data) {
        if (s.size() < bytes.size())
            continue;
        const std::uint8_t* at = s.data();
        const std::uint8_t* end = s.data() + s.size() - bytes.size() + 1;
        while ((at = std::search(at, end, bytes.begin(), bytes.end())) != end) {
            if (!aligned || reinterpret_cast<std::uintptr_t>(at) % 8 == 0)
                out.push_back(reinterpret_cast<std::uintptr_t>(at));
            ++at;
        }
    }
    return out;
}

std::vector<std::uintptr_t> findPointer(const Image& image, std::uintptr_t value)
{
    std::uint8_t bytes[8];
    std::memcpy(bytes, &value, 8);
    return findData(image, bytes, true);
}

std::vector<std::uintptr_t> findText(const Image& image, std::string_view text)
{
    const std::string zeroEnded(text.data(), text.size() + 1);
    return findData(image, std::span(reinterpret_cast<const std::uint8_t*>(zeroEnded.data()), zeroEnded.size()), false);
}

// The functions a function calls directly (E8 rel32), in order, up to its first ret; a tail jump (E9) counts as its
// last call.
std::vector<std::uintptr_t> callsOf(const Image& image, std::uintptr_t function)
{
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    std::vector<std::uintptr_t> calls;
    std::uintptr_t at = function;
    for (int i = 0; i < 200 && image.inCode(at); ++i) {
        const auto* code = reinterpret_cast<const std::uint8_t*>(at);
        ZydisDecodedInstruction instruction{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, code, 16, &instruction)))
            break;
        if ((code[0] == 0xE8 || code[0] == 0xE9) && instruction.length == 5) {
            std::int32_t relative = 0;
            std::memcpy(&relative, code + 1, 4);
            calls.push_back(at + 5 + relative);
            if (code[0] == 0xE9)
                break;
        }
        if (instruction.mnemonic == ZYDIS_MNEMONIC_RET || instruction.mnemonic == ZYDIS_MNEMONIC_INT3)
            break;
        at += instruction.length;
    }
    return calls;
}

// The function Lua's base library registers under `name` (its luaL_Reg entry: name pointer, then function pointer),
// within `near` bytes of the entry `around` when given (the same table).
std::uintptr_t baseFunction(const Image& image, std::string_view name, std::uintptr_t around, std::uintptr_t* entryOut = nullptr)
{
    for (const std::uintptr_t text : findText(image, name))
        for (const std::uintptr_t entry : findPointer(image, text)) {
            if ((around && (entry + 0x400 < around || entry > around + 0x400)) || !image.inData(entry, 16))
                continue;
            const std::uintptr_t function = *reinterpret_cast<const std::uintptr_t*>(entry + 8);
            if (image.inCode(function)) {
                if (entryOut)
                    *entryOut = entry;
                return function;
            }
        }
    return 0;
}

// The Lua functions, from what the base library's loadstring, pcall and next call:
//     luaB_loadstring: luaL_checklstring, luaL_optlstring, lua_load (luaL_loadbuffer inlined)
//     luaL_checklstring: lua_tolstring first
//     luaB_pcall: luaL_checkany, lua_pcall, lua_insert
//     luaB_next: luaL_checktype, lua_settop, lua_next
std::string findLua(const Image& image)
{
    std::uintptr_t table = 0;
    const std::uintptr_t loadstring = baseFunction(image, "loadstring", 0, &table);
    if (!loadstring)
        return "no Lua base library (loadstring)";
    const std::uintptr_t pcall = baseFunction(image, "pcall", table), next = baseFunction(image, "next", table);
    if (!pcall || !next)
        return "Lua base library incomplete (pcall, next)";
    const auto load = callsOf(image, loadstring), protect = callsOf(image, pcall), step = callsOf(image, next);
    if (load.size() < 3 || protect.size() < 2 || step.size() < 2)
        return std::format("Lua functions not recognized ({} {} {} calls)", load.size(), protect.size(), step.size());
    const auto check = callsOf(image, load[0]);
    if (check.empty())
        return "lua_tolstring not found";
    for (const std::uintptr_t f : {load[2], protect[1], step[1], check[0]})
        if (!image.inCode(f))
            return "Lua functions outside the code";
    g_load = reinterpret_cast<LuaLoad>(load[2]);
    g_pcall = reinterpret_cast<LuaPcall>(protect[1]);
    g_setTop = reinterpret_cast<LuaSetTop>(step[1]);
    g_toLString = reinterpret_cast<LuaToLString>(check[0]);
    return "";
}

// The virtual table of the class whose RTTI name is `mangled` (".?AVCScriptSystem@@"), at offset 0 in its objects:
// type descriptor (name at +16), complete object locator (signature 1, offset 0, type descriptor's RVA at +12, its own
// RVA at +20), then the table, right after a pointer to the locator.
std::uintptr_t vtableOf(const Image& image, std::string_view mangled)
{
    for (const std::uintptr_t name : findText(image, mangled)) {
        const auto descriptor = static_cast<std::uint32_t>(name - 16 - image.base);
        for (const std::uintptr_t at : findData(image, std::span(reinterpret_cast<const std::uint8_t*>(&descriptor), 4), false)) {
            const std::uintptr_t locator = at - 12;
            if (!image.inData(locator, 24))
                continue;
            const auto* words = reinterpret_cast<const std::uint32_t*>(locator);
            if (locator % 4 || words[0] != 1 || words[1] != 0 || words[5] != locator - image.base)
                continue;
            for (const std::uintptr_t slot : findPointer(image, locator))
                if (image.inData(slot, 16) && image.inCode(*reinterpret_cast<const std::uintptr_t*>(slot + 8)))
                    return slot + 8;
        }
    }
    return 0;
}

// ---- The engine's dev mode: what lets its cheat-protected console commands and variables ([VF_CHEAT]) work, as the
// game's -devmode argument would. Set only while one chunk runs, on the main thread: no frame of the game sees it.

std::uintptr_t g_systemVtable = 0; // CSystem's
std::size_t g_devModeOffset = 0;   // its dev-mode flag (m_bInDevMode), 0 when not found
std::uint8_t* g_devMode = nullptr; // that flag, in the CSystem the script system holds (main thread only)

// Each place in the code that loads `target`'s address: lea r64, [rip + disp32] (REX.W 8D, mod 00, r/m 101).
std::vector<std::uintptr_t> codeReferences(const Image& image, std::uintptr_t target)
{
    std::vector<std::uintptr_t> out;
    for (const auto& s : image.code)
        for (std::size_t i = 0; i + 7 <= s.size(); ++i) {
            if ((s[i] != 0x48 && s[i] != 0x4C) || s[i + 1] != 0x8D || (s[i + 2] & 0xC7) != 0x05)
                continue;
            std::int32_t displacement = 0;
            std::memcpy(&displacement, s.data() + i + 3, 4);
            const auto at = reinterpret_cast<std::uintptr_t>(s.data() + i);
            if (at + 7 + displacement == target)
                out.push_back(at);
        }
    return out;
}

// The dev-mode flag's offset in CSystem. The engine reads its "-devmode" and "-nodevmode" arguments by name, then gives
// the answer to CSystem::SetDevMode(this, bool), the next call:
//     test dl, dl / jz +7 / mov byte ptr [rcx + was], 1 / mov [rcx + flag], dl / ret
std::size_t findDevModeOffset(const Image& image)
{
    static constexpr int kAny = -1; // a displacement's byte
    static constexpr int kSetDevMode[] = {0x84, 0xD2, 0x74, 0x07, 0xC6, 0x81, kAny, kAny, kAny, kAny, 0x01, 0x88, 0x91, kAny, kAny, kAny, kAny, 0xC3};
    constexpr std::size_t kFlagAt = 13; // the second mov's displacement: the flag
    const auto matches = [](const std::uint8_t* code) {
        for (std::size_t i = 0; i < std::size(kSetDevMode); ++i)
            if (kSetDevMode[i] != kAny && code[i] != kSetDevMode[i])
                return false;
        return true;
    };
    for (const std::uintptr_t text : findText(image, "nodevmode"))
        for (const std::uintptr_t reference : codeReferences(image, text))
            for (const std::uintptr_t call : callsOf(image, reference)) {
                const auto* code = reinterpret_cast<const std::uint8_t*>(call);
                if (!image.inCode(call) || !image.inCode(call + std::size(kSetDevMode) - 1) || !matches(code))
                    continue;
                std::uint32_t flag = 0;
                std::memcpy(&flag, code + kFlagAt, 4);
                return flag;
            }
    return 0;
}

// The dev-mode flag of the CSystem the script system points to (its ISystem, among its first members).
std::uint8_t* devModeFlag(void* scriptSystem)
{
    if (g_devMode || !g_systemVtable || !g_devModeOffset)
        return g_devMode;
    constexpr std::size_t kMembers = 0x200; // bytes of CScriptSystem looked through (its ISystem: +0x98 in one game)
    for (std::size_t at = 0; at < kMembers; at += 8) {
        const auto pointer = *reinterpret_cast<const std::uintptr_t*>(static_cast<const std::uint8_t*>(scriptSystem) + at);
        const auto* object = reinterpret_cast<const std::uint8_t*>(pointer);
        if (pointer % 8 == 0 && readable(object, g_devModeOffset + 1) && *reinterpret_cast<const std::uintptr_t*>(object) == g_systemVtable)
            return g_devMode = reinterpret_cast<std::uint8_t*>(pointer) + g_devModeOffset;
    }
    return nullptr;
}

// ---- Running chunks

struct Chunk {
    const std::string* text;
    bool given = false;
};

const char* readChunk(LuaState*, void* user, std::size_t* size)
{
    auto* chunk = static_cast<Chunk*>(user);
    if (chunk->given) {
        *size = 0;
        return nullptr;
    }
    chunk->given = true;
    *size = chunk->text->size();
    return chunk->text->data();
}

// One chunk, on the main thread: loaded, called, its one result (or the error) read as text and popped.
void execute(void* scriptSystem, LuaState* lua, Job& job)
{
    std::uint8_t* const devMode = job.devMode ? devModeFlag(scriptSystem) : nullptr;
    if (job.devMode && !devMode) {
        job.out = "the engine's dev mode was not found";
        return;
    }
    const std::uint8_t was = devMode ? *devMode : 0;
    if (devMode)
        *devMode = 1;
    Chunk chunk{&job.text};
    const int loaded = g_load(lua, readChunk, &chunk, "=pausewand");
    const int status = loaded == 0 ? g_pcall(lua, 0, 1, 0) : loaded;
    std::size_t length = 0;
    const char* text = g_toLString(lua, -1, &length);
    job.out = text ? std::string(text, length) : std::string(status ? "error without a message" : "");
    job.ok = status == 0;
    g_setTop(lua, -2);
    if (devMode)
        *devMode = was;
}

void runQueued(void* scriptSystem)
{
    auto* lua = *reinterpret_cast<LuaState**>(static_cast<std::uint8_t*>(scriptSystem) + kStateOffset);
    if (!lua || reinterpret_cast<const std::uint8_t*>(lua)[8] != kLuaThreadType)
        return;
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard lock(g_mutex);
            if (g_queue.empty())
                return;
            job = g_queue.front();
            job->started = true;
        }
        execute(scriptSystem, lua, *job); // still queued meanwhile: a caller giving up waits for it rather than leaving
        {
            std::lock_guard lock(g_mutex);
            g_queue.pop_front();
            job->done = true;
        }
        g_doneSignal.notify_all();
    }
}

void hookedUpdate(void* self, void* a, void* b, void* c)
{
    g_original(self, a, b, c);
    g_mainThread = GetCurrentThreadId();
    g_updated = true;
    runQueued(self);
}

std::string installIn(HMODULE module)
{
    const Image found = image(module);
    const std::uintptr_t vtable = vtableOf(found, ".?AVCScriptSystem@@");
    if (!vtable)
        return "no CScriptSystem";
    if (const std::string error = findLua(found); !error.empty())
        return error;
    auto* slot = reinterpret_cast<void**>(vtable + kUpdateSlot * 8);
    DWORD protection = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &protection))
        return "the script system's table cannot be written";
    g_original = reinterpret_cast<Update>(*slot);
    g_systemVtable = vtableOf(found, ".?AVCSystem@@"); // without either, only the dev-mode chunks fail
    g_devModeOffset = g_systemVtable ? findDevModeOffset(found) : 0;
    std::atomic_ref(*slot).store(reinterpret_cast<void*>(&hookedUpdate)); // one aligned write
    VirtualProtect(slot, 8, protection, &protection);
    return "";
}

} // namespace

std::string install(const char* module)
{
    static std::mutex installing;
    std::lock_guard lock(installing);
    if (g_original)
        return "";
    if (module && *module) {
        const HMODULE handle = GetModuleHandleA(module);
        return handle ? installIn(handle) : std::format("{} is not loaded", module);
    }
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes))
        return "the process's modules cannot be listed";
    std::string last = "no CScriptSystem in any module";
    for (DWORD i = 0; i < bytes / sizeof(HMODULE); ++i) {
        const std::string error = installIn(modules[i]);
        if (error.empty())
            return "";
        if (error != "no CScriptSystem")
            last = error;
    }
    return last;
}

bool ready()
{
    return g_original && g_updated;
}

std::string wrap(std::string_view chunk)
{
    // The chunk's own lines keep their numbers in error messages: the function starts on its first line.
    return std::format("local r = (function() {}\nend)() if r == nil then return '' end return tostring(r)", chunk);
}

bool devModeFound()
{
    return g_devModeOffset != 0;
}

bool run(std::string_view chunk, std::string& out, int timeoutMs, bool devMode)
{
    if (!g_original) {
        out = "no script system hooked";
        return false;
    }
    if (GetCurrentThreadId() == g_mainThread) { // it would wait for itself
        out = "run from the game's main thread";
        return false;
    }
    auto job = std::make_shared<Job>();
    job->text = wrap(chunk);
    job->devMode = devMode;
    std::unique_lock lock(g_mutex);
    g_queue.push_back(job);
    if (!g_doneSignal.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return job->done; })) {
        if (!job->started) { // not started (no update since: a loading screen, the game closing): dropped
            std::erase(g_queue, job);
            out = std::format("no script update within {} ms (a loading screen?)", timeoutMs);
            return false;
        }
        g_doneSignal.wait(lock, [&] { return job->done; }); // under way: it ends soon
    }
    out = job->out;
    return job->ok;
}

} // namespace xm::cry
