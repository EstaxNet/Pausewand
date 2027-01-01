// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "cry/script.hpp"

#include "core/executable.hpp"
#include "core/guarded.hpp"
#include "core/own_memory.hpp"

#include <windows.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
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
    std::function<void()> native; // when set, run instead of the Lua text
    std::string text;
    std::string out;
    bool devMode = false; // run with the engine's dev mode on (its cheat-protected commands allowed), then back
    std::optional<unsigned> stalls; // when set, not run once g_stalls is another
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
std::atomic<unsigned> g_stalls{0}; // raised before the queued chunks run
std::mutex g_mutex;
std::condition_variable g_doneSignal;
std::deque<std::shared_ptr<Job>> g_queue;
LuaState* g_lua = nullptr; // the state chunks run in, set before each queued job (main thread only)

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
    for (const IMAGE_SECTION_HEADER& section : executable::sections(out.base)) {
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(out.base + section.VirtualAddress),
                                                  std::min<DWORD>(section.Misc.VirtualSize, section.SizeOfRawData));
        if (!readable(bytes.data(), bytes.size()))
            continue;
        if (section.Characteristics & IMAGE_SCN_MEM_EXECUTE)
            out.code.push_back(bytes);
        else if (section.Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)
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

// A decoder for the game's code (x64).
ZydisDecoder x64Decoder()
{
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    return decoder;
}

