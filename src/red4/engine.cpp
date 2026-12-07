#include "red4/engine.hpp"

#include "red4/manifest.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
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
#include <sstream>
#include <unordered_map>
#include <vector>

namespace xm::red4 {
namespace {

// ---- The engine's layout (REDengine 4, as RED4ext.SDK describes it) -------------------------------------------------

constexpr std::uintptr_t kClassParent = 0x10;      // a class: its parent class
constexpr std::uintptr_t kClassProps = 0x28;       // its properties (array pointer)
constexpr std::uintptr_t kClassPropCount = 0x34;   // and their count (u32)
constexpr std::uintptr_t kClassFuncs = 0x48;       // its functions (array pointer)
constexpr std::uintptr_t kClassFuncCount = 0x54;   // and their count (u32)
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
constexpr std::size_t kTypeGetKind = 0x20;         // GetType(): its kind (RED4ext's ERTTIType)
constexpr std::uint64_t kKindEnum = 5;             // an enum's kind: held in plain bytes, nothing owned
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
constexpr std::size_t kValueSize = 64;             // an argument's room
constexpr std::size_t kResultSize = 0x1000;        // a result's room: a larger type (its GetSize) is refused

// The address file's ids (RED4ext.SDK's AddressHashes.hpp) of the engine's functions used here.
struct Addresses {
    std::uintptr_t stackVtable = 0, executeNative = 0, executeScripted = 0, registry = 0, engine = 0, stringCtor = 0, onTick = 0;
    std::uintptr_t weatherByName = 0, weatherByIndex = 0; // the world's weather system's own: none, no weather rows
};
Addresses g_at;

// Their ids in the address file: RED4ext.SDK's AddressHashes.hpp, Codeware's AddressLib for the weather's.
constexpr std::uint32_t kIdStackVtable = 0x349A0EE1;     // CStack_vtbl
constexpr std::uint32_t kIdExecuteNative = 0xE1321AEB;   // CBaseFunction_ExecuteNative
constexpr std::uint32_t kIdExecuteScripted = 0xE1F920D6; // CBaseFunction_ExecuteScripted
constexpr std::uint32_t kIdRegistry = 0x4A610F64;        // CRTTISystem_Get
constexpr std::uint32_t kIdGameEngine = 0x97F209D6;      // CGameEngine
constexpr std::uint32_t kIdStringCtor = 0xC81F0AAB;      // CString_ctor_str
constexpr std::uint32_t kIdWeatherByName = 2334794340;   // RuntimeSystemWeather_SetWeatherByName
constexpr std::uint32_t kIdWeatherByIndex = 2987664085;  // RuntimeSystemWeather_SetWeatherByIndex

std::pair<std::uintptr_t, std::uintptr_t> image()
{
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return {base, base + nt->OptionalHeader.SizeOfImage};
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
    const unsigned section = std::stoul(text.substr(offsetAt + 11, 4), nullptr, 16);
    const std::uintptr_t offset = std::stoull(text.substr(offsetAt + 16, 8), nullptr, 16);
    const auto base = image().first;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return section >= 1 && section <= nt->FileHeader.NumberOfSections ? base + IMAGE_FIRST_SECTION(nt)[section - 1].VirtualAddress + offset : 0;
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

bool makeString(void* string, const char* text)
{
    __try {
        reinterpret_cast<void* (*)(void*, const char*)>(g_at.stringCtor)(string, text);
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

// ---- The game's thread: work run at the running state's tick (its vtable entry replaced, the original called first)

std::mutex g_workLock;
std::condition_variable g_workDone;
std::deque<std::function<void()>> g_work;
std::uint64_t g_ticks = 0; // ticks since the hook: none, the game is not running yet
std::chrono::steady_clock::time_point g_lastTick; // under g_workLock
std::atomic<unsigned> g_stalls{0};
constexpr auto kStall = std::chrono::seconds(2); // no tick for this long: a load, a menu, the game paused
using Tick = bool (*)(void*, void*);
Tick g_tick = nullptr;

bool tick(void* state, void* app)
{
    const bool result = g_tick(state, app);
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
    if (!slot)
        return "no vtable entry points at the running state's OnTick";
    DWORD protection = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &protection))
        return "the running state's vtable entry cannot be written";
    g_tick = reinterpret_cast<Tick>(*slot);
    *slot = reinterpret_cast<std::uintptr_t>(&tick);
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
    for (int depth = 0; klass && depth < 64; ++depth, klass = word(klass + kClassParent))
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
std::uintptr_t typeNamed(std::uintptr_t rtti, std::string_view name)
{
    static std::unordered_map<std::uint64_t, std::uintptr_t> known; // the game's thread only
    const std::uint64_t hash = nameHash(name);
    if (const auto it = known.find(hash); it != known.end())
        return it->second;
    const std::uintptr_t type = callVirtual(rtti, kRegistryGetType, hash);
    if (type)
        known.emplace(hash, type);
    return type;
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

// Calls `function` on `object` (0: a global function) with the arguments' values; its result's first bytes in `result`.
// The result is then destroyed by its type (a handle's reference given back, a string freed), and so are the arguments
// `owned` marks (made here: a String); the others are the caller's bytes, a handle copied without its reference.
bool invoke(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, std::vector<Value>& values,
            Bytes& result, std::string& error, const std::vector<bool>& owned = {}, bool* held = nullptr)
{
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), half(function + kFuncParamCount));
    std::vector<StackType> args(params.size());
    for (std::size_t i = 0; i < params.size(); ++i)
        args[i] = {word(params[i]), values[i].data()};
    const std::uintptr_t returned = word(function + kFuncReturn);
    const std::uintptr_t returnType = returned ? word(returned) : 0;
    if (returnType && callVirtual(returnType, kTypeGetSize, 0) > kResultSize) {
        error = "its result is larger than the room for it";
        return false;
    }
    auto out = std::make_unique<std::uint8_t[]>(kResultSize);
    StackType answer{returnType, out.get()};
    Stack stack;
    stack.vtable = g_at.stackVtable;
    stack.context18 = stack.context20 = object;
    stack.scriptable = callVirtual(rtti, kRegistryGetClass, nameHash("IScriptable"));
    stack.args = args.empty() ? nullptr : args.data();
    stack.argsCount = static_cast<std::uint32_t>(args.size());
    stack.result = returned ? &answer : nullptr;
    bool ok = false;
    const bool ran = execute(function, &stack, ok);
    std::memcpy(result.data(), out.get(), result.size());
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
    klass = callVirtual(rtti, kRegistryGetClass, nameHash(name));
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
        const auto [end, problem] = std::from_chars(word.data(), word.data() + word.size(), number);
        if (problem != std::errc{} || end != word.data() + word.size())
            return {};
        numbers.push_back(number);
    }
    return numbers.size() >= 2 && numbers.size() <= kValueSize / sizeof(float) ? numbers : std::vector<float>{};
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
        } else if (is("Int64") || is("Uint64")) {
            put(std::stoll(text, nullptr, 0));
        } else if (is("Float")) {
            put(std::stof(text));
        } else if (is("Double")) {
            put(std::stod(text));
        } else if (is("CName")) {
            put(nameHash(text));
        } else if (is("TweakDBID")) {
            put(tweakDbId(text));
        } else if (is("gameItemID")) {
            // A stackable item's id: its record, then the seed 2 every one seen carries (money, ammo; read 2026-12-07).
            put(tweakDbId(text));
            value[8] = 2;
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
    return !value.type && value.bytes == Bytes{};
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

// A property of an object's class or of a parent's, by its name in the registry; 0 when none.
std::uintptr_t propertyOf(std::uintptr_t object, const std::string& name)
{
    const std::uint64_t hash = nameHash(name);
    for (std::uintptr_t klass = classOf(object); klass; klass = word(klass + kClassParent))
        for (const std::uintptr_t property : pointers(word(klass + kClassProps), half(klass + kClassPropCount)))
            if (word(property + kPropName) == hash)
                return property;
    return 0;
}

// The kit's own set(<property>, <value>): an object's property written, found in its class or a parent's. Only a value
// held in plain bytes (a Bool, a number, a CName, an enum): nothing it holds is given back or taken.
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
    // ERTTIType is one byte: what the rest of the register holds is not the function's.
    const bool plain = static_cast<std::uint8_t>(callVirtual(type, kTypeGetKind, 0)) == kKindEnum ||
                       std::ranges::any_of(kPlainTypes, [&](std::string_view name) { return type == typeNamed(rtti, name); });
    const std::uint64_t size = callVirtual(type, kTypeGetSize, 0);
    if (!plain || size == 0 || size > 8) {
        error = call.arguments[0] + " holds no plain value";
        return false;
    }
    Value value{};
    if (!argumentValue(rtti, type, call.arguments[1], value, player, error))
        return false;
    const std::uintptr_t holder = half(property + kPropFlags) & kPropScripted ? word(object + kInstanceValues) : object;
    if (!holder) {
        error = "no values held by the object";
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(holder + half(property + kPropOffset)), value.data(), size);
    return true;
}

// A call's object and function: a global one (no object), the character's, a kept result's (none held: `skipped`), or
// a game system's.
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
        if (!object && function && !(half(function + kFuncFlags) & kFlagStatic)) {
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
    const std::uintptr_t klass = callVirtual(rtti, kRegistryGetClass, nameHash("ScriptGameInstance"));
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
    std::string playerError;
    std::optional<Bytes> player;
    const bool wantsPlayer = call.receiver == "player" || std::ranges::any_of(call.arguments, [](const std::string& argument) {
                                 return argument == "player" || argument == "playerid";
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
        else if (owned[i] = word(params[i]) == typeNamed(rtti, "String");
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
            kept = {answer.bytes, answer.held ? answer.type : 0};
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
    return g_tick && onGameThread([&] {
        if (const std::uintptr_t rtti = registry())
            question(rtti);
    }, std::chrono::milliseconds(timeoutMs), error);
}

} // namespace

std::string install(const std::filesystem::path& addresses)
{
    static std::mutex lock;
    const std::lock_guard guard(lock);
    if (g_tick)
        return "";
    std::ifstream file(addresses, std::ios::binary);
    if (!file)
        return "no address file " + addresses.string();
    std::ostringstream all;
    all << file.rdbuf();
    const std::string text = std::move(all).str(); // 150 MB, read once and let go
    const auto id = [&](std::uint32_t hash) { return entryAddress(text, std::format("\"hash\": \"{}\"", hash)); };
    g_at = {id(kIdStackVtable), id(kIdExecuteNative), id(kIdExecuteScripted), id(kIdRegistry), id(kIdGameEngine), id(kIdStringCtor),
            entryAddress(text, "\"symbol\": \"red::GameAppRunningState::OnTick\"")};
    g_at.weatherByName = id(kIdWeatherByName);
    g_at.weatherByIndex = id(kIdWeatherByIndex);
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
    if (g_tick && onGameThread([&] {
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

bool run(const std::vector<std::string>& texts, std::string& out, int timeoutMs, Kept* kept, std::optional<double>* last,
         Bytes* lastBytes)
{
    std::vector<Guarded> calls;
    for (const std::string& text : texts) {
        std::optional<Guarded> call = parseGuarded(text, out);
        if (!call)
            return false;
        calls.push_back(std::move(*call));
    }
    if (!g_tick) {
        out = "not installed";
        return false;
    }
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
