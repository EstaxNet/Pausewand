// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "chrome/engine.hpp"

#include "core/class_layout.hpp"
#include "core/detour.hpp"
#include "core/executable.hpp"
#include "core/guarded.hpp"
#include "core/own_memory.hpp"
#include "core/pattern.hpp"
#include "core/tick_queue.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <format>

namespace xm::chrome {
namespace {

TickQueue g_queue;
constexpr auto kCallWait = std::chrono::seconds(3); // the game ticks many times a second: stopped for longer, the call is dropped
std::uintptr_t g_engine = 0, g_game = 0;            // its two libraries, set once by install
GameParts g_parts;                                  // set once by setGameParts, read once g_partsSet says so
std::atomic<bool> g_partsSet{false};                // the game ticks, and is asked, before its parts are found

// ---- The engine's functions, by their exported (decorated) names. Vectors come back through a pointer given after the
// object; a string goes in as a plain pointer.

using Object = std::uintptr_t;
struct ObjectList { // the engine's growing array
    std::uintptr_t items = 0;
    std::uint32_t size = 0, capacity = 0;
};
struct EntitySpan {
    const void* entities = nullptr;
    std::uint64_t size = 0;
};
struct Functions {
    Object (*level)(Object);
    const char* (*levelName)(Object);
    bool (*levelLoads)(Object);
    float* (*place)(Object, float*);
    const float* (*placement)(Object);
    Object (*view)(Object);
    float* (*viewPlace)(Object, float*);
    float* (*viewBack)(Object, float*); // the engine's "forward" points behind the view
    float* (*viewUp)(Object, float*);
    float (*viewFov)(Object);
    std::uint8_t (*ray)(Object, std::uint8_t what, void*, const float* from, float* to, std::uint16_t, bool, Object ignored, unsigned, std::uint16_t,
                        std::int64_t, const EntitySpan*);
    bool (*around)(Object level, ObjectList*, const float* centre, float range, const void* type, bool, int*);
    const char* (*presets)(Object);
    const void* (*types)();
    const void* (*type)(const void* types, const char* name, int, bool);
    const void* (*readInt)(Object, const char* field, int*); // none: the object has no such field
    void (*noEntity)(void*);
    Object (*weathers)(Object level);
    void (*holdWeather)(Object, int weather, int); // its last: a token of the engine's, not read
    void (*freeWeather)(Object, int);
    void (*frame)(Object, void*); // called by the launcher once a frame, on the game's thread
};
Functions g_functions{};

constexpr std::pair<std::size_t, const char*> kExports[] = {
    {offsetof(Functions, level), "?GetLevel@IGSObject@@QEBAPEAVILevel@@XZ"},
    {offsetof(Functions, levelName), "?GetLevelName@ILevel@@UEBAPEBDXZ"},
    {offsetof(Functions, levelLoads), "?IsLoading@ILevel@@QEBA_NXZ"},
    {offsetof(Functions, place), "?GetWorldPosition@IControlObject@@QEBA?AVvec3@@XZ"},
    {offsetof(Functions, placement), "?GetWorldXform@IControlObject@@QEBAAEBVmtx34@@XZ"},
    {offsetof(Functions, view), "?GetViewCamera@ILevel@@QEBAPEAVIBaseCamera@@XZ"},
    {offsetof(Functions, viewPlace), "?GetPosition@IBaseCamera@@UEBA?BVvec3@@XZ"},
    {offsetof(Functions, viewBack), "?GetForwardVector@IBaseCamera@@QEBA?BVvec3@@XZ"},
    {offsetof(Functions, viewUp), "?GetUpVector@IBaseCamera@@QEBA?BVvec3@@XZ"},
    {offsetof(Functions, viewFov), "?GetFOV@IBaseCamera@@QEBAMXZ"},
    {offsetof(Functions, ray),
     "?Raytrace@IGSObject@@QEAAEEPEAUSCollision@@AEBVvec3@@AEAV3@G_NPEAVIControlObject@@IG_JV?$span@PEBVCEntity@cbs@@$0PPPPPPPP@@ttl@@@Z"},
    {offsetof(Functions, around), "?FindObjectsInRadiusNonDestructive@ILevel@@QEAA_NPEAV?$vector@PEAVIControlObject@@V?$heap_allocator@"
                                  "PEAVIControlObject@@@vector_allocators@ttl@@$00@ttl@@AEBVvec3@@MPEBVCRTTI@@_NPEAH@Z"},
    {offsetof(Functions, presets), "?GetPresetsData@IGSObject@@UEBAPEBDXZ"},
    {offsetof(Functions, types), "GetRTTIManager"},
    {offsetof(Functions, type), "?FindClass@CRTTIManager@@UEBAPEBVCRTTI@@PEBDW4TYPE@FFindClass@1@_N@Z"},
    {offsetof(Functions, readInt), "?GetFieldInt@CRTTIObject@@QEBAPEBV?$CRTTIFieldTyped@H@@V?$string_const@D@ttl@@AEAH@Z"},
    {offsetof(Functions, noEntity), "??0CEntityPointer@cbs@@QEAA@XZ"},
    {offsetof(Functions, weathers), "?GetTimeWeatherSystem@ILevel@@QEBAPEAVCSystem@TimeWeather@@XZ"},
    {offsetof(Functions, holdWeather), "?SetForcedWeather@CSystem@TimeWeather@@QEAAXW4TYPE@EWeather@@VApiDebugAccess@2@@Z"},
    {offsetof(Functions, freeWeather), "?ClearForcedWeather@CSystem@TimeWeather@@QEAAXVApiDebugAccess@2@@Z"},
    {offsetof(Functions, frame), "?OnPaint@IGame@@QEAAXAEAUtagMSG@@@Z"},
};
static_assert(std::size(kExports) * sizeof(void*) == sizeof(Functions), "every function has its export");

// The library of this process whose file's name starts so; 0 while it is not loaded.
std::uintptr_t libraryNamed(std::wstring_view start)
{
    for (const HMODULE module : executable::modules()) {
        wchar_t name[MAX_PATH] = {};
        if (GetModuleBaseNameW(GetCurrentProcess(), module, name, MAX_PATH) && _wcsnicmp(name, start.data(), start.size()) == 0)
            return reinterpret_cast<std::uintptr_t>(module);
    }
    return 0;
}

// ---- Calls on the game's thread.

// `job` run at the game's next tick; it returns why it could not, "" when done. False with `why` then, or when no tick
// came or the game's code faulted.
template <typename Job>
bool inGame(Job job, std::string& why)
{
    std::string refused;
    auto run = [&] { refused = job(); };
    const auto call = [&] {
        if (!guarded(run))
            refused = "a fault in the game's code, caught";
    };
    if (!g_queue.run(call, kCallWait, why))
        return false;
    why = refused;
    return refused.empty();
}

// The player in its level, for a job; `error` says why there is none.
struct Player {
    Object object = 0, script = 0, control = 0, level = 0; // the object, then its bases the engine's functions take
    std::string error;
};
Player playerNow()
{
    Player player;
    player.object = g_partsSet && g_parts.player ? g_parts.player() : 0;
    player.script = class_layout::baseOf(player.object, "IGSObject");
    player.control = class_layout::baseOf(player.object, "IControlObject");
    player.level = player.script && player.control ? g_functions.level(player.script) : 0;
    if (!player.level)
        player.error = "no character in the game yet";
    else if (g_functions.levelLoads(player.level))
        player.error = "the game is loading";
    return player;
}

// inGame for a job on the player in its level (`job(player)`): refused without one.
template <typename Job>
bool withPlayer(Job job, std::string& why)
{
    return inGame(
        [&]() -> std::string {
            const Player player = playerNow();
            return player.error.empty() ? job(player) : player.error;
        },
        why);
}

// A vector the engine writes through a pointer: it may write a fourth float.
template <typename Read>
Vec3 vector(Read read, Object object)
{
    float xyzw[4] = {};
    read(object, xyzw);
    return {xyzw[0], xyzw[1], xyzw[2]};
}

// Where a ray from `from` toward `to` ends on the level (its characters too, but the player), if it does.
std::optional<Vec3> hit(const Player& player, const Vec3& from, const Vec3& to)
{
    constexpr std::uint8_t kSolid = 7; // what stops it
    const float start[4] = {from[0], from[1], from[2]};
    float end[4] = {to[0], to[1], to[2]};
    const EntitySpan none;
    if (!g_functions.ray(player.script, kSolid, nullptr, start, end, 0, false, player.control, 0, 0, 0, &none))
        return std::nullopt;
    return Vec3{end[0], end[1], end[2]};
}

// A placement as the engine takes it: three rows of four floats, the place in each one's last.
struct alignas(16) Placement {
    float rows[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    void moveTo(const Vec3& to)
    {
        for (std::size_t axis = 0; axis < to.size(); ++axis)
            rows[axis * 4 + 3] = to[axis];
    }
};

} // namespace

std::optional<std::string> install()
{
    g_engine = libraryNamed(L"engine_x64");
    g_game = libraryNamed(L"gamedll");
    if (!g_engine || !g_game)
        return std::nullopt;
    for (const auto& [at, name] : kExports) {
        const FARPROC function = GetProcAddress(reinterpret_cast<HMODULE>(g_engine), name);
        if (!function)
            return std::string("the engine exports no ") + name;
        std::memcpy(reinterpret_cast<char*>(&g_functions) + at, &function, sizeof(function));
    }
    return detour::callBefore(reinterpret_cast<std::uintptr_t>(g_functions.frame), [] { g_queue.ticked(); });
}

std::uintptr_t findInGame(const std::string& signature)
{
    const std::vector<int> pattern = parsePattern(signature);
    std::uintptr_t found = 0;
    if (g_game && !pattern.empty())
        executable::eachCodeRegion(g_game, [&](std::span<const std::uint8_t> code) {
            found = reinterpret_cast<std::uintptr_t>(findPattern(code, pattern));
            return found != 0;
        });
    return found;
}

void setGameParts(GameParts parts)
{
    g_parts = std::move(parts);
    g_partsSet = true;
}

bool ready()
{
    std::string why;
    return g_queue.ticking() && withPlayer([](const Player&) { return std::string(); }, why);
}

unsigned stalls()
{
    return g_queue.stalls();
}

bool readHere(Here& here, std::string& why)
{
    return withPlayer(
        [&](const Player& player) {
            const char* name = g_functions.levelName(player.level);
            here = {name ? name : "", vector(g_functions.place, player.control)};
            return std::string(here.level.empty() ? "the level has no name" : "");
        },
        why);
}

namespace {

constexpr const char* kNoView = "no view";

// The view now; none without one (a loading screen). On the game's thread.
std::optional<Camera> cameraOf(const Player& player)
{
    const Object view = g_functions.view(player.level);
    if (!view)
        return std::nullopt;
    Camera camera{vector(g_functions.viewPlace, view), vector(g_functions.viewBack, view), vector(g_functions.viewUp, view), g_functions.viewFov(view)};
    for (float& axis : camera.ahead)
        axis = -axis;
    return camera;
}

} // namespace

bool readCamera(Camera& camera, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            const auto now = cameraOf(player);
            if (now)
                camera = *now;
            return now ? "" : kNoView;
        },
        why);
}

