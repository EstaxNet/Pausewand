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
constexpr std::size_t kRegistryGetType = 0x00;     // the registry (CRTTISystem): GetType(CName)
constexpr std::size_t kRegistryGetClass = 0x10;    // GetClass(CName)
constexpr std::size_t kRegistryGlobals = 0x48;     // GetGlobalFunctions(DynArray&)
constexpr std::size_t kInstanceGetSystem = 0x08;   // the game instance: GetSystem(type)
constexpr std::uintptr_t kEngineFramework = 0x348; // the game engine: its framework
constexpr std::uintptr_t kFrameworkInstance = 0x10; // the framework: the game instance
constexpr std::uint32_t kMaxParams = 32;           // more parameters than this: no function's (a wrong object)
constexpr std::size_t kValueSize = 64;             // an argument's room
constexpr std::size_t kResultSize = 0x1000;        // a result's room (shortcut: its type's size not read; read it if a
                                                   // bigger one comes)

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
    if (!slot && GetEnvironmentVariableW(L"PAUSEWAND_RED4_TICK_SLOT", noted, 32))
        slot = reinterpret_cast<std::uintptr_t*>(std::wcstoull(noted, nullptr, 16));
    if (!slot)
        return "no vtable entry points at the running state's OnTick";
    DWORD protection = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &protection))
        return "the running state's vtable entry cannot be written";
    g_tick = reinterpret_cast<Tick>(*slot);
    *slot = reinterpret_cast<std::uintptr_t>(&tick);
    VirtualProtect(slot, 8, protection, &protection);
    SetEnvironmentVariableW(L"PAUSEWAND_RED4_TICK_SLOT", std::format(L"{:X}", reinterpret_cast<std::uintptr_t>(slot)).c_str());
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
    return callVirtual(rtti, kRegistryGetType, nameHash(name));
}

using Value = std::array<std::uint8_t, kValueSize>;

// Calls `function` on `object` (0: a global function) with the arguments' values; its result's first bytes in `result`.
bool invoke(std::uintptr_t rtti, std::uintptr_t function, std::uintptr_t object, std::vector<Value>& values,
            std::array<std::uint8_t, 16>& result, std::string& error)
{
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), half(function + kFuncParamCount));
    std::vector<StackType> args(params.size());
    for (std::size_t i = 0; i < params.size(); ++i)
        args[i] = {word(params[i]), values[i].data()};
    auto out = std::make_unique<std::uint8_t[]>(kResultSize);
    const std::uintptr_t returned = word(function + kFuncReturn);
    StackType answer{returned ? word(returned) : 0, out.get()};
    Stack stack;
    stack.vtable = g_at.stackVtable;
    stack.context18 = stack.context20 = object;
    stack.scriptable = callVirtual(rtti, kRegistryGetClass, nameHash("IScriptable"));
    stack.args = args.empty() ? nullptr : args.data();
    stack.argsCount = static_cast<std::uint32_t>(args.size());
    stack.result = returned ? &answer : nullptr;
    bool ok = false;
    if (!execute(function, &stack, ok)) {
        error = "the call faulted";
        return false;
    }
    std::memcpy(result.data(), out.get(), result.size());
    if (!ok)
        error = "the function returned false";
    return true;
}

// The character's handle: the global GetPlayer(game).
std::optional<std::array<std::uint8_t, 16>> playerHandle(std::uintptr_t rtti, std::string& error)
{
    const std::uintptr_t getPlayer = globalFunction(rtti, nameHash("GetPlayer"));
    const std::uintptr_t instance = gameInstance();
    if (!getPlayer || !instance) {
        error = "no GetPlayer or no game instance";
        return std::nullopt;
    }
    std::vector<Value> values(1);
    std::memcpy(values[0].data(), &instance, 8);
    values[0][8] = 1;
    std::array<std::uint8_t, 16> handle{};
    if (half(getPlayer + kFuncParamCount) != 1 || !invoke(rtti, getPlayer, 0, values, handle, error))
        return std::nullopt;
    if (!word(reinterpret_cast<std::uintptr_t>(handle.data()))) {
        error = "no character yet";
        return std::nullopt;
    }
    return handle;
}