// The functions a function calls directly (E8 rel32), in order, up to its first ret; a tail jump (E9) counts as its
// last call.
std::vector<std::uintptr_t> callsOf(const Image& image, std::uintptr_t function)
{
    constexpr int kMostInstructions = 200; // no ret by then: not one of the short functions looked at
    const ZydisDecoder decoder = x64Decoder();
    std::vector<std::uintptr_t> calls;
    std::uintptr_t at = function;
    for (int i = 0; i < kMostInstructions && image.inCode(at); ++i) {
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

// ---- Spawning as the engine's own spawners do (an engine whose characters have souls, XGen AI). Its spawners queue
// requests that one function runs: it spawns the entity, gives it its soul (guidSharedSoulId, an instance of it,
// soulPool, difficulty in its Properties) and starts its AI. An entity spawned by the script system's SpawnEntity gets
// no AI: it stands still. The request's layout, as read in the function and in the requests the spawners make:
//     +0x00 +0x08 +0x28 +0x30 +0x68   strings (CryString: a pointer to text after a 12-byte header), soulPool at +0x68
//     +0x10 the soul's GUID   +0x20 its instance (32 bits)   +0x24 difficulty   +0x40 position   +0x58 1.0
//     +0x5D +0x5E 1 (flags the spawners give)   +0x70 2   +0x78 a done-callback (std::function; target at +0xB0)
//     +0xB8 SEntitySpawnParams: class +0xD0, layer name +0xE0, name +0xF0, flags +0xF8 +0xFC, position +0x108,
//           rotation +0x114, scale +0x124

std::uintptr_t g_spawnRequest = 0;     // the function a spawner's request runs through, 0 when not found
std::uintptr_t g_entityClassVtable = 0; // CEntityClass's

constexpr std::size_t kRequestSize = 0x160;
// Where the request's fields are (the layout above).
namespace field {
constexpr std::size_t kStrings[] = {0x00, 0x08, 0x28, 0x30, 0x68}; // soulPool among them (+0x68): all empty
constexpr std::size_t kSoul = 0x10, kInstance = 0x20, kDifficulty = 0x24, kPosition = 0x40, kOne = 0x58;
constexpr std::size_t kFlagA = 0x5D, kFlagB = 0x5E, kKind = 0x70;
// SEntitySpawnParams, from +0xB8
constexpr std::size_t kClass = 0xD0, kLayer = 0xE0, kName = 0xF0, kFlags = 0xF8, kFlagsExtended = 0xFC;
constexpr std::size_t kSpawnPosition = 0x108, kRotationW = 0x120, kScale = 0x124;
} // namespace field

// A static empty CryString, as the engine's own: reference count -1 (never freed), length 0, room 0, then the text.
struct EmptyString {
    std::int32_t references = -1, length = 0, room = 0;
    char text[4] = {};
};
const EmptyString g_emptyString;

// The function that refers to both strings: where the request's soul properties are written.
std::uintptr_t findSpawnRequest(const Image& image)
{
    std::vector<std::uintptr_t> pools;
    for (const std::uintptr_t text : findText(image, "soulPool"))
        for (const std::uintptr_t reference : codeReferences(image, text))
            pools.push_back(reference);
    for (const std::uintptr_t text : findText(image, "sharedSoulInstanceId"))
        for (const std::uintptr_t reference : codeReferences(image, text)) {
            DWORD64 base = 0;
            const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(reference, &base, nullptr);
            if (!function)
                continue;
            const std::uintptr_t begin = base + function->BeginAddress, end = base + function->EndAddress;
            if (std::ranges::any_of(pools, [&](std::uintptr_t pool) { return pool >= begin && pool < end; }))
                return begin;
        }
    return 0;
}

// "f9418bb6-2f37-48f9-bae9-5a382aaa3533" as stored (its first three fields little-endian); nullopt for anything else.
std::optional<std::array<std::uint8_t, 16>> guidBytes(std::string_view text)
{
    std::string hex;
    for (const char c : text)
        if (c != '-')
            hex += c;
    if (hex.size() != 32 || text.size() != 36)
        return std::nullopt;
    std::array<std::uint8_t, 16> plain{};
    for (std::size_t i = 0; i < 16; ++i) {
        const auto [end, error] = std::from_chars(hex.data() + i * 2, hex.data() + i * 2 + 2, plain[i], 16);
        if (error != std::errc())
            return std::nullopt;
    }
    std::array<std::uint8_t, 16> out = plain;
    std::reverse(out.begin(), out.begin() + 4);
    std::reverse(out.begin() + 4, out.begin() + 6);
    std::reverse(out.begin() + 6, out.begin() + 8);
    return out;
}

// ---- The engine's RPG parameters (its rpg_param table: "BaseCarryLimit" 90...): read at start into a structure
// the code reads them from, each at an offset of its own. A table mod changes them before that; here they are found
// where the code reads them, and changed while the game runs (they take effect at the next computation).
Image g_image; // the module hooked, kept for the searches done later (rpgParam)
std::mutex g_paramsLock;
std::uintptr_t g_paramsGlobal = 0; // the global holding the structure's address, once found: read at each use, the
                                    // structure may be made again (a save loaded)
std::unordered_map<std::string, std::size_t> g_paramOffsets;

// The offset the engine registers `name` at: after the code loads the name, the first "mov r9d, imm32" (41 B9) gives it.
std::optional<std::size_t> paramOffset(std::string_view name)
{
    constexpr int kWithin = 24; // instructions after the name: its registration call's arguments are set by then
    const ZydisDecoder decoder = x64Decoder();
    for (const std::uintptr_t text : findText(g_image, name))
        for (const std::uintptr_t reference : codeReferences(g_image, text)) { // a longer name's end has none
            std::uintptr_t at = reference;
            for (int i = 0; i < kWithin && g_image.inCode(at + 15); ++i) {
                const auto* code = reinterpret_cast<const std::uint8_t*>(at);
                ZydisDecodedInstruction instruction{};
                if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, code, 15, &instruction)))
                    break;
                if (code[0] == 0x41 && code[1] == 0xB9 && instruction.length == 6) {
                    std::uint32_t offset = 0;
                    std::memcpy(&offset, code + 2, 4);
                    return offset;
                }
                at += instruction.length;
            }
        }
    return std::nullopt;
}

// The structure: a global pointer the code loads (mov rax, [rip+disp32]: 48 8B 05) right before reading [rax+offset]
// as a float (into an XMM register). Read as a float only: other objects are read at the same offsets for other things
// (one game's: a game object read at BaseCarryLimit's, as an int). The global, 0 when none or several: a small offset
// read the same way in unrelated objects is no proof of which one it is.
std::uintptr_t paramsGlobal(std::size_t offset)
{
    std::uintptr_t found = 0;
    const ZydisDecoder decoder = x64Decoder();
    for (const auto& section : g_image.code)
        for (std::size_t i = 0; i + 7 + 15 <= section.size(); ++i) {
            if (section[i] != 0x48 || section[i + 1] != 0x8B || section[i + 2] != 0x05)
                continue;
            const auto at = reinterpret_cast<std::uintptr_t>(section.data() + i);
            std::int32_t displacement = 0;
            std::memcpy(&displacement, section.data() + i + 3, 4);
            ZydisDecodedInstruction next{};
            ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, section.data() + i + 7, 15, &next, operands)))
                continue;
            bool reads = false, asFloat = false;
            for (ZyanU8 k = 0; k < next.operand_count_visible; ++k) {
                reads |= operands[k].type == ZYDIS_OPERAND_TYPE_MEMORY && operands[k].mem.base == ZYDIS_REGISTER_RAX &&
                         operands[k].mem.index == ZYDIS_REGISTER_NONE && operands[k].mem.disp.value == static_cast<ZyanI64>(offset);
                asFloat |= operands[k].type == ZYDIS_OPERAND_TYPE_REGISTER && operands[k].reg.value >= ZYDIS_REGISTER_XMM0 &&
                           operands[k].reg.value <= ZYDIS_REGISTER_XMM31;
            }
            reads &= asFloat;
            const std::uintptr_t global = at + 7 + displacement;
            // in .data's zero-filled tail, beyond what Image keeps: given by the code, readable is check enough
            if (!reads || global % 8 != 0 || !readable(reinterpret_cast<const std::uint8_t*>(global), 8))
                continue;
            if (found && found != global)
                return 0;
            found = global;
        }
    return found;
}