bool teleport(const Vec3& to, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            if (!g_parts.teleport)
                return "the game's teleport was not found";
            Placement placement;
            std::memcpy(placement.rows, g_functions.placement(player.control), sizeof(placement.rows));
            placement.moveTo(to);
            alignas(16) std::uint8_t entity[16] = {}; // the engine's pointer to an entity, on none
            g_functions.noEntity(entity);
            std::function<void()> nothing; // called by the game once there: none
            using Teleport = void (*)(Object, const Placement*, bool, void*, void*, const char*);
            reinterpret_cast<Teleport>(g_parts.teleport)(player.object, &placement, true, entity, &nothing, "menu");
            return "";
        },
        why);
}

namespace {

// A character's health's share and whether it is alive; -1 when its line gives no path or the game made it none.
float healthOf(Object script, const std::optional<HealthPath>& path)
{
    std::optional<std::uintptr_t> at = script;
    for (std::size_t i = 0; path && at && i < path->hops.size(); ++i)
        at = own_memory::readPointer(*at + path->hops[i]);
    if (!path || !at)
        return -1;
    const auto health = own_memory::readAs<float>(*at + path->health), most = own_memory::readAs<float>(*at + path->most);
    return health && most && *most > 0 ? std::clamp(*health / *most, 0.0f, 1.0f) : -1;
}

} // namespace

