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
constexpr std::uintptr_t kClassFuncs = 0x48;       // its functions (array pointer)
constexpr std::uintptr_t kClassFuncCount = 0x54;   // and their count (u32)
constexpr std::uintptr_t kFuncShortName = 0x10;    // a function object: its short name ("GetPlayer")
constexpr std::uintptr_t kFuncReturn = 0x18;       // its return value's property (none: no return)
constexpr std::uintptr_t kFuncParams = 0x28;       // its parameters (array of properties)
constexpr std::uintptr_t kFuncParamCount = 0x34;   // and their count (u32)
constexpr std::uintptr_t kInstanceClass = 0x30;    // an instance (IScriptable): its class
constexpr std::size_t kTypeGetSize = 0x10;         // a type (rtti::IType): GetSize()
constexpr std::size_t kTypeDestruct = 0x40;        // Destruct(void* value)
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
};
Addresses g_at;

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

// A function run as the engine's Execute does: a native one by ExecuteNative(function, stack), a scripted one by
// ExecuteScripted(function, stack, null). False when it faulted.
bool execute(std::uintptr_t function, Stack* stack, bool& ok)
{
    // shortcut: native told by the function object's place (the executable's static data), as every native seen so far;
    // a native registered at runtime (on the heap) would go to ExecuteScripted: read its native flag once found.
    const bool native = inImage(function);
    __try {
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
        if (const std::uintptr_t f = withShortName(pointers(word(klass + kClassFuncs), half(klass + kClassFuncCount)), name))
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
using Bytes = std::array<std::uint8_t, 16>; // a result's first bytes, a handle (object, reference count)

// Calls `function` on `object` (0: a global function) with the arguments' values; its result's first bytes in `result`.
// The result is then destroyed by its type (a handle's reference given back, a string freed), and so are the arguments
// `owned` marks (made here: a String); the others are the caller's bytes, a handle copied without its reference.
bool invoke(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, std::vector<Value>& values,
            Bytes& result, std::string& error, const std::vector<bool>& owned = {})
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
    if (returnType)
        callVirtual(returnType, kTypeDestruct, reinterpret_cast<std::uint64_t>(out.get()));
    for (std::size_t i = 0; i < owned.size() && i < params.size(); ++i)
        if (owned[i])
            callVirtual(args[i].type, kTypeDestruct, reinterpret_cast<std::uint64_t>(values[i].data()));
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
    if (!get || !inImage(get) || half(get + kFuncParamCount) != 0) {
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
            put(gameInstance());
            value[8] = 1;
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
};

// A row's kept results, by name ("$w"): a handle's bytes, or any result's first ones.
using Variables = std::map<std::string, Bytes>;

// A call's object and function: a global one (no object), the character's, a kept result's (none held: `skipped`), or
// a game system's.
bool receiverOf(std::uintptr_t rtti, const Call& call, const std::optional<Bytes>& player, const Variables& variables,
                std::uintptr_t& object, std::uintptr_t& function, bool& skipped, std::string& error)
{
    if (call.receiver.empty()) {
        function = globalFunction(rtti, nameHash(call.function));
    } else if (call.receiver == "player") {
        std::memcpy(&object, player->data(), 8);
        function = classFunction(word(object + kInstanceClass), nameHash(call.function));
    } else if (call.receiver.starts_with('$')) {
        const auto kept = variables.find(call.receiver);
        if (kept == variables.end()) {
            error = call.receiver + " was not kept before";
            return false;
        }
        std::memcpy(&object, kept->second.data(), 8);
        if (!object) {
            skipped = true; // nothing held (no weapon in hand): nothing to do
            return true;
        }
        function = classFunction(word(object + kInstanceClass), nameHash(call.function));
    } else {
        std::uintptr_t klass = 0;
        object = systemNamed(rtti, call.receiver, klass);
        if (!object) {
            error = "no system " + call.receiver;
            return false;
        }
        function = classFunction(klass, nameHash(call.function));
    }
    return true;
}

// A call resolved and run; on the game's thread. A Bool result false refuses it. A call on a kept result that holds
// no object is not run: `skipped`, and true.
bool perform(const Call& call, std::string& error, Answer& answer, const Variables& variables, bool& skipped)
{
    skipped = false;
    const std::uintptr_t rtti = registry();
    if (!rtti) {
        error = "no registry";
        return false;
    }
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
    if (!function) {
        error = "no function " + call.function;
        return false;
    }
    // A scripted function (its object on the heap, not the executable's) is not run: one called this way read 0x0 and ended
    // the game (2026-12-07), the engine's own handler stopping it before any guard here.
    // shortcut: natives only; run scripted ones once their call is made the engine's way (CBaseFunction_InternalExecute)
    if (!inImage(function)) {
        error = call.function + " is a scripted function: not called (natives only)";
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
    for (std::size_t i = 0; i < count; ++i)
        if (const auto kept = variables.find(call.arguments[i]); kept != variables.end())
            std::memcpy(values[i].data(), kept->second.data(), kept->second.size());
        else if (owned[i] = word(params[i]) == typeNamed(rtti, "String");
                 !argumentValue(rtti, word(params[i]), call.arguments[i], values[i], player, error)) {
            error = std::format("argument {}: {}", i + 1, error);
            return false;
        }
    if (!invoke(rtti, function, object, values, answer.bytes, error, owned) || !error.empty())
        return false;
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
bool performGuarded(const Guarded& guarded, std::string& error, Variables& variables)
{
    bool skipped = false;
    // Not run: its name still kept, holding nothing, so that a call on it is skipped rather than refused.
    const auto notRun = [&] {
        if (!guarded.name.empty())
            variables[guarded.name] = {};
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
    if (!perform(guarded.call, error, answer, variables, skipped))
        return false;
    if (!guarded.name.empty())
        variables[guarded.name] = skipped ? Bytes{} : answer.bytes;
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
    g_at = {id(0x349A0EE1), id(0xE1321AEB), id(0xE1F920D6), id(0x4A610F64), id(0x97F209D6), id(0xC81F0AAB),
            entryAddress(text, "\"symbol\": \"red::GameAppRunningState::OnTick\"")};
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

bool characterReady(int timeoutMs)
{
    bool ready = false;
    std::string why;
    return askGame([&](std::uintptr_t rtti) { ready = playerHandle(rtti, why).has_value(); }, timeoutMs) && ready;
}

unsigned stalls()
{
    return g_stalls.load();
}

bool run(const std::vector<std::string>& texts, std::string& out, int timeoutMs)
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
        Variables variables;
        done = true;
        for (std::size_t i = 0; i < calls.size() && done; ++i)
            if (!(done = performGuarded(calls[i], error, variables)))
                error = texts[i] + ": " + error;
    };
    if (!onGameThread(all, std::chrono::milliseconds(timeoutMs), out))
        return false;
    out = error;
    return done;
}

} // namespace xm::red4