// Each pointer-sized place of the image's writable memory, its zero-filled end included.
template <typename Visit>
void eachWritablePlace(const Visit& visit)
{
    constexpr std::size_t kPlace = sizeof(std::uintptr_t);
    for (const IMAGE_SECTION_HEADER& section : executable::sections(g_image.base)) {
        const std::uintptr_t begin = g_image.base + section.VirtualAddress, end = begin + section.Misc.VirtualSize;
        if (!(section.Characteristics & IMAGE_SCN_MEM_WRITE) || !readable(reinterpret_cast<const std::uint8_t*>(begin), end - begin))
            continue;
        for (std::uintptr_t at = begin; at + kPlace <= end; at += kPlace)
            visit(at);
    }
}

// The virtual table of class `name` (RTTI, without its marks): 0 when none, nothing hooked yet included.
std::uintptr_t tableOfClass(const std::string& name)
{
    return vtableOf(g_image, ".?AV" + name + "@@");
}

// The object of class `name` kept in the image's writable memory: 0 when none or several.
std::uintptr_t onlyObject(const std::string& name)
{
    const std::uintptr_t vtable = tableOfClass(name);
    if (!vtable)
        return 0;
    std::uintptr_t found = 0;
    std::size_t count = 0;
    eachWritablePlace([&](std::uintptr_t at) {
        if (*reinterpret_cast<const std::uintptr_t*>(at) == vtable)
            found = at, ++count;
    });
    return count == 1 ? found : 0;
}

// Where the image's writable memory keeps a pointer to the one object, out of the image, whose virtual table is `vtable`:
// 0 when none, or when several objects have it.
std::uintptr_t onlyPointer(std::uintptr_t vtable)
{
    std::uintptr_t found = 0, object = 0;
    bool several = false;
    eachWritablePlace([&](std::uintptr_t at) {
        const std::uintptr_t to = *reinterpret_cast<const std::uintptr_t*>(at);
        if (!own_memory::couldPoint(to) || g_image.inData(to, sizeof(to)) || own_memory::readPointer(to) != vtable)
            return;
        several |= object && object != to;
        found = at, object = to;
    });
    return several ? 0 : found;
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
bool runChunk(LuaState* lua, const std::string& source, std::string& out)
{
    Chunk chunk{&source};
    const int loaded = g_load(lua, readChunk, &chunk, "=pausewand");
    const int status = loaded == 0 ? g_pcall(lua, 0, 1, 0) : loaded;
    std::size_t length = 0;
    const char* text = g_toLString(lua, -1, &length);
    out = text ? std::string(text, length) : std::string(status ? "error without a message" : "");
    g_setTop(lua, -2);
    return status == 0;
}

void execute(void* scriptSystem, LuaState* lua, Job& job)
{
    if (job.stalls && *job.stalls != g_stalls) {
        job.out = "the game stalled meanwhile (a load?)";
        return;
    }
    if (job.native) {
        job.ok = guarded(job.native);
        return;
    }
    std::uint8_t* const devMode = job.devMode ? devModeFlag(scriptSystem) : nullptr;
    if (job.devMode && !devMode) {
        job.out = "the engine's dev mode was not found";
        return;
    }
    const std::uint8_t was = devMode ? *devMode : 0;
    if (devMode)
        *devMode = 1;
    job.ok = runChunk(lua, job.text, job.out);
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
        g_lua = lua;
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
    constexpr ULONGLONG kStallMs = 1500; // a load within a region: 2.8 s in one game
    static ULONGLONG left = 0;           // when the last update was over, our chunks included (main thread only)
    g_original(self, a, b, c);
    if (left && GetTickCount64() - left > kStallMs)
        ++g_stalls;
    g_mainThread = GetCurrentThreadId();
    g_updated = true;
    runQueued(self);
    left = GetTickCount64();
}

// A virtual table's entry replaced, by one aligned write: false when its page cannot be written.
bool writeSlot(void** slot, void* function)
{
    DWORD protection = 0;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection))
        return false;
    std::atomic_ref(*slot).store(function);
    VirtualProtect(slot, sizeof(*slot), protection, &protection);
    return true;
}