bool readAround(const MarkLine& mark, float range, std::vector<Found>& found, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            const Vec3 at = vector(g_functions.place, player.control);
            const float centre[4] = {at[0], at[1], at[2]};
            for (const std::string& name : mark.classes) {
                const void* type = g_functions.type(g_functions.types(), name.c_str(), 0, false);
                if (!type)
                    return "the engine has no class " + name;
                static ObjectList list; // the game's thread's; kept, the engine's memory: it only grows
                list.size = 0;          // the engine adds to what the list holds
                int count = 0;
                g_functions.around(player.level, &list, centre, range, type, false, &count);
                for (std::uint32_t i = 0; i < list.size; ++i) {
                    const Object control = reinterpret_cast<const Object*>(list.items)[i];
                    const Object script = class_layout::baseOf(control, "IGSObject");
                    const char* presets = script ? g_functions.presets(script) : nullptr;
                    if (!presets || std::ranges::none_of(mark.presets, [&](const std::string& text) { return std::string_view(presets).contains(text); }))
                        continue;
                    int value = 0;
                    if (!mark.unlessField.empty() && g_functions.readInt(script, mark.unlessField.c_str(), &value) && value == mark.unlessValue)
                        continue;
                    if (const float health = healthOf(script, mark.health); health != 0) // 0: dead
                        found.push_back({script, vector(g_functions.place, control), presets, health});
                }
            }
            return "";
        },
        why);
}

