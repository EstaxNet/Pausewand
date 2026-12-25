// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/engine.hpp"

#include "core/detour.hpp"
#include "core/path_text.hpp"
#include "core/read_number.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace xm::red4 {
namespace {

// ---- The engine's layout (REDengine 4, as RED4ext.SDK describes it) -------------------------------------------------

constexpr std::uintptr_t kClassParent = 0x10;      // a class: its parent class
constexpr int kMostParents = 64;                   // a deeper class chain: not one (a wrong pointer)
constexpr std::uintptr_t kClassProps = 0x28;       // its properties (array pointer)
constexpr std::uintptr_t kClassPropCount = 0x34;   // and their count (u32)
constexpr std::uintptr_t kClassFuncs = 0x48;       // its functions (array pointer)
constexpr std::uintptr_t kClassFuncCount = 0x54;   // and their count (u32)
constexpr std::uintptr_t kClassSize = 0x68;        // an object's size (u32)
constexpr std::uintptr_t kClassStatics = 0x58;     // its static functions (array pointer)
constexpr std::uintptr_t kClassStaticCount = 0x64; // and their count (u32)
constexpr std::uintptr_t kWeatherSystem = 0x40;    // the weather's script interface: the world's weather system
constexpr std::uintptr_t kWeatherCycle = 0x8C;     // the weather system: it cycles its weathers itself (bool)
constexpr std::uintptr_t kFuncShortName = 0x10;    // a function object: its short name ("GetPlayer")
constexpr std::uintptr_t kFuncReturn = 0x18;       // its return value's property (none: no return)
constexpr std::uintptr_t kFuncParams = 0x28;       // its parameters (array of properties)
constexpr std::uintptr_t kFuncParamCount = 0x34;   // and their count (u32)
constexpr std::uintptr_t kFuncFlags = 0xA8;        // its flags (u32): RED4ext's CBaseFunction::Flags
constexpr std::uint32_t kFlagNative = 1 << 0;      // native: run by ExecuteNative, else by ExecuteScripted
constexpr std::uint32_t kFlagStatic = 1 << 1;      // static: called without an object
constexpr std::uintptr_t kPropName = 0x08;         // a property (CProperty): its name; its type at 0
constexpr std::uintptr_t kPropOffset = 0x20;       // where its value is (u32)
constexpr std::uintptr_t kPropFlags = 0x28;        // its flags (u32)
constexpr std::uint32_t kPropScripted = 0x20;      // a script's property: its value in the instance's value holder
constexpr std::uintptr_t kInstanceClass = 0x30;    // an instance (IScriptable): its class
constexpr std::uintptr_t kInstanceValues = 0x38;   // and its value holder, its scripted properties' values
constexpr std::size_t kObjectGetType = 0x08;      // an engine object (ISerializable): GetType(), its class
constexpr std::size_t kTypeGetSize = 0x10;         // a type (rtti::IType): GetSize()
constexpr std::size_t kTypeDestruct = 0x40;        // Destruct(void* value)
constexpr std::size_t kTypeAssign = 0x50;          // Assign(void* to, const void* from): a copy, references counted
constexpr std::size_t kTypeGetKind = 0x20;         // GetType(): its kind (RED4ext's ERTTIType)
constexpr std::uint64_t kKindEnum = 5;             // an enum's kind: held in plain bytes, nothing owned
constexpr std::uint64_t kKindHandle = 9;           // a handle's kind (a strong one): what "new <Class>" fills
constexpr std::uint64_t kKindWeakHandle = 10;    // a weak handle's kind (wref<>)
// The other types held in plain bytes, by name: what set writes.
constexpr std::string_view kPlainTypes[] = {"Bool",   "Int8",   "Uint8", "Int16",  "Uint16", "Int32",
                                            "Uint32", "Int64", "Uint64", "Float", "Double", "CName"};
constexpr std::uintptr_t kEnumNames = 0x28;        // an enum (CEnum): its values' names (array pointer)
constexpr std::uintptr_t kEnumCount = 0x34;        // their count (u32)
constexpr std::uintptr_t kEnumValues = 0x38;       // their values (int64 each)
constexpr std::uint32_t kMaxEnumValues = 4096;     // more than this: not an enum
constexpr std::size_t kRegistryGetType = 0x00;     // the registry (CRTTISystem): GetType(CName)
constexpr std::size_t kRegistryGetClass = 0x10;    // GetClass(CName)
constexpr std::size_t kRegistryGlobals = 0x48;     // GetGlobalFunctions(DynArray&)
constexpr std::size_t kInstanceGetSystem = 0x08;   // the game instance: GetSystem(type)
constexpr std::uintptr_t kEngineFramework = 0x348; // the game engine: its framework
constexpr std::uintptr_t kFrameworkInstance = 0x10; // the framework: the game instance
constexpr std::uint32_t kMaxParams = 32;           // more parameters than this: no function's (a wrong object)
constexpr float kFixedPointOne = 131072;           // a WorldPosition's coordinate: its metres times this, whole
constexpr std::size_t kTransformOrientation = 0x10; // a WorldTransform: its orientation after its position
constexpr std::size_t kValueSize = 64;             // an argument's room
constexpr std::size_t kResultSize = 0x1000;        // a result's room: a larger type (its GetSize) is refused

// The address file's ids (RED4ext.SDK's AddressHashes.hpp) of the engine's functions used here.
struct Addresses {
    std::uintptr_t stackVtable = 0, executeNative = 0, executeScripted = 0, registry = 0, engine = 0, stringCtor = 0, onTick = 0;
    std::uintptr_t weatherByName = 0, weatherByIndex = 0; // the world's weather system's own: none, no weather rows
    std::uintptr_t tweakDb = 0; // game::data::GetTweakDB: none, no catalog (unless tweakDbGlobal)
    std::uintptr_t tweakDbGlobal = 0; // where the game keeps its TweakDB's pointer, when GetTweakDB is not named
    std::uintptr_t createInstance = 0, handleCtor = 0; // an object made, and its handle: none, no "new" argument
};
Addresses g_at;

// Their ids in the address file: RED4ext.SDK's AddressHashes.hpp, Codeware's AddressLib for the weather's.
constexpr std::uint32_t kIdStackVtable = 0x349A0EE1;     // CStack_vtbl
constexpr std::uint32_t kIdExecuteNative = 0xE1321AEB;   // CBaseFunction_ExecuteNative
constexpr std::uint32_t kIdExecuteScripted = 0xE1F920D6; // CBaseFunction_ExecuteScripted
constexpr std::uint32_t kIdRegistry = 0x4A610F64;        // CRTTISystem_Get
constexpr std::uint32_t kIdGameEngine = 0x97F209D6;      // CGameEngine
constexpr std::uint32_t kIdStringCtor = 0xC81F0AAB;      // CString_ctor_str
constexpr std::uint32_t kIdCreateInstance = 0x5A800F1D; // CClass_CreateInstance
constexpr std::uint32_t kIdHandleCtor = 0xBA0C115D;      // Handle_ctor
constexpr std::uint32_t kIdWeatherByName = 2334794340;   // RuntimeSystemWeather_SetWeatherByName
constexpr std::uint32_t kIdWeatherByIndex = 2987664085;  // RuntimeSystemWeather_SetWeatherByIndex

// The game's executable as loaded: its base, and its headers (sections, size).
std::uintptr_t imageBase()
{
    return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
}

const IMAGE_NT_HEADERS64* imageHeaders()
{
    const std::uintptr_t base = imageBase();
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}

std::pair<std::uintptr_t, std::uintptr_t> image()
{
    return {imageBase(), imageBase() + imageHeaders()->OptionalHeader.SizeOfImage};
}

bool inImage(std::uintptr_t at)
{
    const auto [first, last] = image();
    return at >= first && at < last;
}

// The entry holding `key` in the address file's text: its section and offset made an address of the running game.
std::uintptr_t entryAddress(const std::string& text, const std::string& key)
{
    const std::size_t at = text.find(key);
    const std::size_t end = at == std::string::npos ? at : text.find('}', at);
    const std::size_t offsetAt = at == std::string::npos ? at : text.find("\"offset\": \"", at);
    if (offsetAt == std::string::npos || offsetAt > end)
        return 0;
    // "0001:00A3F1C0": its section, then its offset in it. Written otherwise (a game's update), no address.
    unsigned section = 0;
    std::uintptr_t offset = 0;
    const std::string_view place = std::string_view(text).substr(offsetAt + 11);
    if (place.size() < 13 || !readNumber(place.substr(0, 4), section, 16) || !readNumber(place.substr(5, 8), offset, 16))
        return 0;
    const auto base = imageBase();
    const auto* nt = imageHeaders();
    return section >= 1 && section <= nt->FileHeader.NumberOfSections ? base + IMAGE_FIRST_SECTION(nt)[section - 1].VirtualAddress + offset : 0;
}

// The globals rcx is read from ("mov rcx, [rip+X]", a few bytes up) before each call to `target` in one code section,
// added to `found` (0 for a call whose rcx is set otherwise); false when reading the section faulted (a page another
// module protected).
bool rcxGlobalsBefore(const std::uint8_t* code, std::size_t size, std::uintptr_t target, std::vector<std::uintptr_t>& found)
{
    constexpr std::uint8_t kCall = 0xE8;                      // call rel32
    constexpr std::size_t kCallSize = 5;
    constexpr std::uint8_t kMovRcxRip[] = {0x48, 0x8B, 0x0D}; // mov rcx, [rip+disp32]
    constexpr std::size_t kMovSize = 7;
    constexpr std::size_t kLookBack = 32;                     // bytes above the call where rcx is set
    __try {
        for (std::size_t i = kLookBack; i + kCallSize <= size; ++i) {
            if (code[i] != kCall)
                continue;
            std::int32_t to = 0;
            std::memcpy(&to, code + i + 1, sizeof(to));
            if (reinterpret_cast<std::uintptr_t>(code + i + kCallSize) + to != target)
                continue;
            std::uintptr_t global = 0;
            for (std::size_t back = kMovSize; back <= kLookBack && !global; ++back)
                if (const std::uint8_t* mov = code + i - back; std::memcmp(mov, kMovRcxRip, sizeof(kMovRcxRip)) == 0) {
                    std::int32_t disp = 0;
                    std::memcpy(&disp, mov + sizeof(kMovRcxRip), sizeof(disp));
                    global = reinterpret_cast<std::uintptr_t>(mov + kMovSize) + disp;
                }
            found.push_back(global);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Where the game keeps its TweakDB's pointer, for a build whose address file no longer names GetTweakDB (2.51, its
// getter inlined): the calls to TweakDB::LoadOptimized (still named) are given it in rcx, read from that global just
// before. Kept only when every such call that reads one reads the same, in the executable's data (not its code); 0
// otherwise. Read once (the code sections, tens of MB).
std::uintptr_t tweakDbGlobal(std::uintptr_t loadOptimized)
{
    const auto base = imageBase();
    const auto* nt = imageHeaders();
    const std::span<const IMAGE_SECTION_HEADER> sections(IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections);
    const auto isCode = [](const IMAGE_SECTION_HEADER& section) { return (section.Characteristics & IMAGE_SCN_CNT_CODE) != 0; };
    const auto inCode = [&](std::uintptr_t at) {
        return std::ranges::any_of(sections, [&](const IMAGE_SECTION_HEADER& section) {
            return isCode(section) && at - (base + section.VirtualAddress) < section.Misc.VirtualSize;
        });
    };
    std::vector<std::uintptr_t> found;
    for (const IMAGE_SECTION_HEADER& section : sections)
        if (loadOptimized && isCode(section) &&
            !rcxGlobalsBefore(reinterpret_cast<const std::uint8_t*>(base + section.VirtualAddress), section.Misc.VirtualSize,
                              loadOptimized, found))
            return 0;
    std::erase(found, 0);
    if (found.empty() || std::ranges::any_of(found, [&](std::uintptr_t g) { return g != found.front(); }))
        return 0;
    return inImage(found.front()) && !inCode(found.front()) ? found.front() : 0;
}

// ---- Memory and the engine's functions, each fault caught (the game goes on) -----------------------------------------

bool readWord(std::uintptr_t at, std::uint64_t& value)
{
    __try {
        value = *reinterpret_cast<const std::uint64_t*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint64_t word(std::uintptr_t at)
{
    std::uint64_t value = 0;
    return at && readWord(at, value) ? value : 0;
}

std::uint32_t half(std::uintptr_t at)
{
    return static_cast<std::uint32_t>(word(at));
}

std::uintptr_t callPointer(std::uintptr_t function)
{
    __try {
        return reinterpret_cast<std::uintptr_t (*)()>(function)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uintptr_t callVirtual(std::uintptr_t object, std::size_t slot, std::uint64_t argument)
{
    __try {
        const auto* table = *reinterpret_cast<std::uintptr_t* const*>(object);
        return reinterpret_cast<std::uintptr_t (*)(std::uintptr_t, std::uint64_t)>(table[slot / 8])(object, argument);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// A class by its name, from the engine's registry (CRTTISystem::GetClass); 0 when none.
std::uintptr_t classNamed(std::uintptr_t rtti, std::string_view name)
{
    return callVirtual(rtti, kRegistryGetClass, nameHash(name));
}

bool makeString(void* string, const char* text)
{
    __try {
        reinterpret_cast<void* (*)(void*, const char*)>(g_at.stringCtor)(string, text);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A new object of a class, made by the engine as RED4ext's CClass::CreateInstance (zeroed), and a handle to it written
// at `handle` (Handle_ctor: its reference count made): false when either raised.
bool makeObject(std::uintptr_t klass, std::uint32_t size, void* handle)
{
    __try {
        void* made = reinterpret_cast<void* (*)(std::uintptr_t, std::uint32_t, bool)>(g_at.createInstance)(klass, size, true);
        if (!made)
            return false;
        reinterpret_cast<void* (*)(void*, void*)>(g_at.handleCtor)(handle, made);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The engine's call stack (RED4ext's CStack, 0x58 bytes).
struct StackType {
    std::uintptr_t type = 0;
    void* value = nullptr;
};
struct Stack {
    std::uintptr_t vtable = 0;     // 00
    std::uint64_t unk08 = 0;       // 08
    std::uint64_t unk10 = 0;       // 10
    std::uintptr_t context18 = 0;  // 18 the object called on
    std::uintptr_t context20 = 0;  // 20 again
    std::uintptr_t scriptable = 0; // 28 IScriptable's class
    StackType* args = nullptr;     // 30
    std::uint32_t argsCount = 0;   // 38
    StackType* result = nullptr;   // 40
    std::uint8_t pad48[0x10] = {}; // 48
};
static_assert(sizeof(Stack) == 0x58);

// A function run as RED4ext's CBaseFunction::Execute does, by its native flag: ExecuteNative(function, stack), or
// ExecuteScripted(function, stack, null). False when it faulted.
bool execute(std::uintptr_t function, Stack* stack, bool& ok)
{
    __try {
        const bool native = *reinterpret_cast<const std::uint32_t*>(function + kFuncFlags) & kFlagNative;
        ok = native ? reinterpret_cast<bool (*)(std::uintptr_t, Stack*)>(g_at.executeNative)(function, stack)
                    : reinterpret_cast<bool (*)(std::uintptr_t, Stack*, void*)>(g_at.executeScripted)(function, stack, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- The game's thread: work run after each of the running state's ticks

std::mutex g_workLock;
std::condition_variable g_workDone;
std::deque<std::function<void()>> g_work;
std::uint64_t g_ticks = 0; // ticks since the hook: none, the game is not running yet
std::chrono::steady_clock::time_point g_lastTick; // under g_workLock
std::atomic<unsigned> g_stalls{0};
constexpr auto kStall = std::chrono::seconds(2); // no tick for this long: a load, a menu, the game paused
using Tick = bool (*)(void*, void*);
Tick g_tick = nullptr; // the tick our vtable entry replaced; null when the function itself is detoured
std::atomic<bool> g_installed{false}; // the kit's work runs in the game, either way

void ticked()
{
    std::deque<std::function<void()>> work;
    {
        const std::lock_guard guard(g_workLock);
        const auto now = std::chrono::steady_clock::now();
        if (g_ticks && now - g_lastTick > kStall)
            ++g_stalls;
        g_lastTick = now;
        ++g_ticks;
        work.swap(g_work);
    }
    for (auto& job : work)
        job();
    if (!work.empty())
        g_workDone.notify_all();
}

bool tick(void* state, void* app)
{
    const bool result = g_tick(state, app);
    ticked();
    return result;
}

// Where the hooked tick's vtable entry is noted for the process (hexadecimal), so that another module chains after it.
constexpr const wchar_t* kTickSlotVariable = L"PAUSEWAND_RED4_TICK_SLOT";

std::string hookTick()
{
    const auto [first, last] = image();
    std::uintptr_t* slot = nullptr;
    MEMORY_BASIC_INFORMATION info{};
    for (std::uintptr_t at = first; at < last && !slot; at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)))
            break;
        const DWORD protect = info.Protect & 0xFF;
        if (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || protect == PAGE_EXECUTE_READ || protect == PAGE_EXECUTE ||
            protect == PAGE_NOACCESS)
            continue; // read directly below: a guard page would fault
        auto* words = static_cast<std::uintptr_t*>(info.BaseAddress);
        for (std::size_t i = 0; i < info.RegionSize / 8; ++i)
            if (words[i] == g_at.onTick) {
                slot = words + i;
                break;
            }
    }
    // Another module hooked it first (the entry no longer points at OnTick): the entry it noted, chained after it.
    wchar_t noted[32] = {};
    if (!slot && GetEnvironmentVariableW(kTickSlotVariable, noted, 32))
        slot = reinterpret_cast<std::uintptr_t*>(std::wcstoull(noted, nullptr, 16));
    // A mod loader took the entry (RED4ext puts its own functions in the state's vtable, and calls OnTick from them): the
    // function itself, which works beside a detour another mod made there (Cyber Engine Tweaks).
    if (!slot) {
        const std::string failed = detour::callAfter(g_at.onTick, [](void*) { ticked(); });
        g_installed = failed.empty();
        return failed.empty() ? "" : "no vtable entry points at the running state's OnTick, and it cannot be detoured: " + failed;
    }
    DWORD protection = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &protection))
        return "the running state's vtable entry cannot be written";
    g_tick = reinterpret_cast<Tick>(*slot);
    *slot = reinterpret_cast<std::uintptr_t>(&tick);
    g_installed = true;
    VirtualProtect(slot, 8, protection, &protection);
    SetEnvironmentVariableW(kTickSlotVariable, std::format(L"{:X}", reinterpret_cast<std::uintptr_t>(slot)).c_str());
    return "";
}

// `job` run on the game's thread at its next tick; false when no tick took it within `timeout` (then it never runs:
// it refers to the caller's stack). Once started, it is waited out.
bool onGameThread(std::function<void()> job, std::chrono::milliseconds timeout, std::string& error)
{
    enum class State { queued, running, done, cancelled };
    auto state = std::make_shared<State>(State::queued);
    std::unique_lock guard(g_workLock);
    g_work.push_back([job = std::move(job), state] {
        {
            const std::lock_guard lock(g_workLock);
            if (*state == State::cancelled)
                return;
            *state = State::running;
        }
        job();
        const std::lock_guard lock(g_workLock);
        *state = State::done;
    });
    if (g_workDone.wait_for(guard, timeout, [&] { return *state == State::done; }))
        return true;
    if (*state == State::running) {
        g_workDone.wait(guard, [&] { return *state == State::done; });
        return true;
    }
    *state = State::cancelled;
    error = g_ticks ? "the game did not tick in time" : "the game is not running yet";
    return false;
}

// ---- Calls (on the game's thread only) ------------------------------------------------------------------------------

constexpr std::size_t kStringLength = 0x14;       // a String (CString): its length (u32), its text inline before it
constexpr std::uint32_t kStringOnHeap = 0x40000000; // the length's flag: the text is at the pointer the String opens with
constexpr std::uint32_t kStringLengthMask = 0x3FFFFFFF;
constexpr std::uint32_t kMostText = 4096;           // a longer text is no name: not read

// A String's text, as UTF-8.
std::string stringText(const void* string)
{
    const auto* bytes = static_cast<const std::uint8_t*>(string);
    std::uint32_t length = 0;
    std::memcpy(&length, bytes + kStringLength, sizeof(length));
    const std::uint32_t size = length & kStringLengthMask;
    if (size == 0 || size > kMostText)
        return {};
    if (!(length & kStringOnHeap))
        return std::string(reinterpret_cast<const char*>(bytes), std::min<std::uint32_t>(size, kStringLength));
    const char* heap = nullptr;
    std::memcpy(&heap, bytes, sizeof(heap));
    return heap ? std::string(heap, size) : std::string();
}

std::uintptr_t registry()
{
    return callPointer(g_at.registry);
}

std::uintptr_t gameInstance()
{
    const std::uintptr_t engine = word(g_at.engine);
    const std::uintptr_t framework = engine ? word(engine + kEngineFramework) : 0;
    return framework ? word(framework + kFrameworkInstance) : 0;
}

std::vector<std::uintptr_t> pointers(std::uintptr_t array, std::uint32_t count)
{
    std::vector<std::uintptr_t> out;
    for (std::uint32_t i = 0; array && i < count; ++i)
        out.push_back(word(array + i * 8));
    return out;
}

std::uintptr_t withShortName(const std::vector<std::uintptr_t>& functions, std::uint64_t name)
{
    for (const std::uintptr_t f : functions)
        if (word(f + kFuncShortName) == name)
            return f;
    return 0;
}

// A function of a class or its parents.
std::uintptr_t classFunction(std::uintptr_t klass, std::uint64_t name)
{
    for (int depth = 0; klass && depth < kMostParents; ++depth, klass = word(klass + kClassParent))
        for (const auto [array, count] : {std::pair{kClassFuncs, kClassFuncCount}, std::pair{kClassStatics, kClassStaticCount}})
            if (const std::uintptr_t f = withShortName(pointers(word(klass + array), half(klass + count)), name))
                return f;
    return 0;
}

// A global function, among the registry's (its keys are the full, signed names: matched here by the short one).
std::uintptr_t globalFunction(std::uintptr_t rtti, std::uint64_t name)
{
    struct Array {
        std::uintptr_t entries = 0;
        std::uint32_t capacity = 0, count = 0;
    } array; // shortcut: its entries are left to the engine's allocator, a few bytes per call; free them if calls repeat often
    callVirtual(rtti, kRegistryGlobals, reinterpret_cast<std::uint64_t>(&array));
    return withShortName(pointers(array.entries, array.count), name);
}

// A type's object by its name, through the registry (the same object a parameter's property points at).
// The handle types met among the parameters of the functions called (rememberType): the registry does not name them
// (made when the scripts need one: "whandle:gameObject" is no type it gives), the game's thread only.
std::unordered_map<std::uint64_t, std::uintptr_t> g_handleTypes;
std::uint64_t kindOf(std::uintptr_t type); // below

// Whether a type is a handle, strong (ref<>) or weak (wref<>).
bool isHandle(std::uintptr_t type)
{
    const std::uint64_t kind = kindOf(type);
    return kind == kKindHandle || kind == kKindWeakHandle;
}

// The length of a handle type's prefix that a Variant's text starts with ("whandle:" in "whandle:gameObject:player"),
// 0 when none: its type name holds a colon of its own.
std::size_t handlePrefix(std::string_view text)
{
    for (const std::string_view prefix : {std::string_view("handle:"), std::string_view("whandle:")})
        if (text.starts_with(prefix))
            return prefix.size();
    return 0;
}

std::uintptr_t typeNamed(std::uintptr_t rtti, std::string_view name)
{
    static std::unordered_map<std::uint64_t, std::uintptr_t> known; // the game's thread only
    const std::uint64_t hash = nameHash(name);
    if (const auto it = known.find(hash); it != known.end())
        return it->second;
    std::uintptr_t type = callVirtual(rtti, kRegistryGetType, hash);
    if (const auto met = g_handleTypes.find(hash); !type && met != g_handleTypes.end())
        type = met->second;
    if (type)
        known.emplace(hash, type);
    return type;
}

// A parameter's type kept by its name when it is a handle (strong or weak), whose name the type holds at +0x18
// (read 2026-12-10: whandle:gameObject's hash there): a Variant's "<Type>:" can then name it.
void rememberType(std::uintptr_t type)
{
    constexpr std::uintptr_t kWrapperName = 0x18;
    if (isHandle(type))
        g_handleTypes.try_emplace(word(type + kWrapperName), type);
}

using Value = std::array<std::uint8_t, kValueSize>;

std::uintptr_t gameInstance();

// A ScriptGameInstance argument: the game instance, then 1 (0x18 bytes).
void putGameInstance(Value& value)
{
    const std::uintptr_t instance = gameInstance();
    std::memcpy(value.data(), &instance, sizeof(instance));
    value[8] = 1;
}

// The arguments made here (`owned`: Strings) among the first `count` destroyed by their parameters' types.
void destroyOwned(const std::vector<std::uintptr_t>& params, std::vector<Value>& values, const std::vector<bool>& owned,
                  std::size_t count)
{
    for (std::size_t i = 0; i < count && i < owned.size() && i < params.size(); ++i)
        if (owned[i])
            callVirtual(word(params[i]), kTypeDestruct, reinterpret_cast<std::uint64_t>(values[i].data()));
}

// The function run with the arguments' values, its result written at `out` (room for its type's size); false when it
// faulted, `ok` false when it returned false.
bool runFunction(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, std::vector<Value>& values, void* out,
                 bool& ok)
{
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), half(function + kFuncParamCount));
    std::vector<StackType> args(params.size());
    for (std::size_t i = 0; i < params.size(); ++i)
        args[i] = {word(params[i]), values[i].data()};
    const std::uintptr_t returned = word(function + kFuncReturn);
    StackType answer{returned ? word(returned) : 0, out};
    Stack stack;
    stack.vtable = g_at.stackVtable;
    stack.context18 = stack.context20 = object;
    stack.scriptable = classNamed(rtti, "IScriptable");
    stack.args = args.empty() ? nullptr : args.data();
    stack.argsCount = static_cast<std::uint32_t>(args.size());
    stack.result = returned ? &answer : nullptr;
    return execute(function, &stack, ok);
}

// A function without arguments whose whole result (a struct holding an array) is kept at `out` (kValueSize bytes), for
// the caller to destroy by its type.
bool keepingInvoke(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, void* out, std::string& error)
{
    std::vector<Value> none;
    bool ok = false;
    if (!runFunction(rtti, function, object, none, out, ok)) {
        error = "the call faulted";
        return false;
    }
    return true;
}

// Calls `function` on `object` (0: a global function) with the arguments' values; its result's first bytes in `result`.
// The result is then destroyed by its type (a handle's reference given back, a string freed), and so are the arguments
// `owned` marks (made here: a String); the others are the caller's bytes, a handle copied without its reference.
// `text`, when given, gets a String result's text (read before the String is destroyed).
bool invoke(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, std::vector<Value>& values,
            Bytes& result, std::string& error, const std::vector<bool>& owned = {}, bool* held = nullptr, std::string* text = nullptr)
{
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), half(function + kFuncParamCount));
    const std::uintptr_t returned = word(function + kFuncReturn);
    const std::uintptr_t returnType = returned ? word(returned) : 0;
    if (returnType && callVirtual(returnType, kTypeGetSize, 0) > kResultSize) {
        error = "its result is larger than the room for it";
        return false;
    }
    auto out = std::make_unique<std::uint8_t[]>(kResultSize);
    bool ok = false;
    const bool ran = runFunction(rtti, function, object, values, out.get(), ok);
    std::memcpy(result.data(), out.get(), result.size());
    if (text && ran && returnType && returnType == typeNamed(rtti, "String"))
        *text = stringText(out.get());
    // Kept by the caller (`held`): a result that fits in `result` keeps its reference there, given back later by its type.
    const bool hold = held && returnType && callVirtual(returnType, kTypeGetSize, 0) <= result.size();
    if (held)
        *held = hold;
    if (returnType && !hold)
        callVirtual(returnType, kTypeDestruct, reinterpret_cast<std::uint64_t>(out.get()));
    destroyOwned(params, values, owned, params.size());
    if (!ran) {
        error = "the call faulted";
        return false;
    }
    if (!ok)
        error = "the function returned false";
    return true;
}

// A game system by its class's name ("gameTimeSystem"): its instance, its class in `klass`; 0 when the game has none.
std::uintptr_t systemNamed(std::uintptr_t rtti, std::string_view name, std::uintptr_t& klass)
{
    klass = classNamed(rtti, name);
    const std::uintptr_t instance = gameInstance();
    return klass && instance ? callVirtual(instance, kInstanceGetSystem, klass) : 0;
}

// A native function without arguments of a system's class, called on it (the kit's own reads: the player, the pause);
// false, with `error`, when it is missing, scripted or takes arguments.
bool nativeGetter(std::uintptr_t rtti, std::uintptr_t klass, std::uintptr_t system, std::string_view name, Bytes& result,
                  std::string& error)
{
    const std::uintptr_t get = system ? classFunction(klass, nameHash(name)) : 0;
    if (!get || !(half(get + kFuncFlags) & kFlagNative) || half(get + kFuncParamCount) != 0) {
        error = std::format("no native {} without arguments", name);
        return false;
    }
    std::vector<Value> none;
    return invoke(rtti, get, system, none, result, error);
}

// The character's handle: the player system's native GetLocalPlayerMainGameObject (what the scripts' GetPlayer calls;
// GetPlayer itself, a scripted function, was called at the game's start and the game closed, 2026-12-07).
std::optional<Bytes> playerHandle(std::uintptr_t rtti, std::string& error)
{
    std::uintptr_t klass = 0;
    const std::uintptr_t system = systemNamed(rtti, "cpPlayerSystem", klass);
    Bytes handle{};
    if (!nativeGetter(rtti, klass, system, "GetLocalPlayerMainGameObject", handle, error))
        return std::nullopt;
    if (!word(reinterpret_cast<std::uintptr_t>(handle.data()))) {
        error = "no character yet";
        return std::nullopt;
    }
    return handle;
}

// An enum's value by its name ("Health"), the parameter's type being that enum; none when the type is no enum or has
// no such name.
std::optional<std::int64_t> enumValue(std::uintptr_t type, const std::string& name)
{
    const std::uint32_t count = half(type + kEnumCount);
    if (count == 0 || count > kMaxEnumValues)
        return std::nullopt;
    const std::uintptr_t names = word(type + kEnumNames), values = word(type + kEnumValues);
    for (std::uint32_t i = 0; names && values && i < count; ++i)
        if (word(names + i * 8) == nameHash(name))
            return static_cast<std::int64_t>(word(values + i * 8));
    return std::nullopt;
}

// "1.5 -2 3": numbers separated by spaces, two at least and as many as a value's room holds; none otherwise.
std::vector<float> floatsOf(const std::string& text)
{
    std::vector<float> numbers;
    std::istringstream words(text);
    for (std::string word; words >> word;) {
        float number = 0;
        if (!readNumber(word, number))
            return {};
        numbers.push_back(number);
    }
    return numbers.size() >= 2 && numbers.size() <= kValueSize / sizeof(float) ? numbers : std::vector<float>{};
}

// A type's kind (RED4ext's ERTTIType: an enum, a handle...), its low byte the kind itself.
std::uint64_t kindOf(std::uintptr_t type)
{
    return static_cast<std::uint8_t>(callVirtual(type, kTypeGetKind, 0));
}

// Whether `klass` is `wanted` or one of its subclasses.
bool derivesFrom(std::uintptr_t klass, std::uintptr_t wanted)
{
    for (int depth = 0; klass && depth < kMostParents; ++depth, klass = word(klass + kClassParent))
        if (klass == wanted)
            return true;
    return false;
}

// Whether an argument makes an object: "new <Class>" given to a (strong) handle's parameter; to any other type the text
// is read as it is (a String "new game").
bool makesObject(std::uintptr_t type, const std::string& text)
{
    return text.starts_with(kNewObject) && kindOf(type) == kKindHandle;
}

// A new object of the class named, its handle written at `handle`: a scripted object only (Handle_ctor writes an
// ISerializable's own reference: a struct has none); false when none was made.
bool newObject(std::uintptr_t rtti, std::string_view className, void* handle)
{
    const std::uintptr_t klass = classNamed(rtti, className);
    return klass && derivesFrom(klass, classNamed(rtti, "IScriptable")) && g_at.createInstance && g_at.handleCtor &&
           makeObject(klass, half(klass + kClassSize), handle);
}

// One argument's value by its parameter's type.
bool argumentValue(std::uintptr_t rtti, std::uintptr_t type, const std::string& text, Value& value,
                   const std::optional<Bytes>& player, std::string& error)
{
    const auto is = [&](std::string_view name) { return type == typeNamed(rtti, name); };
    const auto put = [&](const auto& number) { std::memcpy(value.data(), &number, sizeof(number)); };
    try {
        if (text == "none") {
            return true; // zeros, whatever the type: an id or a direction left empty
        }
        if (makesObject(type, text)) {
            // "new <Class>": an object made for this call (an event to queue), its handle given back after it (owned);
            const std::string className = text.substr(kNewObject.size());
            if (!newObject(rtti, className, value.data())) {
                error = "no object made of the class " + className;
                return false;
            }
            return true;
        }
        if (text == "player" || text == "playerid") {
            if (!player)
                return false;
            if (text == "player") {
                std::memcpy(value.data(), player->data(), player->size());
                return true;
            }
            std::uintptr_t object = 0;
            std::memcpy(&object, player->data(), 8);
            const std::uintptr_t getId = classFunction(word(object + kInstanceClass), nameHash("GetEntityID"));
            std::vector<Value> none;
            Bytes id{};
            if (!getId || half(getId + kFuncParamCount) != 0 || !invoke(rtti, getId, object, none, id, error)) {
                error = "the character's EntityID: " + (error.empty() ? std::string("no GetEntityID") : error);
                return false;
            }
            std::memcpy(value.data(), id.data(), 8);
        } else if (text == "game" || is("ScriptGameInstance")) {
            putGameInstance(value);
        } else if (is("Bool")) {
            value[0] = text == "true" || text == "1";
        } else if (is("Int8") || is("Uint8") || is("Int16") || is("Uint16") || is("Int32") || is("Uint32")) {
            put(static_cast<std::uint32_t>(std::stoll(text, nullptr, 0)));
        } else if (is("Int64")) {
            put(std::stoll(text, nullptr, 0));
        } else if (is("Uint64") || is("entEntityID")) {
            put(std::stoull(text, nullptr, 0)); // an entity's id: its hash, past int64's room
        } else if (is("Float")) {
            put(std::stof(text));
        } else if (is("Double")) {
            put(std::stod(text));
        } else if (is("CName")) {
            put(nameHash(text));
        } else if (is("WorldTransform")) {
            // A place in the world: x y z as the engine's fixed point (WorldPosition: 17 bits of fraction), turned no
            // way (its orientation's quaternion 0 0 0 1, at +0x10). Never the float structs' memcpy below: not floats.
            const std::vector<float> place = floatsOf(text);
            constexpr float kFixedPointMost = 16383; // metres: beyond, the fixed point's 32 bits overflow
            if (place.size() != 3 || std::ranges::any_of(place, [](float at) { return !(std::abs(at) <= kFixedPointMost); })) {
                error = "a WorldTransform takes x y z, within 16 km: " + text;
                return false;
            }
            for (std::size_t i = 0; i < 3; ++i) {
                const auto fixed = static_cast<std::int32_t>(std::lround(place[i] * kFixedPointOne));
                std::memcpy(value.data() + i * sizeof(fixed), &fixed, sizeof(fixed));
            }
            constexpr float kUnturned[4] = {0, 0, 0, 1};
            std::memcpy(value.data() + kTransformOrientation, kUnturned, sizeof(kUnturned));
        } else if (is("TweakDBID")) {
            // A record's name ("Items.money"), or its id itself in hex ("0x0B00000012345678", an Add items tile's).
            put(text.starts_with("0x") ? std::stoull(text, nullptr, 16) : tweakDbId(text));
        } else if (is("gameItemID") && text.starts_with("0x") && text.size() == 2 + 2 * sizeof(Bytes)) {
            // One carried item's own id, its bytes in memory order (an Inventory tile's).
            for (std::size_t i = 0; i < sizeof(Bytes); ++i)
                value[i] = static_cast<std::uint8_t>(std::stoul(text.substr(2 + 2 * i, 2), nullptr, 16));
        } else if (is("gameItemID")) {
            // A stackable item's id: its record, then the seed 2 every one seen carries (money, ammo; read 2026-12-07).
            put(tweakDbId(text));
            value[8] = 2;
        } else if (const std::size_t colon = text.find(':', handlePrefix(text)); is("Variant") && colon != std::string::npos) {
            // "<Type>:<value>" (TweakDBID:FastTravelPoints.x, whandle:gameObject:player, the type holding colons of its
            // own): a Variant holding that value in place, its type's pointer marked inline (RED4ext's Variant: the
            // type, then the value's 16 bytes).
            constexpr std::uintptr_t kVariantInline = 1;
            constexpr std::size_t kVariantValue = 8, kVariantRoom = 16;
            const std::uintptr_t held = typeNamed(rtti, text.substr(0, colon));
            Value inner{};
            if (!held || callVirtual(held, kTypeGetSize, 0) > kVariantRoom ||
                !argumentValue(rtti, held, text.substr(colon + 1), inner, player, error)) {
                error = !error.empty() ? error
                        : !held && handlePrefix(text)
                            ? "the type " + text.substr(0, colon) + " is not met yet: a call taking it must come first in the row"
                            : "a Variant takes <Type>:<value>, a type of 16 bytes at most: " + text;
                return false;
            }
            const std::uintptr_t marked = held | kVariantInline;
            std::memcpy(value.data(), &marked, sizeof(marked));
            std::memcpy(value.data() + kVariantValue, inner.data(), kVariantRoom);
        } else if (is("String")) {
            // Destroyed after the call (invoke's owned): the engine's string freed.
            if (!makeString(value.data(), text.c_str())) {
                error = "the String was not made";
                return false;
            }
        } else if (long long number = 0; std::from_chars(text.data(), text.data() + text.size(), number).ptr == text.data() + text.size()) {
            put(number); // an enum's value, an id: a whole number, little-endian (the engine reads its own size)
        } else if (const std::optional<std::int64_t> named = enumValue(type, text)) {
            put(*named);
        } else if (std::vector<float> numbers = floatsOf(text); !numbers.empty()) {
            // A struct of floats, its fields in order ("x y z w" for a Vector4, "roll pitch yaw" for EulerAngles).
            std::memcpy(value.data(), numbers.data(), numbers.size() * sizeof(float));
        } else {
            error = "a parameter of a type not handled (a whole number or an enum's name is given): " + text;
            return false;
        }
    } catch (const std::exception&) {
        error = "not a number: " + text;
        return false;
    }
    return true;
}

// What a call returned: its first bytes, and its type's object (0: nothing returned).
struct Answer {
    Bytes bytes{};
    std::uintptr_t type = 0;
    bool held = false; // its reference held in `bytes` (asked by a kept call): to give back by `type`
};

// A row's kept results, by name ("$w"): a handle's bytes, or any result's first ones.
using Variables = Kept;

// A kept value's reference given back (by its type), and the value emptied.
void giveBack(KeptValue& value);

// Every kept value given back.
void giveBackAll(Kept& kept)
{
    for (auto& [name, value] : kept)
        giveBack(value);
}

// A kept value's reference given back (by its type), and the value emptied.
void giveBack(KeptValue& value)
{
    if (value.type)
        callVirtual(value.type, kTypeDestruct, reinterpret_cast<std::uint64_t>(value.bytes.data()));
    value = {};
}

// A kept name holding nothing: not run, or skipped (a kept 0 still has its type).
bool holdsNothing(const KeptValue& value)
{
    return !value.type && !value.value && value.bytes == Bytes{};
}

// An object's class from its own GetType (ISerializable's, every engine object's: a native one like the settings system
// holds no class at +0x30); IScriptable's field as a fallback.
std::uintptr_t classOf(std::uintptr_t object)
{
    const std::uintptr_t klass = callVirtual(object, kObjectGetType, 0);
    return klass ? klass : word(object + kInstanceClass);
}

// A function of an object's class (or its parents), by its short name.
std::uintptr_t methodOf(std::uintptr_t object, const std::string& name)
{
    return classFunction(classOf(object), nameHash(name));
}

// A property of a class (a struct's type too) or of a parent's, by its name in the registry; 0 when none.
std::uintptr_t propertyIn(std::uintptr_t klass, const std::string& name)
{
    const std::uint64_t hash = nameHash(name);
    for (int depth = 0; klass && depth < kMostParents; ++depth, klass = word(klass + kClassParent))
        for (const std::uintptr_t property : pointers(word(klass + kClassProps), half(klass + kClassPropCount)))
            if (word(property + kPropName) == hash)
                return property;
    return 0;
}

// A property of an object's class or of a parent's; 0 when none.
std::uintptr_t propertyOf(std::uintptr_t object, const std::string& name)
{
    return propertyIn(classOf(object), name);
}

// The kit's own get(<property>): an object's property read, found in its class or a parent's, its bytes the call's
// result (16 at most: a handle, a number, a small struct); a handle read is not held (its object kept by its owner).
bool getProperty(std::uintptr_t object, const Call& call, Answer& answer, std::string& error)
{
    const std::uintptr_t property = call.arguments.size() == 1 ? propertyOf(object, call.arguments[0]) : 0;
    if (!property) {
        error = call.arguments.size() == 1 ? "no property " + call.arguments[0] : "get takes 1 argument: a property";
        return false;
    }
    const std::uintptr_t type = word(property);
    if (callVirtual(type, kTypeGetSize, 0) > answer.bytes.size()) {
        error = call.arguments[0] + " is larger than a result's room";
        return false;
    }
    const std::uintptr_t holder = half(property + kPropFlags) & kPropScripted ? word(object + kInstanceValues) : object;
    if (!holder) {
        error = "no values held by the object";
        return false;
    }
    std::memcpy(answer.bytes.data(), reinterpret_cast<const void*>(holder + half(property + kPropOffset)),
                callVirtual(type, kTypeGetSize, 0));
    answer.type = type;
    return true;
}

// The kit's own set(<property>, <value>): an object's property written, found in its class or a parent's. Only a value
// held in plain bytes (a Bool, a number, a CName, an enum): nothing it holds is given back or taken.
// A value copied into place by its type (IType::Assign), which counts the references a handle holds; false on a fault.
bool assignValue(std::uintptr_t type, void* to, const void* from)
{
    __try {
        const auto* table = *reinterpret_cast<std::uintptr_t* const*>(type);
        reinterpret_cast<void (*)(std::uintptr_t, void*, const void*)>(table[kTypeAssign / 8])(type, to, from);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool setProperty(std::uintptr_t rtti, std::uintptr_t object, const Call& call, const std::optional<Bytes>& player, std::string& error)
{
    if (call.arguments.size() != 2) {
        error = "set takes 2 arguments: a property, a value";
        return false;
    }
    const std::uintptr_t property = propertyOf(object, call.arguments[0]);
    if (!property) {
        error = "no property " + call.arguments[0];
        return false;
    }
    const std::uintptr_t type = word(property);
    const std::uintptr_t holder = half(property + kPropFlags) & kPropScripted ? word(object + kInstanceValues) : object;
    if (!holder) {
        error = "no values held by the object";
        return false;
    }
    void* const at = reinterpret_cast<void*>(holder + half(property + kPropOffset));
    // A handle (a command's target: "$cmd.set(target, player)"): copied by its type, which counts the reference the
    // property now holds; the character read for it holds none of its own, an object made for it one, given back.
    if (isHandle(type)) {
        const std::uint64_t kind = kindOf(type);
        // Only what a handle can hold: anything else (game, a number) would be written as an object's address.
        const std::string& text = call.arguments[1];
        const bool made = text.starts_with(kNewObject);
        if ((text != "player" && text != "none" && !made) || (made && kind != kKindHandle)) {
            error = call.arguments[0] + " is a handle: player, none, or new <Class> for a strong one";
            return false;
        }
        Value value{};
        if (!argumentValue(rtti, type, text, value, player, error))
            return false;
        const bool copied = assignValue(type, at, value.data());
        if (made)
            callVirtual(type, kTypeDestruct, reinterpret_cast<std::uint64_t>(value.data())); // the made one's own reference
        if (!copied) {
            error = call.arguments[0] + ": the handle was not copied";
            return false;
        }
        return true;
    }
    // ERTTIType is one byte: what the rest of the register holds is not the function's.
    const bool plain = kindOf(type) == kKindEnum ||
                       std::ranges::any_of(kPlainTypes, [&](std::string_view name) { return type == typeNamed(rtti, name); });
    const std::uint64_t size = callVirtual(type, kTypeGetSize, 0);
    if (!plain || size == 0 || size > 8) {
        error = call.arguments[0] + " holds no plain value";
        return false;
    }
    Value value{};
    if (!argumentValue(rtti, type, call.arguments[1], value, player, error))
        return false;
    std::memcpy(at, value.data(), size);
    return true;
}

// ---- The catalog: TweakDB's item records (game::data::GetTweakDB's recordsByType, RED4ext's TweakDB layout) --------

constexpr std::uintptr_t kTweakDbByType = 0x88;   // TweakDB: its records by type (HashMap<IType*, DynArray<Handle>>)
constexpr std::uintptr_t kMapIndexTable = 0x00;   // a HashMap: its buckets (u32 node index each, -1 none)
constexpr std::uintptr_t kMapCapacity = 0x0C;     // their count (u32)
constexpr std::uintptr_t kMapNodes = 0x10;        // its nodes
constexpr std::uintptr_t kMapNodeStride = 0x1C;   // a node's size (u32)
constexpr std::uintptr_t kNodeNext = 0x00;        // a node: the next one in its bucket (u32)
constexpr std::uintptr_t kNodeKey = 0x08;         // its key, then its value at +0x10
constexpr std::uintptr_t kNodeValue = 0x10;
constexpr std::uintptr_t kArrayCount = 0x0C;      // a DynArray: its entries (pointer at 0), their count (u32)
constexpr std::size_t kHandleSize = 16;           // a Handle: the object, then its reference count
constexpr std::size_t kArraySize = 16;            // a DynArray: entries, capacity, count
constexpr std::uint32_t kNoNode = 0xFFFFFFFF;
constexpr std::uint32_t kMostBuckets = 1 << 20;   // more: not TweakDB's map
constexpr std::uint32_t kMostRecords = 1 << 20;
constexpr auto kReadWait = std::chrono::milliseconds(3000); // a read's tick waited for this long
constexpr std::size_t kRecordsPerTick = 200;      // each record a few calls: the game's frame barely longer

// The game's TweakDB: from its getter when the address file names it, else from the global the game keeps it in; 0
// when neither is known (or it is not made yet).
std::uintptr_t tweakDbObject()
{
    if (g_at.tweakDb)
        return reinterpret_cast<std::uintptr_t (*)()>(g_at.tweakDb)();
    return g_at.tweakDbGlobal ? word(g_at.tweakDbGlobal) : 0;
}

// Every record of TweakDB's of class `wanted` or a subclass: the record objects (TweakDB keeps them for the session).
std::vector<std::uintptr_t> tweakDbRecords(std::uintptr_t wanted)
{
    std::vector<std::uintptr_t> records;
    const std::uintptr_t tweakDb = tweakDbObject();
    if (!tweakDb)
        return records;
    const std::uintptr_t map = tweakDb + kTweakDbByType, buckets = word(map + kMapIndexTable), nodes = word(map + kMapNodes);
    const std::uint32_t capacity = half(map + kMapCapacity), stride = half(map + kMapNodeStride);
    if (!buckets || !nodes || capacity > kMostBuckets || stride < kNodeValue + kArraySize)
        return records;
    for (std::uint32_t bucket = 0; bucket < capacity; ++bucket)
        for (std::uint32_t index = half(buckets + bucket * sizeof(std::uint32_t)), seen = 0; index != kNoNode && seen < kMostBuckets; ++seen) {
            const std::uintptr_t node = nodes + std::uintptr_t{index} * stride;
            if (derivesFrom(word(node + kNodeKey), wanted)) {
                const std::uintptr_t entries = word(node + kNodeValue);
                const std::uint32_t count = std::min(half(node + kNodeValue + kArrayCount), kMostRecords);
                for (std::uint32_t i = 0; entries && i < count; ++i)
                    if (const std::uintptr_t record = word(entries + i * kHandleSize))
                        records.push_back(record);
            }
            index = half(node + kNodeNext);
        }
    return records;
}

// A function of the object's class, without arguments, its result's first bytes in `result` (`text` a String's).
bool callBare(std::uintptr_t rtti, std::uintptr_t object, const char* function, Bytes& result, std::string* text = nullptr)
{
    const std::uintptr_t found = methodOf(object, function);
    std::vector<Value> none;
    std::string error;
    return found && half(found + kFuncParamCount) == 0 && invoke(rtti, found, object, none, result, error, {}, nullptr, text) &&
           error.empty();
}

// Whether an object answers true to `name`: its Bool getter ("IsBoss"), else its Bool property ("isOpen"); none when
// it has neither.
std::optional<bool> truthOf(std::uintptr_t rtti, std::uintptr_t object, const std::string& name)
{
    Bytes result{};
    if (callBare(rtti, object, name.c_str(), result))
        return result[0] != 0;
    Answer answer;
    std::string none;
    if (getProperty(object, {.arguments = {name}}, answer, none) && answer.type == typeNamed(rtti, "Bool"))
        return answer.bytes[0] != 0;
    return std::nullopt;
}

// An enum's value's name (its CName's hash), 0 when not one of its values.
std::uint64_t enumName(std::uintptr_t type, std::int64_t value)
{
    const std::uint32_t count = half(type + kEnumCount);
    const std::uintptr_t names = word(type + kEnumNames), values = word(type + kEnumValues);
    for (std::uint32_t i = 0; names && values && count <= kMaxEnumValues && i < count; ++i)
        if (static_cast<std::int64_t>(word(values + i * 8)) == value)
            return word(names + i * 8);
    return 0;
}

// A carried item's stat (gameItemData.GetStatValueByType, `value` its gamedataStatType), -1 when it has none.
float statOf(std::uintptr_t rtti, std::uintptr_t data, std::optional<std::int64_t> value)
{
    const std::uintptr_t has = methodOf(data, "HasStatData"), get = methodOf(data, "GetStatValueByType");
    if (!has || !get || !value || half(has + kFuncParamCount) != 1 || half(get + kFuncParamCount) != 1)
        return -1;
    std::vector<Value> values(1);
    std::memcpy(values[0].data(), &*value, sizeof(*value));
    Bytes result{};
    std::string error;
    if (!invoke(rtti, has, data, values, result, error) || !error.empty() || !result[0])
        return -1;
    if (!invoke(rtti, get, data, values, result, error) || !error.empty())
        return -1;
    float number = 0;
    std::memcpy(&number, result.data(), sizeof(number));
    return number;
}

// A result that is a handle: its object.
std::uintptr_t objectOf(const Bytes& handle)
{
    std::uintptr_t object = 0;
    std::memcpy(&object, handle.data(), sizeof(object));
    return object;
}

// A CName's text in the game's language (GetLocalizedTextByKey, `localize`); "" when none.
std::string localized(std::uintptr_t rtti, std::uintptr_t localize, const Bytes& key)
{
    std::string text;
    if (!localize || !objectOf(key))
        return text;
    std::vector<Value> values(1);
    std::memcpy(values[0].data(), key.data(), sizeof(std::uint64_t));
    Bytes unused{};
    std::string error;
    invoke(rtti, localize, 0, values, unused, error, {}, nullptr, &text);
    return text;
}

// An object's enum getter ("Type"): its value's name, hashed; 0 when none. The enums read are four bytes.
std::uint64_t enumGetter(std::uintptr_t rtti, std::uintptr_t object, const char* getter)
{
    const std::uintptr_t function = object ? methodOf(object, getter) : 0;
    const std::uintptr_t returned = function ? word(function + kFuncReturn) : 0;
    Bytes result{};
    if (!returned || !callBare(rtti, object, getter, result))
        return 0;
    std::int32_t value = 0;
    std::memcpy(&value, result.data(), sizeof(value));
    return enumName(word(returned), value);
}

// An item record's quality: its Value (higher is better) and its gamedataQuality's name (its values in its names'
// order, not a scale).
void readQuality(std::uintptr_t rtti, std::uintptr_t record, Item& item)
{
    Bytes quality{}, value{};
    if (!callBare(rtti, record, "Quality", quality) || !objectOf(quality))
        return;
    if (callBare(rtti, objectOf(quality), "Value", value))
        std::memcpy(&item.quality, value.data(), sizeof(item.quality));
    item.qualityName = enumGetter(rtti, objectOf(quality), "Type");
}

// An item record's type: in the game's language, and its gamedataItemType's name.
void readType(std::uintptr_t rtti, std::uintptr_t record, std::uintptr_t localize, Item& item)
{
    Bytes type{}, typeName{};
    if (!callBare(rtti, record, "ItemType", type) || !objectOf(type))
        return;
    if (callBare(rtti, objectOf(type), "LocalizedType", typeName))
        item.kind = localized(rtti, localize, typeName);
    item.type = enumGetter(rtti, objectOf(type), "Type");
}

// The game's icon resolver (gameuiIconsNameResolver.GetIconsNameResolver, kept by the game), 0 when none.
std::uintptr_t iconResolver(std::uintptr_t rtti)
{
    const std::uintptr_t klass = classNamed(rtti, "gameuiIconsNameResolver");
    const std::uintptr_t get = klass ? classFunction(klass, nameHash("GetIconsNameResolver")) : 0;
    std::vector<Value> none;
    Bytes handle{};
    std::string error;
    if (!get || half(get + kFuncParamCount) != 0 || !invoke(rtti, get, 0, none, handle, error) || !error.empty())
        return 0;
    return objectOf(handle);
}

// An item's icon record (TranslateItemToIconTweak(item, useMaleGender false), as the inventory asks), 0 when none.
std::uint64_t iconRecordOf(std::uintptr_t rtti, std::uintptr_t resolver, std::uint64_t item)
{
    const std::uintptr_t translate = resolver ? methodOf(resolver, "TranslateItemToIconTweak") : 0;
    if (!translate || half(translate + kFuncParamCount) != 2)
        return 0;
    std::vector<Value> values(2); // the item, then false
    std::memcpy(values[0].data(), &item, sizeof(item));
    Bytes result{};
    std::string error;
    if (!invoke(rtti, translate, resolver, values, result, error) || !error.empty())
        return 0;
    std::uint64_t icon = 0;
    std::memcpy(&icon, result.data(), sizeof(icon));
    return icon;
}

// An item record's id, name and description in the game's language, quality and type.
std::optional<Item> itemOf(std::uintptr_t rtti, std::uintptr_t record, std::uintptr_t localize)
{
    Item item;
    Bytes id{}, key{}, about{};
    if (!callBare(rtti, record, "GetID", id) || !callBare(rtti, record, "DisplayName", key))
        return std::nullopt;
    std::memcpy(&item.id, id.data(), sizeof(item.id));
    item.name = localized(rtti, localize, key);
    if (!item.name.empty() && callBare(rtti, record, "LocalizedDescription", about))
        item.description = localized(rtti, localize, about);
    readQuality(rtti, record, item);
    readType(rtti, record, localize, item);
    return item;
}

constexpr std::string_view kStandIn = "gameTimeSystem"; // the object a native function of no system's class runs on
constexpr std::string_view kSystemBase = "gameIGameSystem"; // every game system's class derives from it

// Whether a class is a game system's (derives from kSystemBase); unknown (no such base): taken as one.
bool systemClass(std::uintptr_t rtti, std::uintptr_t klass)
{
    const std::uintptr_t base = classNamed(rtti, kSystemBase);
    for (int depth = 0; klass && depth < kMostParents; ++depth, klass = word(klass + kClassParent))
        if (!base || klass == base)
            return true;
    return false;
}

// A call's object and function: a global one (no object), the character's, a kept result's (none held: `skipped`), a
// game system's, or the stand-in's (a native function of a class that is no system).
bool receiverOf(std::uintptr_t rtti, const Call& call, const std::optional<Bytes>& player, const Variables& variables,
                std::uintptr_t& object, std::uintptr_t& function, bool& skipped, std::string& error)
{
    if (call.receiver.empty()) {
        function = globalFunction(rtti, nameHash(call.function));
    } else if (call.receiver == "player") {
        std::memcpy(&object, player->data(), 8);
        function = methodOf(object, call.function);
    } else if (call.receiver.starts_with('$')) {
        // Not kept yet (a switch's first run, its results released) is nothing held, as for an argument.
        if (const auto kept = variables.find(call.receiver); kept != variables.end())
            std::memcpy(&object, kept->second.bytes.data(), 8);
        if (!object) {
            skipped = true; // nothing held (no weapon in hand): nothing to do
            return true;
        }
        function = methodOf(object, call.function);
    } else {
        std::uintptr_t klass = 0;
        object = systemNamed(rtti, call.receiver, klass); // a game system; else a class's static function, no object
        if (!klass) {
            error = "no system or class " + call.receiver;
            return false;
        }
        function = classFunction(klass, nameHash(call.function));
        const std::uint32_t flags = function ? half(function + kFuncFlags) : 0;
        if (!object && function && !(flags & kFlagStatic) && (flags & kFlagNative) && !systemClass(rtti, klass)) {
            // A native function of no system's class (inkMenuScenario.GetSystemRequestsHandler): run on a stand-in, the
            // time system (always there, the main menu too), as CET runs its aliases on a dummy entEntity (the native
            // ignores its object). A system merely absent now (a load) is refused below, never run on another object.
            std::uintptr_t standInClass = 0;
            object = systemNamed(rtti, kStandIn, standInClass);
        }
        if (!object && function && !(flags & kFlagStatic)) {
            error = "no system " + call.receiver + " in the game now";
            return false;
        }
    }
    return true;
}

// The world's weather system's own functions (no script one sets the weather: Codeware's way). False when it faulted.
// (system, weather state, source, blend seconds, unknown 0, priority), as Codeware calls them.
using SetWeatherByName = bool (*)(std::uintptr_t, std::uint64_t, std::uint64_t, float, std::uint32_t, std::uint32_t);
// (system, weather index, source, blend seconds, unknown 0, priority, notify).
using SetWeatherByIndex = bool (*)(std::uintptr_t, std::uint32_t, std::uint64_t, float, std::uint32_t, std::uint32_t, bool);

bool weatherByName(std::uintptr_t system, std::uint64_t weather, float blend, std::uint32_t priority)
{
    __try {
        const bool done = reinterpret_cast<SetWeatherByName>(g_at.weatherByName)(system, weather, 0, blend, 0, priority);
        if (done)
            *reinterpret_cast<bool*>(system + kWeatherCycle) = false; // kept: the world no longer cycles it away
        return done;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool weatherReset(std::uintptr_t system, float blend)
{
    __try {
        *reinterpret_cast<bool*>(system + kWeatherCycle) = true;
        return reinterpret_cast<SetWeatherByIndex>(g_at.weatherByIndex)(system, 0, 0, blend, 0, 0, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The world's weather system: the game's ScriptGameInstance.GetWeatherSystem (a static function) gives its script
// interface, which holds it; 0, with `error`, when there is none.
std::uintptr_t weatherSystem(std::uintptr_t rtti, std::string& error)
{
    const std::uintptr_t klass = classNamed(rtti, "ScriptGameInstance");
    const std::uintptr_t get = klass ? classFunction(klass, nameHash("GetWeatherSystem")) : 0;
    const std::uintptr_t instance = gameInstance();
    if (!get || !instance || half(get + kFuncParamCount) != 1) {
        error = "no ScriptGameInstance.GetWeatherSystem";
        return 0;
    }
    std::vector<Value> values(1);
    putGameInstance(values[0]);
    Bytes handle{};
    if (!invoke(rtti, get, 0, values, handle, error))
        return 0;
    std::uintptr_t face = 0;
    std::memcpy(&face, handle.data(), sizeof(face));
    const std::uintptr_t system = face ? word(face + kWeatherSystem) : 0;
    if (!system)
        error = "no weather system in the world";
    return system;
}

// weather.Set(<weather state>, <blend seconds>, <priority>) and weather.Reset(<blend seconds>): the world's weather
// system, from the game's ScriptGameInstance.GetWeatherSystem, its script interface holding it.
bool performWeather(std::uintptr_t rtti, const Call& call, std::string& error)
{
    const bool set = call.function == "Set" && call.arguments.size() == 3;
    if ((!set && !(call.function == "Reset" && call.arguments.size() == 1)) || !g_at.weatherByName || !g_at.weatherByIndex) {
        error = "weather.Set(<state>, <blend>, <priority>) or weather.Reset(<blend>), with the engine's weather functions";
        return false;
    }
    const std::uintptr_t system = weatherSystem(rtti, error);
    if (!system)
        return false;
    try {
        const float blend = std::stof(call.arguments[set ? 1 : 0]);
        const bool done = set ? weatherByName(system, nameHash(call.arguments[0]), blend, static_cast<std::uint32_t>(std::stoul(call.arguments[2])))
                              : weatherReset(system, blend);
        if (!done)
            error = "the weather system refused it";
        return done;
    } catch (const std::exception&) {
        error = "not a number in " + call.function;
        return false;
    }
}

// A call resolved and run; on the game's thread. A Bool result false refuses it. A call on a kept result that holds
// no object is not run: `skipped`, and true.
bool perform(const Call& call, std::string& error, Answer& answer, const Variables& variables, bool& skipped, bool keep = false)
{
    skipped = false;
    const std::uintptr_t rtti = registry();
    if (!rtti) {
        error = "no registry";
        return false;
    }
    if (call.receiver == "weather")
        return performWeather(rtti, call, error);
    // "$role = New(AIFollowerRole)": an object of that class made and kept for the calls after it (its fields at their
    // defaults, set by those calls), given back with the row's other kept results.
    if (call.receiver.empty() && call.function == "New") {
        const std::string className = call.arguments.size() == 1 ? call.arguments[0] : "";
        std::uintptr_t handleType = typeNamed(rtti, "handle:" + className);
        if (!handleType)
            handleType = typeNamed(rtti, "handle:IScriptable"); // its reference given back the same way
        if (!keep || className.empty() || !handleType) {
            error = "New(<Class>) is kept: $name = New(<Class>)";
            return false;
        }
        if (!newObject(rtti, className, answer.bytes.data())) {
            error = "no object made of the class " + className;
            return false;
        }
        answer.held = true;
        answer.type = handleType;
        return true;
    }
    std::string playerError;
    std::optional<Bytes> player;
    // The character asked for by an argument, or inside a Variant's ("whandle:gameObject:player").
    const bool wantsPlayer = call.receiver == "player" || std::ranges::any_of(call.arguments, [](const std::string& argument) {
                                 return argument == "player" || argument == "playerid" || argument.ends_with(":player") ||
                                        argument.ends_with(":playerid");
                             });
    if (wantsPlayer && !(player = playerHandle(rtti, playerError))) {
        error = "the character: " + playerError;
        return false;
    }
    std::uintptr_t object = 0, function = 0;
    if (!receiverOf(rtti, call, player, variables, object, function, skipped, error) || skipped)
        return skipped; // nothing held: done, nothing run
    if (call.function == "set" && object)
        return setProperty(rtti, object, call, player, error);
    if (call.function == "get" && object)
        return getProperty(object, call, answer, error);
    if (!function) {
        error = "no function " + call.function;
        return false;
    }
    // A method is never called without its object: one was (a global's name, not static), read 0x0 and ended the game,
    // the engine's own handler stopping it before any guard here (2026-12-07).
    if (!object && !(half(function + kFuncFlags) & kFlagStatic)) {
        error = call.function + " is no static function: it needs its object";
        return false;
    }
    const std::uint32_t count = half(function + kFuncParamCount);
    if (count > kMaxParams || count != call.arguments.size()) {
        error = std::format("{} takes {} arguments", call.function, count);
        return false;
    }
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), count);
    for (const std::uintptr_t param : params)
        rememberType(word(param));
    std::vector<Value> values(count);
    std::vector<bool> owned(count);
    // The Strings made for the arguments before `i` destroyed: the call is not made.
    const auto dropMade = [&](std::size_t i) { destroyOwned(params, values, owned, i); };
    for (std::size_t i = 0; i < count; ++i)
        if (call.arguments[i].starts_with('$')) {
            const auto kept = variables.find(call.arguments[i]);
            if (kept == variables.end() || holdsNothing(kept->second)) {
                dropMade(i);
                skipped = true; // nothing kept under that name (a first run, a call not run): nothing to do with it
                return true;
            }
            std::memcpy(values[i].data(), kept->second.bytes.data(), kept->second.bytes.size());
        }
        // Owned, destroyed after the call: a String made, an object made, a Variant holding one ("handle:X:new Y").
        else if (owned[i] = word(params[i]) == typeNamed(rtti, "String") || makesObject(word(params[i]), call.arguments[i]) ||
                            (word(params[i]) == typeNamed(rtti, "Variant") && call.arguments[i].contains(":new "));
                 !argumentValue(rtti, word(params[i]), call.arguments[i], values[i], player, error)) {
            dropMade(i);
            error = std::format("argument {}: {}", i + 1, error);
            return false;
        }
    if (!invoke(rtti, function, object, values, answer.bytes, error, owned, keep ? &answer.held : nullptr) || !error.empty()) {
        if (answer.held) {
            KeptValue unused{answer.bytes, word(word(function + kFuncReturn))};
            giveBack(unused);
            answer.held = false;
            answer.bytes = {}; // its reference given back: nothing left to keep
        }
        return false;
    }
    const std::uintptr_t returned = word(function + kFuncReturn);
    answer.type = returned ? word(returned) : 0;
    if (answer.type && answer.type == typeNamed(rtti, "Bool") && answer.bytes[0] == 0) {
        error = call.function + " returned false";
        return false;
    }
    return true;
}

// A getter's result as a number, by its type: the integers, Float, Bool (1, 0); none for another type.
std::optional<double> number(const Answer& answer)
{
    const std::uintptr_t rtti = registry();
    const auto is = [&](std::string_view name) { return answer.type == typeNamed(rtti, name); };
    const auto read = [&](auto kind) {
        std::memcpy(&kind, answer.bytes.data(), sizeof(kind));
        return static_cast<double>(kind);
    };
    if (is("Int32"))
        return read(std::int32_t{});
    if (is("Uint32"))
        return read(std::uint32_t{});
    if (is("Int64"))
        return read(std::int64_t{});
    if (is("Uint64"))
        return read(std::uint64_t{});
    if (is("Int16"))
        return read(std::int16_t{});
    if (is("Uint16"))
        return read(std::uint16_t{});
    if (is("Int8"))
        return read(std::int8_t{});
    if (is("Uint8") || is("Bool"))
        return read(std::uint8_t{});
    if (is("Float"))
        return read(float{});
    if (is("Double"))
        return read(double{});
    return std::nullopt;
}

// A call run when its condition holds (its getter run first, the same tick), its result kept when it is named.
bool performGuarded(const Guarded& guarded, std::string& error, Variables& variables, std::optional<double>* last = nullptr,
                    Bytes* lastBytes = nullptr)
{
    bool skipped = false;
    if (last)
        last->reset();
    // "$x ?= ...": kept already, nothing to do.
    if (guarded.once) {
        const auto kept = variables.find(guarded.name);
        if (kept != variables.end() && !holdsNothing(kept->second))
            return true;
    }
    // Not run: its name still kept, holding nothing, so that a call on it is skipped rather than refused.
    const auto notRun = [&] {
        if (!guarded.name.empty())
            giveBack(variables[guarded.name]);
        return true;
    };
    if (guarded.condition) {
        Answer got;
        // The getter's Bool false is a result here, not a refusal.
        if (!perform(guarded.condition->getter, error, got, variables, skipped) && !(got.type && error.ends_with("returned false")))
            return false;
        if (skipped)
            return notRun();
        error.clear();
        const std::optional<double> value = number(got);
        if (!value) {
            error = guarded.condition->getter.function + " returns no number to compare";
            return false;
        }
        if (!guarded.condition->holds(*value))
            return notRun();
    }
    Answer answer;
    if (!perform(guarded.call, error, answer, variables, skipped, !guarded.name.empty())) {
        // Only a Bool result false (its type set): not "the function returned false", the call itself failing.
        if (!(guarded.ignoreFalse && answer.type && error.ends_with("returned false")))
            return false;
        error.clear();
    }
    if (!guarded.name.empty()) {
        KeptValue& kept = variables[guarded.name];
        giveBack(kept); // what it held before
        if (!skipped)
            kept = {answer.bytes, answer.held ? answer.type : 0,
                    answer.type && !isHandle(answer.type)};
    }
    if (last && !skipped)
        *last = number(answer);
    if (lastBytes && !skipped)
        *lastBytes = answer.bytes;
    return true;
}

// `question` answered at the game's next tick with the registry (none: not asked); false when no tick took it.
bool askGame(const std::function<void(std::uintptr_t rtti)>& question, int timeoutMs)
{
    std::string error;
    return g_installed && onGameThread([&] {
        if (const std::uintptr_t rtti = registry())
            question(rtti);
    }, std::chrono::milliseconds(timeoutMs), error);
}

} // namespace

std::uint64_t Carried::record() const
{
    std::uint64_t record = 0;
    std::memcpy(&record, id.data(), sizeof(record));
    return record;
}

// The stats read from each carried item, by their gamedataStatType names.
constexpr std::pair<const char*, float Carried::*> kCarriedStats[] = {
    {"Weight", &Carried::weight}, {"Price", &Carried::price},     {"EffectiveDPS", &Carried::dps},
    {"Armor", &Carried::armor},   {"Quality", &Carried::quality}, {"IsItemPlus", &Carried::plus}};

// One carried item (a gameItemData): its id, quantity and stats (`stats`, kCarriedStats' values); none when unreadable.
std::optional<Carried> carriedOf(std::uintptr_t rtti, std::uintptr_t data, const std::vector<std::optional<std::int64_t>>& stats)
{
    Carried item;
    Bytes quantity{};
    if (!data || !callBare(rtti, data, "GetID", item.id) || !callBare(rtti, data, "GetQuantity", quantity))
        return std::nullopt;
    std::memcpy(&item.quantity, quantity.data(), sizeof(item.quantity));
    for (std::size_t i = 0; i < std::size(kCarriedStats); ++i)
        item.*kCarriedStats[i].second = statOf(rtti, data, stats[i]);
    return item;
}

// Whether the kit's hook is in the game (install worked); `error` says it is not.
bool installed(std::string& error)
{
    if (!g_installed)
        error = "not installed";
    return g_installed;
}

// `read` run at the game's next tick, given its registry (0 when there is none); false when the kit is not in the game, no
// tick took it, or it read nothing, `error` saying why.
static bool readAtTick(std::string& error, const std::function<bool(std::uintptr_t rtti)>& read)
{
    if (!installed(error))
        return false;
    bool done = false;
    return onGameThread([&] { done = read(registry()); }, kReadWait, error) && done;
}

bool readTravelPoints(std::vector<TravelPoint>& points, std::string& error)
{
    constexpr std::int64_t kMapPins = 2; // gamemappinsMappinTargetType's Map
    points.clear();
    return readAtTick(error, [&](std::uintptr_t rtti) {
        std::uintptr_t klass = 0;
        const std::uintptr_t system = rtti ? systemNamed(rtti, "gamemappinsMappinSystem", klass) : 0;
        const std::uintptr_t list = system ? classFunction(klass, nameHash("GetMappins")) : 0; // no system (the main menu): never called without its object
        static std::uintptr_t localize = 0; // looked for once: globalFunction leaves its list behind at each call, and this one repeats
        if (rtti && !localize)
            localize = globalFunction(rtti, nameHash("GetLocalizedTextByKey"));
        if (!list || half(list + kFuncParamCount) != 2) {
            error = "no gamemappinsMappinSystem.GetMappins";
            return false;
        }
        std::vector<Value> values(2); // the list given to be filled: an empty DynArray, destroyed by its type once read
        std::memcpy(values[0].data(), &kMapPins, sizeof(kMapPins));
        const std::uintptr_t array = reinterpret_cast<std::uintptr_t>(values[1].data());
        const std::uintptr_t listType = word(pointers(word(list + kFuncParams), 2)[1]);
        Bytes unused{};
        const bool listed = invoke(rtti, list, system, values, unused, error) && error.empty();
        const std::uintptr_t entries = listed ? word(array) : 0;
        for (std::uint32_t i = 0; entries && i < std::min(half(array + kArrayCount), kMostRecords); ++i) {
            const std::uintptr_t pin = word(entries + i * kHandleSize); // a handle: its object first
            Bytes data{}, name{}, place{};
            TravelPoint point;
            if (!pin || !callBare(rtti, pin, "GetPointData", data) || !objectOf(data) || // only a travel point's pin has it
                !callBare(rtti, objectOf(data), "GetPointDisplayName", name, &point.name) || !callBare(rtti, pin, "GetWorldPosition", place))
                continue;
            std::memcpy(&point.x, place.data(), 3 * sizeof(float));
            constexpr std::string_view kTextKey = "LocKey#"; // a text's number, not the text: a name that is that number
            if (point.name.starts_with(kTextKey)) {
                Bytes key{};
                std::uint64_t number = 0;
                std::from_chars(point.name.data() + kTextKey.size(), point.name.data() + point.name.size(), number);
                std::memcpy(key.data(), &number, sizeof(number));
                point.name = localized(rtti, localize, key);
            }
            points.push_back(std::move(point));
        }
        callVirtual(listType, kTypeDestruct, array); // freed either way
        return listed;
    });
}

bool readEntryStates(const std::vector<std::uint32_t>& entries, std::vector<EntryState>& states, std::string& error)
{
    constexpr std::size_t kAtATick = 100;
    constexpr std::uint32_t kActive = 2, kSucceeded = 3, kFailed = 4; // gameJournalEntryState
    states.assign(entries.size(), EntryState::Unknown);
    if (!installed(error)) // said even when there is nothing to read
        return false;
    for (std::size_t from = 0; from < entries.size(); from += kAtATick) {
        const bool read = readAtTick(error, [&](std::uintptr_t rtti) {
            std::uintptr_t klass = 0;
            const std::uintptr_t journal = rtti ? systemNamed(rtti, "gameJournalManager", klass) : 0;
            const std::uintptr_t get = journal ? classFunction(klass, nameHash("GetEntry")) : 0; // no journal (the main menu): never called without its object
            const std::uintptr_t stateOf = journal ? classFunction(klass, nameHash("GetEntryState")) : 0;
            if (!get || !stateOf || half(get + kFuncParamCount) != 1 || half(stateOf + kFuncParamCount) != 1) {
                error = "no gameJournalManager.GetEntryState";
                return false;
            }
            for (std::size_t i = from; i < std::min(from + kAtATick, entries.size()); ++i) {
                std::vector<Value> argument(1);
                std::memcpy(argument[0].data(), &entries[i], sizeof(entries[i]));
                Bytes entry{}, state{};
                if (!invoke(rtti, get, journal, argument, entry, error) || !objectOf(entry)) {
                    error.clear(); // not in this game's journal (an expansion's, not installed)
                    continue;
                }
                argument[0] = {};
                std::memcpy(argument[0].data(), entry.data(), entry.size());
                if (!invoke(rtti, stateOf, journal, argument, state, error)) {
                    error.clear();
                    continue;
                }
                const std::uint32_t value = state[0]; // the enum's few values: its first byte
                states[i] = value == kSucceeded || value == kFailed ? EntryState::Done : value == kActive ? EntryState::Active : EntryState::Unknown;
            }
            return true;
        });
        if (!read)
            return false;
    }
    return true;
}

bool readCarried(std::vector<Carried>& carried, std::string& error)
{
    return readAtTick(error, [&](std::uintptr_t rtti) {
        std::uintptr_t klass = 0;
        const std::uintptr_t system = rtti ? systemNamed(rtti, "gameTransactionSystem", klass) : 0;
        const std::uintptr_t list = klass ? classFunction(klass, nameHash("GetItemList")) : 0;
        const std::optional<Bytes> player = system ? playerHandle(rtti, error) : std::nullopt;
        if (!list || !player || half(list + kFuncParamCount) != 2) {
            if (error.empty())
                error = "no gameTransactionSystem.GetItemList";
            return false;
        }
        // The list given to be filled (an out parameter): an empty DynArray, destroyed by its type once read.
        std::vector<Value> values(2);
        std::memcpy(values[0].data(), player->data(), player->size());
        Bytes answer{};
        const std::uintptr_t array = reinterpret_cast<std::uintptr_t>(values[1].data());
        const std::uintptr_t listType = word(pointers(word(list + kFuncParams), 2)[1]);
        const bool listed = invoke(rtti, list, system, values, answer, error) && error.empty();
        const std::uintptr_t entries = listed ? word(array) : 0;
        const std::uint32_t count = std::min(half(array + kArrayCount), kMostRecords);
        // The stats' gamedataStatType values, looked up once (the enum has thousands of names).
        const std::uintptr_t statType = typeNamed(rtti, "gamedataStatType");
        std::vector<std::optional<std::int64_t>> stats;
        for (const auto& [name, field] : kCarriedStats)
            stats.push_back(enumValue(statType, name));
        carried.clear();
        for (std::uint32_t i = 0; entries && i < count; ++i)
            if (std::optional<Carried> item = carriedOf(rtti, word(entries + i * kHandleSize), stats))
                carried.push_back(*item);
        callVirtual(listType, kTypeDestruct, array); // filled even when the call then failed: freed either way
        return listed;
    });
}

// A search query of the targeting system (a TSQ_ function's gameTargetSearchQuery) over the whole world around the
// character, not only what the camera sees: its testedSet and maxDistance set.
static bool targetQuery(std::uintptr_t rtti, const std::string& query, float range, Value& value, std::uintptr_t& type,
                        std::string& error)
{
    const std::uintptr_t make = globalFunction(rtti, nameHash(query));
    const std::uintptr_t returned = make ? word(make + kFuncReturn) : 0;
    type = returned ? word(returned) : 0;
    if (!type || half(make + kFuncParamCount) != 0 || callVirtual(type, kTypeGetSize, 0) > kValueSize) {
        error = "no " + query + "() giving a search query";
        return false;
    }
    if (!keepingInvoke(rtti, make, 0, value.data(), error))
        return false;
    const std::uintptr_t tested = propertyIn(type, "testedSet"), distance = propertyIn(type, "maxDistance");
    const std::optional<std::int64_t> complete = tested ? enumValue(word(tested), "Complete") : std::nullopt;
    if (!complete || !distance) {
        callVirtual(type, kTypeDestruct, reinterpret_cast<std::uint64_t>(value.data()));
        error = "the search query has no testedSet Complete or maxDistance";
        return false;
    }
    // The enum written in its own size (little-endian: the value's low bytes first).
    const std::size_t setSize = std::min<std::size_t>(callVirtual(word(tested), kTypeGetSize, 0), sizeof(*complete));
    std::memcpy(value.data() + half(tested + kPropOffset), &*complete, setSize);
    std::memcpy(value.data() + half(distance + kPropOffset), &range, sizeof(range));
    return true;
}

// The registry's classes by these names; none, `error` naming the first unknown (dropped, it would leave none wanted:
// every entity marked).
static std::optional<std::vector<std::uintptr_t>> wantedClasses(std::uintptr_t rtti, const std::vector<std::string>& names,
                                                                 std::string& error)
{
    std::vector<std::uintptr_t> classes;
    for (const std::string& name : names) {
        const std::uintptr_t found = classNamed(rtti, name);
        if (!found) {
            error = "no class " + name;
            return std::nullopt;
        }
        classes.push_back(found);
    }
    return classes;
}

// What names a target: its GetDisplayName (not a localization key, "LocKey#...", which a container gives: its line's
// label then), and an item lying on the ground's record (its GetItemObject's GetItemID), which the catalog names.
static void nameTarget(std::uintptr_t rtti, std::uintptr_t object, Target& target)
{
    Bytes text{}, item{}, id{};
    callBare(rtti, object, "GetDisplayName", text, &target.name);
    if (target.name.starts_with("LocKey#"))
        target.name.clear();
    if (callBare(rtti, object, "GetItemObject", item) && objectOf(item) && callBare(rtti, objectOf(item), "GetItemID", id))
        target.record = Carried{id}.record();
}

// What blows take from a character until it staggers.
constexpr const char* kPoise = "Poise";

// gameStatPoolsSystem and what it answers of a character's pools; zeros when the game has none.
struct StatPools {
    std::uintptr_t system = 0, value = 0, added = 0; // GetStatPoolValue, IsStatPoolAdded
};

// One of them asked about the pool named `name` of `object`; `percent`: GetStatPoolValue's third argument. False when it
// could not be.
static bool askPool(std::uintptr_t rtti, std::uintptr_t system, std::uintptr_t function, std::uintptr_t object, const char* name,
                    bool percent, Bytes& answer)
{
    const std::uint32_t count = percent ? 3 : 2; // its stats id, its pool type, in percent
    Bytes id{};
    if (!system || !function || half(function + kFuncParamCount) != count || !callBare(rtti, object, "GetEntityID", id))
        return false;
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), count);
    std::vector<Value> values(count);
    std::string error;
    std::memcpy(values[0].data(), id.data(), sizeof(std::uint64_t));
    if (!argumentValue(rtti, word(params[1]), name, values[1], std::nullopt, error) ||
        (percent && !argumentValue(rtti, word(params[2]), "true", values[2], std::nullopt, error)))
        return false;
    return invoke(rtti, function, system, values, answer, error) && error.empty();
}

// What is left of a character's pool, 0 to 1; -1 when it cannot be read (no system or function, no GetEntityID). An
// entity without that pool reads 0: an empty bar.
static float poolOf(std::uintptr_t rtti, const StatPools& pools, std::uintptr_t object, const char* name)
{
    constexpr float kPercent = 100;
    Bytes value{};
    if (!askPool(rtti, pools.system, pools.value, object, name, true, value))
        return -1;
    float percent = 0;
    std::memcpy(&percent, value.data(), sizeof(percent));
    return std::clamp(percent / kPercent, 0.0f, 1.0f);
}

// A target part's entity (gametargetingTargetPartInfo.GetComponent, then its GetEntity), the part's `size` bytes at
// `part`: its handle, all zeros when none.
static Bytes entityOf(std::uintptr_t rtti, std::uintptr_t getComponent, std::uintptr_t part, std::uint64_t size)
{
    std::vector<Value> self(1);
    std::memcpy(self[0].data(), reinterpret_cast<const void*>(part), size);
    Bytes component{}, entity{};
    std::string ignored;
    if (!invoke(rtti, getComponent, 0, self, component, ignored) || !objectOf(component) ||
        !callBare(rtti, objectOf(component), "GetEntity", entity))
        return {};
    return entity;
}

// What `search` finds, on the game's thread; false and `error` as readTargets.
static bool targetsNow(std::uintptr_t rtti, const TargetSearch& search, std::vector<Target>& targets, std::string& error)
{
    const auto& [things, range, health] = search;
    const auto& [query, classes, only, unless] = things;
    std::uintptr_t klass = 0;
    const std::uintptr_t system = rtti ? systemNamed(rtti, "gametargetingTargetingSystem", klass) : 0;
    const std::uintptr_t parts = system ? classFunction(klass, nameHash("GetTargetParts")) : 0;
    const std::uintptr_t partClass = rtti ? classNamed(rtti, "gametargetingTargetPartInfo") : 0;
    const std::uintptr_t component = partClass ? classFunction(partClass, nameHash("GetComponent")) : 0;
    const std::optional<Bytes> player = parts ? playerHandle(rtti, error) : std::nullopt;
    if (!parts || !component || !player || half(parts + kFuncParamCount) != 3 || half(component + kFuncParamCount) != 1) {
        if (error.empty())
            error = "no gametargetingTargetingSystem.GetTargetParts or gametargetingTargetPartInfo.GetComponent";
        return false;
    }
    const std::optional<std::vector<std::uintptr_t>> wanted = wantedClasses(rtti, classes, error);
    std::vector<Value> values(3);
    std::uintptr_t queryType = 0;
    if (!wanted || !targetQuery(rtti, query, range, values[1], queryType, error))
        return false;
    const auto dropQuery = [&] { callVirtual(queryType, kTypeDestruct, reinterpret_cast<std::uint64_t>(values[1].data())); };
    std::memcpy(values[0].data(), player->data(), player->size());
    const std::uintptr_t array = reinterpret_cast<std::uintptr_t>(values[2].data());
    const std::uintptr_t arrayType = word(pointers(word(parts + kFuncParams), 3)[2]);
    const std::uintptr_t partType = word(pointers(word(component + kFuncParams), 1)[0]);
    const std::uint64_t partSize = callVirtual(partType, kTypeGetSize, 0);
    if (partSize == 0 || partSize > kValueSize) {
        dropQuery();
        error = "gametargetingTargetPartInfo is larger than an argument's room";
        return false;
    }
    Bytes unused{};
    const bool listed = invoke(rtti, parts, system, values, unused, error) && error.empty();
    const std::uintptr_t entries = listed ? word(array) : 0;
    const std::uint32_t count = std::min(half(array + kArrayCount), kMostRecords);
    targets.clear();
    std::uintptr_t poolsClass = 0; // the stat pools system, looked up once for every health bar asked
    StatPools pools{health ? systemNamed(rtti, "gameStatPoolsSystem", poolsClass) : 0};
    if (pools.system) {
        pools.value = classFunction(poolsClass, nameHash("GetStatPoolValue"));
        pools.added = classFunction(poolsClass, nameHash("IsStatPoolAdded"));
    }
    struct Condition {
        const std::string& getter;
        bool left;                          // its answer that leaves the entity out
        bool asked = false, answered = false; // of an entity, by one
    } conditions[] = {{only, false}, {unless, true}};
    // Whether an entity's answer leaves it out: not a boss, a container emptied. One without the getter is no boss.
    const auto leaves = [&](Condition& condition, std::uintptr_t object) {
        if (condition.getter.empty())
            return false;
        const std::optional<bool> answer = truthOf(rtti, object, condition.getter);
        condition.asked = true;
        condition.answered = condition.answered || answer;
        return answer.value_or(false) == condition.left;
    };
    for (std::uint32_t i = 0; entries && i < count; ++i) {
        const Bytes entity = entityOf(rtti, component, entries + i * partSize, partSize);
        const std::uintptr_t object = objectOf(entity);
        Bytes place{};
        if (!object || object == objectOf(*player))
            continue; // the character itself, in every query
        if (std::ranges::any_of(targets, [&](const Target& t) { return t.object == object; }))
            continue; // another of its parts (a character has several): one mark per entity
        if (!wanted->empty() && std::ranges::none_of(*wanted, [&](std::uintptr_t c) { return derivesFrom(classOf(object), c); }))
            continue;
        if (std::ranges::any_of(conditions, [&](Condition& condition) { return leaves(condition, object); }))
            continue;
        if (!callBare(rtti, object, "GetWorldPosition", place))
            continue;
        Target target;
        std::memcpy(&target.x, place.data(), 3 * sizeof(float));
        target.object = object;
        target.handle = entity;
        nameTarget(rtti, object, target);
        if (health) {
            target.health = poolOf(rtti, pools, object, "Health");
            if (Bytes added{}; askPool(rtti, pools.system, pools.added, object, kPoise, false, added) && added[0])
                target.poise = poolOf(rtti, pools, object, kPoise);
        }
        targets.push_back(target);
    }
    callVirtual(arrayType, kTypeDestruct, array); // freed either way
    dropQuery();
    for (const Condition& condition : conditions)
        if (listed && condition.asked && !condition.answered) { // a mistaken getter name: said, not every entity kept silently
            error = std::format("no {}() without arguments nor such a property on what {} finds", condition.getter, query);
            return false;
        }
    return listed;
}

bool readTargets(const TargetSearch& search, std::vector<Target>& targets, std::string& error)
{
    return readAtTick(error, [&](std::uintptr_t rtti) { return targetsNow(rtti, search, targets, error); });
}

bool readCamera(Camera& camera, std::string& error)
{
    return readAtTick(error, [&](std::uintptr_t rtti) {
        std::uintptr_t klass = 0;
        const std::uintptr_t system = rtti ? systemNamed(rtti, "gameCameraSystem", klass) : 0;
        const auto function = [&](const char* name, std::uint32_t params) {
            const std::uintptr_t found = system ? classFunction(klass, nameHash(name)) : 0;
            return found && half(found + kFuncParamCount) == params ? found : 0;
        };
        const std::uintptr_t transform = function("GetActiveCameraWorldTransform", 1), forward = function("GetActiveCameraForward", 0),
                             up = function("GetActiveCameraUp", 0), fov = function("GetActiveCameraFOV", 0);
        if (!transform || !forward || !up || !fov) {
            error = "no gameCameraSystem.GetActiveCameraWorldTransform, Forward, Up or FOV";
            return false;
        }
        std::vector<Value> place(1), none;
        Bytes ahead{}, top{}, degrees{}, unused{};
        // The Transform given to be filled (an out parameter): its position a Vector4 first.
        // Its Bool false (no active camera) leaves the Transform empty: a camera at the world's origin, not one.
        const bool hasCamera = invoke(rtti, transform, system, place, unused, error) && error.empty() &&
                               (!word(transform + kFuncReturn) || unused[0]);
        if (!hasCamera || !invoke(rtti, forward, system, none, ahead, error) || !invoke(rtti, up, system, none, top, error) ||
            !invoke(rtti, fov, system, none, degrees, error) || !error.empty()) {
            if (error.empty())
                error = "no active camera";
            return false;
        }
        std::memcpy(camera.place, place[0].data(), sizeof(camera.place));
        std::memcpy(camera.ahead, ahead.data(), sizeof(camera.ahead));
        std::memcpy(camera.up, top.data(), sizeof(camera.up));
        std::memcpy(&camera.fov, degrees.data(), sizeof(camera.fov));
        return true;
    });
}

// TweakDB's records of a class (and its subclasses), each given to `read` at the game's ticks, a few hundred at a time,
// with GetLocalizedTextByKey (0 when it is missing or takes another signature: then no names). `what` names them in the
// error ("item").
static bool eachRecord(const char* className, const char* what, std::string& error,
                const std::function<void(std::uintptr_t rtti, std::uintptr_t record, std::uintptr_t localize)>& read)
{
    std::vector<std::uintptr_t> records;
    std::uintptr_t localize = 0;
    if (!installed(error))
        return false;
    if (!onGameThread([&] {
            if (const std::uintptr_t rtti = registry()) {
                localize = globalFunction(rtti, nameHash("GetLocalizedTextByKey"));
                if (localize && half(localize + kFuncParamCount) != 1)
                    localize = 0; // given one argument: another signature, no names
                records = tweakDbRecords(classNamed(rtti, className));
            }
        }, kReadWait, error))
        return false;
    if (records.empty())
        return error = g_at.tweakDb || g_at.tweakDbGlobal ? std::format("TweakDB holds no {} record", what)
                                                          : "no TweakDB found (no GetTweakDB, no LoadOptimized call)",
               false;
    for (std::size_t start = 0; start < records.size(); start += kRecordsPerTick)
        if (!onGameThread([&] {
                const std::uintptr_t rtti = registry();
                for (std::size_t i = start; rtti && i < std::min(records.size(), start + kRecordsPerTick); ++i)
                    read(rtti, records[i], localize);
            }, kReadWait, error))
            return false;
    return true;
}

// The garage's entries (vehiclePlayerVehicle: its name, its record's TweakDBID at +8, its type at +16), read from the
// vehicle system's GetPlayerVehicles into an out array, destroyed by its type once read.
constexpr std::uintptr_t kGarageRecord = 0x08, kGarageType = 0x10;

// The garage's entries, read on the game's thread into `garage` (unnamed); `error` set when it could not be read.
static void garageOf(std::vector<Vehicle>& garage, std::string& error)
{
    const std::uintptr_t rtti = registry();
    const std::uintptr_t gameClass = rtti ? classNamed(rtti, "ScriptGameInstance") : 0;
    const std::uintptr_t getSystem = gameClass ? classFunction(gameClass, nameHash("GetVehicleSystem")) : 0;
    const std::uintptr_t entryType = rtti ? typeNamed(rtti, "vehiclePlayerVehicle") : 0;
    if (!getSystem || !entryType || half(getSystem + kFuncParamCount) != 1) {
        error = "no ScriptGameInstance.GetVehicleSystem";
        return;
    }
    std::vector<Value> game(1);
    putGameInstance(game[0]);
    Bytes handle{};
    if (!invoke(rtti, getSystem, 0, game, handle, error) || !objectOf(handle))
        return;
    const std::uintptr_t system = objectOf(handle);
    const std::uintptr_t list = methodOf(system, "GetPlayerVehicles");
    if (!list || half(list + kFuncParamCount) != 1) {
        error = "no gameVehicleSystem.GetPlayerVehicles";
        return;
    }
    std::vector<Value> out(1);
    Bytes unused{};
    const bool listed = invoke(rtti, list, system, out, unused, error) && error.empty();
    const std::uintptr_t array = reinterpret_cast<std::uintptr_t>(out[0].data());
    const std::uintptr_t entries = listed ? word(array) : 0;
    const std::uint64_t size = callVirtual(entryType, kTypeGetSize, 0);
    for (std::uint32_t i = 0; entries && size >= kGarageType + 4 && i < std::min(half(array + kArrayCount), kMostRecords); ++i) {
        const std::uintptr_t entry = entries + i * size;
        garage.push_back({word(entry + kGarageRecord), "", static_cast<int>(half(entry + kGarageType))});
    }
    callVirtual(word(pointers(word(list + kFuncParams), 1)[0]), kTypeDestruct, array); // freed either way
}

bool readVehicles(std::vector<Vehicle>& vehicles, std::string& error)
{
    if (!installed(error))
        return false;
    std::vector<Vehicle> garage;
    std::map<std::uint64_t, std::pair<std::string, std::uint64_t>> named; // record -> its name, its icon
    const bool ran = onGameThread([&] { garageOf(garage, error); }, kReadWait, error);
    if (!ran || !error.empty())
        return false;
    std::set<std::uint64_t> held;
    for (const Vehicle& vehicle : garage)
        held.insert(vehicle.id);
    // Their names and icons: TweakDB's vehicle records, each by its id.
    const bool read = eachRecord("gamedataVehicle_Record", "vehicle", error, [&](std::uintptr_t rtti, std::uintptr_t record,
                                                                               std::uintptr_t localize) {
        Bytes id{}, key{}, icon{}, iconId{};
        if (!callBare(rtti, record, "GetID", id) || !held.contains(objectOf(id)) || !callBare(rtti, record, "DisplayName", key))
            return;
        auto& [name, picture] = named[objectOf(id)];
        name = localized(rtti, localize, key);
        if (callBare(rtti, record, "Icon", icon) && objectOf(icon) && callBare(rtti, objectOf(icon), "GetID", iconId))
            picture = objectOf(iconId);
    });
    if (!read)
        return false;
    for (Vehicle& vehicle : garage)
        if (const auto found = named.find(vehicle.id); found != named.end())
            std::tie(vehicle.name, vehicle.icon) = found->second;
    vehicles = std::move(garage);
    return true;
}

bool readCharacters(std::vector<Character>& characters, std::string& error)
{
    characters.clear();
    bool named = true;
    const bool read = eachRecord("gamedataCharacter_Record", "character", error, [&](std::uintptr_t rtti, std::uintptr_t record,
                                                                                    std::uintptr_t localize) {
        named = localize != 0;
        Bytes id{}, key{}, affiliation{}, group{};
        if (!localize || !callBare(rtti, record, "GetID", id) || !callBare(rtti, record, "DisplayName", key))
            return;
        Character character{objectOf(id), localized(rtti, localize, key), ""};
        if (character.name.empty())
            return; // a crowd's, a part: no name to show
        if (callBare(rtti, record, "Affiliation", affiliation) && objectOf(affiliation) &&
            callBare(rtti, objectOf(affiliation), "LocalizedName", group))
            character.group = localized(rtti, localize, group);
        characters.push_back(std::move(character));
    });
    if (read && !named)
        return error = "no GetLocalizedTextByKey", false; // a character is shown by its name only
    return read;
}

bool readItems(std::vector<Item>& items, std::string& error)
{
    items.clear();
    std::optional<std::uintptr_t> resolver; // found at the first record, on the game's thread
    return eachRecord("gamedataItem_Record", "item", error, [&](std::uintptr_t rtti, std::uintptr_t record, std::uintptr_t localize) {
        std::optional<Item> item = itemOf(rtti, record, localize);
        if (!item)
            return;
        if (!resolver)
            resolver = iconResolver(rtti);
        if (!item->name.empty()) { // only a named one is shown
            item->icon = iconRecordOf(rtti, *resolver, item->id);
            Bytes path{};
            std::string text;
            if (callBare(rtti, record, "IconPath", path, &text) && !text.empty())
                item->iconPart = nameHash(text);
        }
        items.push_back(std::move(*item));
    });
}

bool readIcons(std::map<std::uint64_t, Icon>& icons, std::string& error)
{
    icons.clear();
    return eachRecord("gamedataUIIcon_Record", "icon", error, [&](std::uintptr_t rtti, std::uintptr_t record, std::uintptr_t) {
        Bytes id{}, atlas{}, part{};
        if (callBare(rtti, record, "GetID", id) && callBare(rtti, record, "AtlasResourcePath", atlas) &&
            callBare(rtti, record, "AtlasPartName", part) && objectOf(atlas) && objectOf(part))
            icons[iconKey(objectOf(id))] = {objectOf(atlas), objectOf(part)};
    });
}

std::string install(const std::filesystem::path& addresses)
{
    static std::mutex lock;
    const std::lock_guard guard(lock);
    if (g_installed)
        return "";
    std::ifstream file(addresses, std::ios::binary);
    if (!file)
        return "no address file " + utf8(addresses);
    std::ostringstream all;
    all << file.rdbuf();
    const std::string text = std::move(all).str(); // 150 MB, read once and let go
    const auto id = [&](std::uint32_t hash) { return entryAddress(text, std::format("\"hash\": \"{}\"", hash)); };
    g_at = {id(kIdStackVtable), id(kIdExecuteNative), id(kIdExecuteScripted), id(kIdRegistry), id(kIdGameEngine), id(kIdStringCtor),
            entryAddress(text, "\"symbol\": \"red::GameAppRunningState::OnTick\"")};
    g_at.weatherByName = id(kIdWeatherByName);
    g_at.weatherByIndex = id(kIdWeatherByIndex);
    g_at.createInstance = id(kIdCreateInstance);
    g_at.handleCtor = id(kIdHandleCtor);
    g_at.tweakDb = entryAddress(text, "\"symbol\": \"game::data::GetTweakDB\"");
    if (!g_at.tweakDb)
        g_at.tweakDbGlobal = tweakDbGlobal(entryAddress(text, "\"symbol\": \"game::data::TweakDB::LoadOptimized\""));
    if (!g_at.stackVtable || !g_at.executeNative || !g_at.executeScripted || !g_at.registry || !g_at.engine || !g_at.stringCtor ||
        !g_at.onTick)
        return "the address file lacks an engine function (another game version?)";
    return hookTick();
}

bool gamePaused(int timeoutMs)
{
    bool paused = true;
    const auto check = [&](std::uintptr_t rtti) {
        std::uintptr_t klass = 0;
        const std::uintptr_t system = systemNamed(rtti, "gameTimeSystem", klass);
        Bytes answer{};
        std::string why;
        if (nativeGetter(rtti, klass, system, "IsPausedState", answer, why))
            paused = answer[0] != 0;
    };
    return !askGame(check, timeoutMs) || paused;
}

// The character's object last seen, and how many times it changed: another save loaded (a pause keeps it).
std::uintptr_t g_character = 0;   // the game's thread only
std::atomic<unsigned> g_worlds{0};

bool characterReady(int timeoutMs)
{
    bool ready = false;
    std::string why;
    return askGame([&](std::uintptr_t rtti) {
        const std::optional<Bytes> handle = playerHandle(rtti, why);
        ready = handle.has_value();
        std::uintptr_t object = 0;
        if (handle)
            std::memcpy(&object, handle->data(), sizeof(object));
        if (object && object != g_character) {
            if (g_character)
                ++g_worlds;
            g_character = object;
        }
    }, timeoutMs) && ready;
}

unsigned worlds()
{
    return g_worlds.load();
}

void release(Kept& kept, int timeoutMs)
{
    std::string error;
    if (g_installed && onGameThread([&] {
            giveBackAll(kept);
        }, std::chrono::milliseconds(timeoutMs), error))
        kept.clear();
}

bool ticking()
{
    const std::lock_guard guard(g_workLock);
    return g_ticks && std::chrono::steady_clock::now() - g_lastTick < kStall;
}

unsigned stalls()
{
    return g_stalls.load();
}

// A row's calls read; none, `error` saying why, when one is no call.
static std::optional<std::vector<Guarded>> guardedCalls(const std::vector<std::string>& texts, std::string& error)
{
    std::vector<Guarded> calls;
    for (const std::string& text : texts) {
        std::optional<Guarded> call = parseGuarded(text, error);
        if (!call)
            return std::nullopt;
        calls.push_back(std::move(*call));
    }
    return calls;
}

bool runEach(const TargetSearch& search, const std::vector<std::string>& texts, std::string& out)
{
    const auto calls = guardedCalls(texts, out);
    return calls && readAtTick(out, [&](std::uintptr_t rtti) {
        std::vector<Target> targets;
        if (!targetsNow(rtti, search, targets, out))
            return false;
        for (const Target& target : targets) {
            // Its handle's bytes without a reference (type 0: nothing given back): the world holds the thing during the tick.
            Variables variables{{std::string(kEachThing), {target.handle, 0, false}}};
            std::string error;
            for (std::size_t i = 0; i < calls->size(); ++i)
                if (!performGuarded((*calls)[i], error, variables)) {
                    if (out.empty()) // the first refused, the other things' calls made all the same
                        out = texts[i] + ": " + error;
                    break;
                }
            giveBackAll(variables);
        }
        return out.empty();
    });
}

bool run(const std::vector<std::string>& texts, std::string& out, int timeoutMs, Kept* kept, std::optional<double>* last,
         Bytes* lastBytes)
{
    const auto read = guardedCalls(texts, out);
    if (!read)
        return false;
    const std::vector<Guarded>& calls = *read;
    if (!installed(out))
        return false;
    bool done = false;
    std::string error;
    // One tick for them all, one after the other: what one keeps the next ones use; the first refused stops them.
    const auto all = [&] {
        Variables own;
        Variables& variables = kept ? *kept : own;
        done = true;
        for (std::size_t i = 0; i < calls.size() && done; ++i)
            if (!(done = performGuarded(calls[i], error, variables, i + 1 == calls.size() ? last : nullptr,
                                        i + 1 == calls.size() ? lastBytes : nullptr)))
                error = texts[i] + ": " + error;
        giveBackAll(own);
    };
    if (!onGameThread(all, std::chrono::milliseconds(timeoutMs), out))
        return false;
    out = error;
    return done;
}

} // namespace xm::red4