// ---- A flag's owner and holder, learnt from the game's own question about it: the function that answers it is
// replaced while one chunk runs, and passes every question on (the game's other threads ask meanwhile).

using AskFlag = bool (*)(void*, std::uint64_t, void*);
using SetFlag = void (*)(void*, bool, std::uint64_t, void*);
struct FlagAsked {
    void* holder = nullptr;
    std::uint64_t owner = 0;
    void* flag = nullptr;
};
std::atomic<AskFlag> g_askFlag{nullptr}; // the game's own
FlagAsked g_flagAsked;                   // main thread only

bool askedFlag(void* holder, std::uint64_t owner, void* flag)
{
    if (GetCurrentThreadId() == g_mainThread)
        g_flagAsked = {holder, owner, flag};
    return g_askFlag.load()(holder, owner, flag);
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
    g_original = reinterpret_cast<Update>(*slot);
    g_image = found;
    g_systemVtable = vtableOf(found, ".?AVCSystem@@"); // without either, only the dev-mode chunks fail
    g_entityClassVtable = vtableOf(found, ".?AVCEntityClass@@"); // without these, only spawning fails
    g_spawnRequest = g_entityClassVtable ? findSpawnRequest(found) : 0;
    g_devModeOffset = g_systemVtable ? findDevModeOffset(found) : 0;
    if (!writeSlot(slot, reinterpret_cast<void*>(&hookedUpdate))) {
        g_original = nullptr;
        return "the script system's table cannot be written";
    }
    return "";
}

} // namespace