namespace {

constexpr float kAhead = 3;           // metres from the view to a character summoned
constexpr float kClear = 0.6f;        // kept between it and a wall
constexpr float kNearest = 1.2f;      // nearer the view, no room
constexpr float kDeepest = 6;         // the ground looked for this far under the view
constexpr float kAboveGround = 0.05f; // put that high over it: not caught in the floor

// The ground `ahead` metres in front of the view and `side` to its right, before any wall in the way; none without room or
// ground.
std::optional<Vec3> groundAhead(const Player& player, const Camera& camera, float side)
{
    const float length = std::hypot(camera.ahead[0], camera.ahead[2]);
    constexpr float kLeastGround = 0.05f; // looking straight up or down: no way along the ground
    if (length < kLeastGround)
        return std::nullopt;
    const float x = camera.ahead[0] / length, z = camera.ahead[2] / length;
    const float reachX = x * kAhead + z * side, reachZ = z * kAhead - x * side;
    const float reach = std::hypot(reachX, reachZ);
    const float wayX = reachX / reach, wayZ = reachZ / reach;
    const Vec3& from = camera.place;
    float distance = reach;
    if (const auto wall = hit(player, from, {from[0] + wayX * (reach + kClear), from[1], from[2] + wayZ * (reach + kClear)}))
        distance = std::min(distance, std::hypot((*wall)[0] - from[0], (*wall)[2] - from[2]) - kClear);
    if (distance < kNearest)
        return std::nullopt;
    const Vec3 over{from[0] + wayX * distance, from[1], from[2] + wayZ * distance};
    return hit(player, over, {over[0], over[1] - kDeepest, over[2]});
}

} // namespace

bool summon(const std::string& character, int count, float spacing, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            const auto camera = cameraOf(player);
            if (!camera)
                return kNoView;
            if (!g_parts.summoner)
                return "the game's summoner was not found";
            // What the game's function keeps its requests in, taken for the owner it is given: zeroes, read and written by it.
            // shortcut: a request is kept there for the session, some hundred bytes each; free them if hundreds are summoned.
            constexpr std::size_t kRequestsSize = 0x1000;
            alignas(16) static std::uint8_t requests[kRequestsSize] = {};
            const char* name = character.c_str();
            int placed = 0;
            for (int i = 0; i < count; ++i) {
                const auto ground = groundAhead(player, *camera, (static_cast<float>(i) - static_cast<float>(count - 1) / 2) * spacing);
                if (!ground)
                    continue; // no room for this one: the others still come
                Placement placement;
                placement.moveTo({(*ground)[0], (*ground)[1] + kAboveGround, (*ground)[2]});
                using Summoner = void (*)(void*, const char**, const Placement*, bool);
                reinterpret_cast<Summoner>(g_parts.summoner)(requests, &name, &placement, false);
                ++placed;
            }
            return placed ? "" : "no room in front of the view";
        },
        why);
}

bool setHour(float hour, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const Object clock = g_parts.clock ? g_parts.clock() : 0;
            if (!g_parts.setHour || !clock)
                return "the game's clock was not found";
            // The clock's day, and the day its last change was made: put back to today's, as the game does after setting the
            // hour (else it takes the change for a night gone by).
            constexpr std::uint32_t kEveryone = ~0u; // told to every player
            std::uint32_t day = 0;
            std::memcpy(&day, reinterpret_cast<const void*>(clock + g_parts.clockDay), sizeof(day));
            using SetHour = void (*)(Object, float share, std::uint32_t, Object scope, float blend, bool); // no scope: the game takes its own
            reinterpret_cast<SetHour>(g_parts.setHour)(clock, hour / kHours, kEveryone, 0, 0, false);
            std::memcpy(reinterpret_cast<void*>(clock + g_parts.clockChangedDay), &day, sizeof(day));
            return "";
        },
        why);
}

bool setWeather(int weather, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            const Object weathers = g_functions.weathers(player.level);
            if (!weathers)
                return "the level has no weather";
            if (weather < 0)
                g_functions.freeWeather(weathers, 0);
            else
                g_functions.holdWeather(weathers, weather, 0);
            return "";
        },
        why);
}

} // namespace xm::chrome