// One argument's value by its parameter's type.
bool argumentValue(std::uintptr_t rtti, std::uintptr_t type, const std::string& text, Value& value,
                   const std::optional<std::array<std::uint8_t, 16>>& player, std::string& error)
{
    const auto is = [&](std::string_view name) { return type == typeNamed(rtti, name); };
    const auto put = [&](const auto& number) { std::memcpy(value.data(), &number, sizeof(number)); };
    try {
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
            std::array<std::uint8_t, 16> id{};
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
        } else if (is("String")) {
            // shortcut: the string is never freed (its destructor not called), a few bytes per call
            if (!makeString(value.data(), text.c_str())) {
                error = "the String was not made";
                return false;
            }
        } else if (long long number = 0; std::from_chars(text.data(), text.data() + text.size(), number).ptr == text.data() + text.size()) {
            put(number); // an enum's value, an id: a whole number, little-endian (the engine reads its own size)
        } else {
            error = "a parameter of a type not handled (a whole number is given as is): " + text;
            return false;
        }
    } catch (const std::exception&) {
        error = "not a number: " + text;
        return false;
    }
    return true;
}

// A call resolved and run; on the game's thread.
bool perform(const Call& call, std::string& error)
{
    const std::uintptr_t rtti = registry();
    if (!rtti) {
        error = "no registry";
        return false;
    }
    std::string playerError;
    std::optional<std::array<std::uint8_t, 16>> player;
    const bool wantsPlayer = call.receiver == "player" || std::ranges::find(call.arguments, "player") != call.arguments.end() ||
                             std::ranges::find(call.arguments, "playerid") != call.arguments.end();
    if (wantsPlayer && !(player = playerHandle(rtti, playerError))) {
        error = "the character: " + playerError;
        return false;
    }
    std::uintptr_t object = 0, function = 0;
    if (call.receiver.empty()) {
        function = globalFunction(rtti, nameHash(call.function));
    } else if (call.receiver == "player") {
        std::memcpy(&object, player->data(), 8);
        function = classFunction(word(object + kInstanceClass), nameHash(call.function));
    } else {
        const std::uintptr_t klass = callVirtual(rtti, kRegistryGetClass, nameHash(call.receiver));
        const std::uintptr_t instance = gameInstance();
        object = klass && instance ? callVirtual(instance, kInstanceGetSystem, klass) : 0;
        if (!object) {
            error = "no system " + call.receiver;
            return false;
        }
        function = classFunction(klass, nameHash(call.function));
    }
    if (!function) {
        error = "no function " + call.function;
        return false;
    }
    const std::uint32_t count = half(function + kFuncParamCount);
    if (count > kMaxParams || count != call.arguments.size()) {
        error = std::format("{} takes {} arguments", call.function, count);
        return false;
    }
    const std::vector<std::uintptr_t> params = pointers(word(function + kFuncParams), count);
    std::vector<Value> values(count);
    for (std::size_t i = 0; i < count; ++i)
        if (!argumentValue(rtti, word(params[i]), call.arguments[i], values[i], player, error)) {
            error = std::format("argument {}: {}", i + 1, error);
            return false;
        }
    std::array<std::uint8_t, 16> result{};
    return invoke(rtti, function, object, values, result, error) && error.empty();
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

unsigned stalls()
{
    return g_stalls.load();
}

bool run(const std::string& text, std::string& out, int timeoutMs)
{
    const std::optional<Call> call = parseCall(text, out);
    if (!call)
        return false;
    if (!g_tick) {
        out = "not installed";
        return false;
    }
    bool done = false;
    std::string error;
    if (!onGameThread([&] { done = perform(*call, error); }, std::chrono::milliseconds(timeoutMs), out))
        return false;
    out = error;
    return done;
}

} // namespace xm::red4