std::uintptr_t classTable(const std::string& name)
{
    return tableOfClass(name);
}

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
    const std::vector<HMODULE> modules = executable::modules();
    if (modules.empty())
        return "the process's modules cannot be listed";
    std::string last = "no CScriptSystem in any module";
    for (const HMODULE library : modules) {
        const std::string error = installIn(library);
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

// `job` queued for the game's main thread and waited for; false when no script update took it in time (a loading screen,
// the game closing): dropped. One under way is waited out: it ends soon.
static bool ranInTime(const std::shared_ptr<Job>& job, int timeoutMs)
{
    std::unique_lock lock(g_mutex);
    g_queue.push_back(job);
    const auto done = [&] { return job->done; };
    if (g_doneSignal.wait_for(lock, std::chrono::milliseconds(timeoutMs), done))
        return true;
    if (!job->started) {
        std::erase(g_queue, job);
        return false;
    }
    g_doneSignal.wait(lock, done);
    return true;
}

bool runNative(std::function<void()> work, int timeoutMs)
{
    if (!g_original || GetCurrentThreadId() == g_mainThread)
        return false;
    auto job = std::make_shared<Job>();
    job->native = std::move(work);
    return ranInTime(job, timeoutMs) && job->ok;
}

float* rpgParam(std::string_view name)
{
    std::lock_guard lock(g_paramsLock);
    const std::string key(name);
    auto known = g_paramOffsets.find(key);
    if (known == g_paramOffsets.end()) {
        const auto offset = paramOffset(name);
        if (!offset)
            return nullptr;
        known = g_paramOffsets.emplace(key, *offset).first;
    }
    // One structure holds them all, but the code reads only some right after loading it (BaseCarryLimit: never):
    // found through any parameter met so far.
    for (auto it = g_paramOffsets.begin(); !g_paramsGlobal && it != g_paramOffsets.end(); ++it)
        g_paramsGlobal = paramsGlobal(it->second);
    if (!g_paramsGlobal)
        return nullptr;
    const auto structure = *reinterpret_cast<const std::uintptr_t*>(g_paramsGlobal);
    if (!structure || structure % 4 != 0 || !readable(reinterpret_cast<const std::uint8_t*>(structure), known->second + 4))
        return nullptr;
    return reinterpret_cast<float*>(structure + known->second);
}

std::string holdObject(const std::string& name, std::size_t offset, std::optional<std::uint64_t> value)
{
    static std::map<std::pair<std::string, std::size_t>, std::uint64_t> owns; // main thread only, as the writes
    const std::uintptr_t object = onlyObject(name); // on this thread: it reads the library's whole data, a frame held up otherwise
    std::string failed = "no script update within 3 s";
    const bool ran = runNative([&] {
        auto* const at = reinterpret_cast<std::uint64_t*>(object + offset);
        if (!object || !readable(reinterpret_cast<const std::uint8_t*>(at), sizeof(*at))) {
            failed = "no object, or several, of class " + name;
            return;
        }
        failed.clear();
        const auto own = owns.find({name, offset});
        if (value && own == owns.end())
            owns.emplace(std::pair{name, offset}, *at);
        if (value)
            *at = *value;
        else if (own != owns.end()) {
            *at = own->second;
            owns.erase(own);
        }
    });
    return ran ? failed : failed.empty() ? "the write failed" : failed;
}

std::optional<bool> objectHolds(const std::string& name, std::size_t offset)
{
    using namespace std::chrono_literals;
    constexpr auto kSearchEvery = 10s; // the object may be made after the first question, or kept elsewhere since
    struct Known {
        std::uintptr_t vtable = 0, pointer = 0;
        std::optional<std::chrono::steady_clock::time_point> searched;
    };
    static std::map<std::string, Known> all; // the calling thread's only
    Known& known = all[name];
    const auto objectNow = [&]() -> std::uintptr_t { // where the pointer lies, 0 when it is no such object (freed)
        const auto object = known.pointer ? own_memory::readPointer(known.pointer) : std::nullopt;
        return object && own_memory::readPointer(*object) == known.vtable ? *object : 0;
    };
    std::uintptr_t object = objectNow();
    if (const auto now = std::chrono::steady_clock::now(); !object && (!known.searched || now - *known.searched >= kSearchEvery)) {
        known.searched = now;
        if (!known.vtable)
            known.vtable = tableOfClass(name);
        // None found: the place known is kept, the engine may put its next object there.
        if (const std::uintptr_t pointer = known.vtable ? onlyPointer(known.vtable) : 0)
            known.pointer = pointer;
        object = objectNow();
    }
    if (!object)
        return std::nullopt;
    const auto held = own_memory::readAs<std::uint64_t>(object + offset);
    return held ? std::optional(*held != 0) : std::nullopt;
}

std::string setFlag(const std::string& name, std::size_t ask, std::size_t set, std::string_view chunk, bool on)
{
    const std::uintptr_t vtable = tableOfClass(name); // on this thread, as holdObject's search
    if (!vtable)
        return "no class " + name;
    auto** const asks = reinterpret_cast<void**>(vtable + ask);
    auto** const sets = reinterpret_cast<void**>(vtable + set);
    for (void** slot : {asks, sets})
        if (!g_image.inData(reinterpret_cast<std::uintptr_t>(slot), sizeof(*slot)) || !g_image.inCode(reinterpret_cast<std::uintptr_t>(*slot)))
            return "no such function in class " + name;
    const std::string question = wrap(chunk);
    const auto own = reinterpret_cast<AskFlag>(*asks);
    std::string failed = "no script update within 3 s";
    runNative([&] { // dropped, or faulted: `failed` keeps why
        g_flagAsked = {};
        g_askFlag = own;
        if (!writeSlot(asks, reinterpret_cast<void*>(&askedFlag))) {
            failed = "the table of class " + name + " cannot be written";
            return;
        }
        std::string out;
        failed = "the question failed";
        const bool asked = runChunk(g_lua, question, out);
        writeSlot(asks, reinterpret_cast<void*>(own));
        const FlagAsked it = g_flagAsked;
        if (!asked || !it.holder) {
            failed = asked ? "the Lua asked class " + name + " for no flag" : out;
            return;
        }
        failed = "the call failed";
        // shortcut: off lowers a flag the game had raised itself meanwhile, keep its own state apart if a quest ever suffers of it
        reinterpret_cast<SetFlag>(*sets)(it.holder, on, it.owner, it.flag);
        failed = own(it.holder, it.owner, it.flag) == on ? "" : "the game did not take it";
    });
    // The question faulted: the game's function was not put back, and every later try would refuse ours.
    if (std::atomic_ref(*asks).load() == reinterpret_cast<void*>(&askedFlag))
        writeSlot(asks, reinterpret_cast<void*>(own));
    return failed;
}

bool spawnFound()
{
    return g_spawnRequest != 0;
}

std::uintptr_t entityClassOf(std::uintptr_t entity)
{
    constexpr std::size_t kMembers = 0x100; // bytes of the entity looked through (its class: +0x20 in one game)
    const auto* members = reinterpret_cast<const std::uint8_t*>(entity);
    if (!g_entityClassVtable || !readable(members, kMembers))
        return 0;
    for (std::size_t at = 0; at < kMembers; at += 8) {
        const auto pointer = *reinterpret_cast<const std::uintptr_t*>(members + at);
        if (pointer % 8 == 0 && readable(reinterpret_cast<const std::uint8_t*>(pointer), 8) &&
            *reinterpret_cast<const std::uintptr_t*>(pointer) == g_entityClassVtable)
            return pointer;
    }
    return 0;
}

std::string spawnLikeSpawners(std::uintptr_t entityClass, std::string_view soul, float x, float y, float z, const std::string& name)
{
    if (!g_spawnRequest)
        return "the engine's spawn request was not found";
    const auto guid = guidBytes(soul);
    if (!guid)
        return "not a soul GUID: " + std::string(soul);
    alignas(16) std::array<std::uint8_t, kRequestSize> request{};
    const auto put = [&](std::size_t at, auto value) { std::memcpy(request.data() + at, &value, sizeof(value)); };
    const auto empty = reinterpret_cast<std::uintptr_t>(g_emptyString.text);
    for (const std::size_t at : field::kStrings)
        put(at, empty);
    put(field::kLayer, empty);
    std::memcpy(request.data() + field::kSoul, guid->data(), guid->size());
    static std::atomic<std::uint32_t> instance{static_cast<std::uint32_t>(GetTickCount64()) | 0x100000};
    put(field::kInstance, instance.fetch_add(0x9E3779B1)); // an instance of its own, as each spawned animal has
    put(field::kDifficulty, 0.0f);
    const std::array<float, 3> place{x, y, z}; // copied whole by put (a C array would decay to a pointer)
    put(field::kPosition, place);
    put(field::kOne, 1.0f);
    request[field::kFlagA] = request[field::kFlagB] = 1;
    put(field::kKind, std::uint32_t{2});
    put(field::kClass, entityClass);
    put(field::kName, reinterpret_cast<std::uintptr_t>(name.c_str()));
    put(field::kFlags, std::uint32_t{0x01000000}); // as the spawners give them
    put(field::kFlagsExtended, std::uint32_t{0x80});
    put(field::kSpawnPosition, place);
    put(field::kRotationW, 1.0f); // rotation: none
    const std::array<float, 3> scale{1, 1, 1};
    put(field::kScale, scale);
    using Request = void (*)(void*, void*);
    const auto run = reinterpret_cast<Request>(g_spawnRequest);
    if (!runNative([&] { run(nullptr, request.data()); }))
        return "the engine's spawn request failed, or no script update within 3 s";
    return "";
}

bool devModeFound()
{
    return g_devModeOffset != 0;
}

unsigned stalls()
{
    return g_stalls;
}

static bool runChunkOf(const std::shared_ptr<Job>& job, std::string& out, int timeoutMs)
{
    if (!g_original) {
        out = "no script system hooked";
        return false;
    }
    if (GetCurrentThreadId() == g_mainThread) { // it would wait for itself
        out = "run from the game's main thread";
        return false;
    }
    if (!ranInTime(job, timeoutMs)) {
        out = std::format("no script update within {} ms (a loading screen?)", timeoutMs);
        return false;
    }
    out = job->out;
    return job->ok;
}

bool run(std::string_view chunk, std::string& out, int timeoutMs, bool devMode)
{
    auto job = std::make_shared<Job>();
    job->text = wrap(chunk);
    job->devMode = devMode;
    return runChunkOf(job, out, timeoutMs);
}

bool runBefore(unsigned asked, std::string_view chunk, std::string& out)
{
    constexpr int kWaitMs = 3000; // as run()'s
    auto job = std::make_shared<Job>();
    job->text = wrap(chunk);
    job->stalls = asked;
    return runChunkOf(job, out, kWaitMs);
}

} // namespace xm::cry
