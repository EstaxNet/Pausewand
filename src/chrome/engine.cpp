// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "chrome/engine.hpp"

#include "chrome/emptied.hpp"

#include "core/amount.hpp"
#include "core/class_layout.hpp"
#include "core/detour.hpp"
#include "core/executable.hpp"
#include "core/guarded.hpp"
#include "core/imports.hpp"
#include "core/own_memory.hpp"
#include "core/tick_queue.hpp"
#include "core/tree_nodes.hpp"
#include "core/utf16_text.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <format>
#include <map>
#include <mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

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
    bool (*levelStopped)(Object);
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
    std::uint32_t (*flags)(Object control);
    const void* (*types)();
    const void* (*type)(const void* types, const char* name, int, bool);
    const void* (*readInt)(Object, const char* field, int*); // none: the object has no such field
    void (*noEntity)(void*);
    Object (*weathers)(Object level);
    void (*holdWeather)(Object, int weather, int); // its last: a token of the engine's, not read
    void (*freeWeather)(Object, int);
    void (*setSpeed)(Object level, float);
    void (*setFov)(Object view, float degrees);
    void (*setPlacement)(Object view, const float* placement); // its axes in columns: right, up, behind, then its place
    void (*localized)(const char* key, std::uintptr_t* text); // a wide text of the engine's, its last one freed
    void (*frame)(Object, void*); // called by the launcher once a frame, on the game's thread
};
Functions g_functions{};

constexpr const char* kSetSpeed = "?TimerSetSpeedUp@ILevel@@QEAAXM@Z";
constexpr const char* kSetFov = "?SetFOV@IBaseCamera@@QEAAXM@Z";
constexpr std::pair<std::size_t, const char*> kExports[] = {
    {offsetof(Functions, level), "?GetLevel@IGSObject@@QEBAPEAVILevel@@XZ"},
    {offsetof(Functions, levelName), "?GetLevelName@ILevel@@UEBAPEBDXZ"},
    {offsetof(Functions, levelLoads), "?IsLoading@ILevel@@QEBA_NXZ"},
    {offsetof(Functions, levelStopped), "?IsTimerFrozen@ILevel@@QEBA_NXZ"},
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
    {offsetof(Functions, flags), "?GetFlags@IControlObject@@QEBA?AW4TYPE@COFlags@@XZ"},
    {offsetof(Functions, types), "GetRTTIManager"},
    {offsetof(Functions, type), "?FindClass@CRTTIManager@@UEBAPEBVCRTTI@@PEBDW4TYPE@FFindClass@1@_N@Z"},
    {offsetof(Functions, readInt), "?GetFieldInt@CRTTIObject@@QEBAPEBV?$CRTTIFieldTyped@H@@V?$string_const@D@ttl@@AEAH@Z"},
    {offsetof(Functions, noEntity), "??0CEntityPointer@cbs@@QEAA@XZ"},
    {offsetof(Functions, weathers), "?GetTimeWeatherSystem@ILevel@@QEBAPEAVCSystem@TimeWeather@@XZ"},
    {offsetof(Functions, holdWeather), "?SetForcedWeather@CSystem@TimeWeather@@QEAAXW4TYPE@EWeather@@VApiDebugAccess@2@@Z"},
    {offsetof(Functions, freeWeather), "?ClearForcedWeather@CSystem@TimeWeather@@QEAAXVApiDebugAccess@2@@Z"},
    {offsetof(Functions, setSpeed), kSetSpeed},
    {offsetof(Functions, setFov), kSetFov},
    {offsetof(Functions, setPlacement), "?SetInvCameraMatrix@IBaseCamera@@QEAAXAEBVmtx34@@@Z"},
    {offsetof(Functions, localized), "?Localized_Get@EngineWrappers@@YAXV?$string_const@D@ttl@@AEAV?$string_base@_W@3@@Z"},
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

EmptiedSeen g_emptied; // the game's thread's

// Another save may have filled them again, at the same addresses. A load may show only as the game's thread stopped.
void forgetEmptiedAtLoad(const Player& player)
{
    static unsigned stalls = 0;
    const unsigned stalled = g_queue.stalls();
    if (std::exchange(stalls, stalled) != stalled || !player.error.empty())
        g_emptied = {};
}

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
    forgetEmptiedAtLoad(player);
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

// The virtual function of an object at that offset in its functions, a `Function*`.
template <typename Function>
Function* virtualOf(Object object, std::size_t offset)
{
    return *reinterpret_cast<Function* const*>(*reinterpret_cast<const std::uintptr_t*>(object) + offset);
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

// ---- The game's own calls to its engine, in its library's import table: what it asks at each frame, changed.

std::atomic<float> g_speed{1};
std::mutex g_changeLock;
ViewChange g_change;                 // under g_changeLock
std::atomic<bool> g_changes{false};  // the view is changed: nothing is looked for otherwise
std::atomic<Object> g_view{0};       // the level's view now, while it is changed

void speedAsked(Object level, float speed)
{
    g_functions.setSpeed(level, speed * g_speed);
}

// The game sets the field of view once it has placed the view: the last of its calls for it.
void fovAsked(Object view, float degrees)
{
    ViewChange change;
    if (g_changes && view == g_view) {
        const std::lock_guard lock(g_changeLock);
        change = g_change;
    }
    constexpr float kLeast = 1, kMost = 170; // degrees a view can have
    g_functions.setFov(view, change.degrees == 0 ? degrees : std::clamp(degrees + change.degrees, kLeast, kMost));
    if (!change.free)
        return;
    Placement placement;
    for (std::size_t axis = 0; axis < change.place.size(); ++axis) {
        float* row = placement.rows + axis * 4;
        row[0] = change.right[axis], row[1] = change.up[axis], row[2] = -change.ahead[axis];
    }
    placement.moveTo(change.place);
    g_functions.setPlacement(view, placement.rows);
}

void ticked()
{
    if (g_changes) {
        auto look = [] {
            const Player player = playerNow();
            g_view = player.error.empty() ? g_functions.view(player.level) : 0;
        };
        if (!guarded(look))
            g_view = 0;
    }
    g_queue.ticked();
}

} // namespace

void setSpeed(float speed)
{
    g_speed = speed;
}

void changeView(const ViewChange& change)
{
    const std::lock_guard lock(g_changeLock);
    g_change = change;
    g_changes = change.free || change.degrees != 0;
}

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
    char engine[MAX_PATH] = {};
    GetModuleBaseNameA(GetCurrentProcess(), reinterpret_cast<HMODULE>(g_engine), engine, MAX_PATH);
    for (const auto& [name, ours] : {std::pair{kSetSpeed, reinterpret_cast<void*>(speedAsked)}, {kSetFov, reinterpret_cast<void*>(fovAsked)}}) {
        void* original = nullptr; // the engine's, found by its name already
        if (!replaceImport(engine, name, 0, ours, &original, reinterpret_cast<void*>(g_game)))
            return std::string("the game does not call ") + name;
    }
    return detour::callBefore(reinterpret_cast<std::uintptr_t>(g_functions.frame), ticked);
}

std::uintptr_t findInGame(const std::string& signature)
{
    return executable::find(g_game, signature);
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
    Camera camera{vector(g_functions.viewPlace, view), vector(g_functions.viewBack, view), vector(g_functions.viewUp, view), g_functions.viewFov(view),
                  vector(g_functions.place, player.control)};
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
            if (!now)
                return kNoView;
            camera = *now;
            camera.stopped = g_functions.levelStopped(player.level);
            return "";
        },
        why);
}

// ---- Items.

constexpr std::uintptr_t kEmptyText = std::uintptr_t{1} << 61; // the engine's empty text

// The text of a key ("&thing_n&") in the game's language; "" when the game has none (it gives a blank, or the key back).
// On the game's thread.
std::string textOf(const std::string& key)
{
    static std::uintptr_t text = kEmptyText; // the engine's memory, kept for the next one
    g_functions.localized(key.c_str(), &text);
    const auto* wide = reinterpret_cast<const wchar_t*>(text & kAddressBits);
    if (!wide || *wide == L'&' || std::wstring_view(wide).find_first_not_of(L" \u00A0") == std::wstring_view::npos)
        return "";
    return withoutMarks(narrowed(std::wstring_view(wide)));
}

std::optional<std::uintptr_t> readPointer(std::uintptr_t place)
{
    const std::uintptr_t pointer = own_memory::readAs<std::uintptr_t>(place).value_or(0) & kAddressBits;
    return pointer ? std::optional(pointer) : std::nullopt;
}

namespace {

const char* textAt(std::uintptr_t place)
{
    const auto* text = reinterpret_cast<const char*>(*reinterpret_cast<const std::uintptr_t*>(place) & kAddressBits);
    return text ? text : "";
}

// The short text of the pointer at a place; "" when it does not read as one.
std::string nameAt(std::uintptr_t place)
{
    constexpr std::size_t kLongest = 128, kPage = 4096; // bytes; a name near the end of the memory there is stops at its page's
    const auto at = readPointer(place);
    char bytes[kLongest + 1] = {}; // its last one stays 0
    if (!at || (!own_memory::readBytes(*at, bytes, kLongest) && !own_memory::readBytes(*at, bytes, std::min(kLongest, kPage - *at % kPage))))
        return "";
    const std::string_view text(bytes);
    const auto ofName = [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; };
    return text.size() < kLongest && std::ranges::all_of(text, ofName) ? std::string(text) : "";
}

// The same two pointers away: some descriptions keep something else there.
std::string nameBehind(std::uintptr_t place)
{
    const auto holder = readPointer(place);
    return holder ? nameAt(*holder) : "";
}

// Where the pointers lead, the first at that far from the object, the next that far from where it leads; 0 when one leads nowhere.
std::uintptr_t behind(std::uintptr_t object, std::span<const std::size_t> path)
{
    for (const std::size_t at : path)
        object = object ? readPointer(object + at).value_or(0) : 0;
    return object;
}

// The name of the picture a description keeps itself; "" for one that shows another item's.
std::string ownPicture(std::uintptr_t description, const Catalog& catalog)
{
    const Catalog::Icon* icon = catalog.iconOf(class_layout::classOf(description));
    return icon && !icon->ofItem ? nameBehind(description + icon->at) : "";
}

std::string pictureOf(std::uintptr_t description, const Catalog& catalog); // below: it asks the items' index

// An item as its description says it. On the game's thread.
Item itemOf(std::uintptr_t description, const Catalog& catalog)
{
    // A name's key: the description's own, else the id's ("&thing_n&"); its detail's the same way ("&thing_d&").
    const std::string id = textAt(description + catalog.id);
    const auto text = [&](std::size_t at, const char* ending) {
        const std::uintptr_t key = *reinterpret_cast<const std::uintptr_t*>(description + at);
        const std::string own = key ? textAt(key) : "";
        return textOf(own.empty() ? "&" + id + ending : own);
    };
    return {id, std::string(class_layout::classOf(description)), text(catalog.title, "_n&"), text(catalog.detail, "_d&"),
            *reinterpret_cast<const std::uint8_t*>(description + catalog.rank), pictureOf(description, catalog)};
}

// The engine's list at a place: where its entries lie and how many (a short one kept in place: how many and one more in
// the pointer's highest byte). None when it does not read as one.
struct List {
    std::uintptr_t first;
    std::uint32_t count;
};
std::optional<List> listThere(std::uintptr_t place)
{
    constexpr int kShortCount = 56;
    constexpr std::uint32_t kMost = 200'000; // more is no list: another version of the game
    const auto list = own_memory::readAs<std::uintptr_t>(place);
    const auto after = own_memory::readAs<std::uint32_t>(place + sizeof(std::uintptr_t));
    if (!list || !after)
        return std::nullopt;
    const auto inPlace = static_cast<std::uint32_t>(*list >> kShortCount);
    const std::uint32_t count = inPlace ? inPlace - 1 : *after;
    if (count > kMost)
        return std::nullopt;
    return List{*list & kAddressBits, count};
}

template <typename Entry>
std::optional<std::span<const Entry>> listAt(std::uintptr_t place)
{
    const auto list = listThere(place);
    return list ? std::optional(std::span(reinterpret_cast<const Entry*>(list->first), list->count)) : std::nullopt;
}

} // namespace

std::vector<std::uintptr_t> rowsNamed(std::uintptr_t place, std::uint32_t size, const std::vector<std::string>& names)
{
    std::vector<std::uintptr_t> rows;
    const auto list = listThere(place);
    for (std::uint32_t i = 0; list && i < list->count; ++i) {
        const std::uintptr_t row = list->first + std::uintptr_t{i} * size;
        const std::string name = nameAt(row);
        if (std::ranges::any_of(names, [&](const std::string& start) { return name.starts_with(start); }))
            rows.push_back(row);
    }
    return rows;
}

namespace {

// `act` on every description the game lists; what is wrong when it lists none. On the game's thread.
template <typename Act>
std::string eachDescription(Act act)
{
    struct Entry {
        std::uintptr_t key, description;
    };
    const std::uintptr_t object = g_parts.catalog ? g_parts.items() : 0;
    if (!object)
        return "the game's list of items is not there";
    const auto list = listAt<Entry>(object + g_parts.catalog->list);
    if (!list)
        return "the game's list of items does not read";
    for (const Entry& entry : *list)
        if (entry.description)
            act(entry.description);
    return "";
}

// What the overlay and the map ask of the items, by the engine's numbers and by their ids.
struct ItemIndex {
    std::unordered_map<std::uint32_t, int> colours;
    std::unordered_map<std::string, std::uint32_t> numbers;
    std::unordered_map<std::string, std::vector<std::string>> bundles; // the ids of those they hold
    std::unordered_map<std::string, std::string> pictures;             // their own, by name
};

ItemIndex readIndex(const Catalog& catalog)
{
    constexpr int kColourBits = 4; // the byte's upper half
    struct Held {
        std::uintptr_t id;
        std::uint64_t count;
    };
    ItemIndex index;
    eachDescription([&](std::uintptr_t description) {
        const std::string id = textAt(description + catalog.id);
        const auto number = *reinterpret_cast<const std::uint32_t*>(description + catalog.number);
        index.numbers[id] = number;
        if (std::string picture = ownPicture(description, catalog); !picture.empty())
            index.pictures[id] = std::move(picture);
        if (catalog.colour)
            index.colours[number] = *reinterpret_cast<const std::uint8_t*>(description + catalog.colour) >> kColourBits;
        if (!catalog.bundle || class_layout::classOf(description) != catalog.bundleClass)
            return;
        if (const auto list = listAt<Held>(description + catalog.bundle))
            for (const Held& held : *list)
                index.bundles[id].push_back(textAt(reinterpret_cast<std::uintptr_t>(&held.id)));
    });
    return index;
}

// Read once, when the game lists them; empty until then, and for good once a fault stopped the reading: it frees nothing
// it had read, and each look would start it again. On the game's thread.
const ItemIndex& itemIndex()
{
    static ItemIndex index;
    static bool reading = false; // still so at the next call: a fault
    if (index.numbers.empty() && !reading && g_parts.catalog && g_parts.catalog->number) {
        reading = true;
        index = readIndex(*g_parts.catalog);
        reading = false;
    }
    return index;
}

// The picture an item shows: its own, or the one of the item its description names.
std::string pictureOf(std::uintptr_t description, const Catalog& catalog)
{
    const Catalog::Icon* icon = catalog.iconOf(class_layout::classOf(description));
    if (!icon || !icon->ofItem)
        return ownPicture(description, catalog);
    const auto& pictures = itemIndex().pictures;
    const auto shown = pictures.find(nameAt(description + icon->at));
    return shown != pictures.end() ? shown->second : "";
}

// The colour of rarity of the item of that number, 0 (white) for one the game does not list. On the game's thread.
int colourOf(std::uint32_t number)
{
    const ItemIndex& index = itemIndex();
    const auto colour = index.colours.find(number);
    return colour != index.colours.end() ? colour->second : 0;
}

} // namespace

bool readItems(std::vector<Item>& items, std::string& why)
{
    return withPlayer( // the game's lists are whole once it has a character
        [&](const Player&) -> std::string {
            return eachDescription([&](std::uintptr_t description) { items.push_back(itemOf(description, *g_parts.catalog)); });
        },
        why);
}

bool readCarried(const Carried& carried, const std::function<std::uintptr_t()>& holder, std::vector<Item>& items, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t object = holder();
            if (!object)
                return "what the player carries is not there";
            for (const std::vector<std::size_t>& path : carried.sections) {
                const std::uintptr_t section = behind(object, path);
                const auto list = section ? listAt<std::uintptr_t>(section + carried.list) : std::nullopt;
                if (!list)
                    return "a section of what the player carries does not read";
                for (const std::uintptr_t item : *list) {
                    const std::uintptr_t description = item ? *reinterpret_cast<const std::uintptr_t*>(item + carried.item) : 0;
                    if (!description)
                        continue;
                    items.push_back(itemOf(description, *g_parts.catalog));
                    items.back().count = *reinterpret_cast<const std::int32_t*>(item + carried.count);
                }
            }
            return "";
        },
        why);
}

bool readTaken(const Carried& carried, const std::function<std::uintptr_t()>& holder, const std::vector<std::string>& ids, std::vector<bool>& taken, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const ItemIndex& index = itemIndex();
            if (index.numbers.empty())
                return "the game's list of items does not read";
            const std::uintptr_t at = behind(holder(), std::span(carried.taken).first(carried.taken.size() - 1));
            const auto list = at ? listAt<std::uint64_t>(at + carried.taken.back()) : std::nullopt; // the number, then how many
            if (!list)
                return "what the player collected does not read";
            std::unordered_set<std::uint32_t> numbers;
            for (const std::uint64_t entry : *list)
                numbers.insert(static_cast<std::uint32_t>(entry));
            const auto had = [&](const std::string& id) {
                const auto number = index.numbers.find(id);
                return number != index.numbers.end() && numbers.contains(number->second);
            };
            for (const std::string& id : ids) {
                const auto bundle = index.bundles.find(id);
                taken.push_back(bundle != index.bundles.end() ? std::ranges::all_of(bundle->second, had) : had(id));
            }
            return "";
        },
        why);
}

bool removeItem(const std::string& id, int count, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            using Remove = bool (*)(Object player, const char* const* id, int count, bool, void*);
            if (!g_parts.remove)
                return "the game's own way of removing an item was not found";
            const char* name = id.c_str();
            return reinterpret_cast<Remove>(g_parts.remove)(player.object, &name, count, false, nullptr) ? "" : "the game refused it";
        },
        why);
}

bool giveItem(const std::string& id, int count, std::size_t holder, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            using Give = bool (*)(std::uintptr_t inventory, Object player, const char* const* id, int count, bool, void*, void*);
            const std::uintptr_t inventory = *reinterpret_cast<const std::uintptr_t*>(player.object + holder);
            if (!g_parts.give || !inventory)
                return "the game's own way of giving an item was not found";
            const char* name = id.c_str();
            return reinterpret_cast<Give>(g_parts.give)(inventory, player.object, &name, count, false, nullptr, nullptr) ? "" : "the game refused it";
        },
        why);
}

bool callOf(const std::function<std::uintptr_t()>& object, std::size_t offset, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t holder = object();
            if (!holder)
                return "its object does not read";
            virtualOf<void*(Object)>(holder, offset)(holder);
            return "";
        },
        why);
}

bool callWith(std::uintptr_t function, std::uintptr_t ask, const std::function<std::uintptr_t()>& object, std::uint32_t with, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t holder = object();
            if (!holder)
                return "its object does not read";
            // Its third argument, which not every such function has: none.
            const auto yes = [&](std::uintptr_t at) { return reinterpret_cast<bool (*)(Object, std::uint32_t, void*)>(at)(holder, with, nullptr); };
            if (ask && !yes(ask))
                return "the game does not allow it now";
            return yes(function) ? "" : "the game refused";
        },
        why);
}

bool askView(std::uintptr_t function, bool third, std::string& why)
{
    return withPlayer(
        [&](const Player& player) -> std::string {
            constexpr bool kAsked = true; // false: a moment of the game's, which takes back what was asked after it
            reinterpret_cast<void (*)(Object player, bool, bool)>(function)(player.object, third, kAsked);
            return "";
        },
        why);
}

namespace {

struct Component {
    Object object = 0;
    std::uintptr_t table = 0; // its virtual functions when found: others there since, the slot is another component's
};

// The pointer at an offset of an object; 0 when it does not read, or without the object.
std::uintptr_t pointerIn(std::uintptr_t object, std::size_t offset)
{
    return object ? readPointer(object + offset).value_or(0) : 0;
}

// The numbers of the skills learnt with points, of the kinds of a forget line: all read before any is forgotten, which
// changes the tree.
std::vector<std::int16_t> boughtSkills(const Forget& line, std::uintptr_t tree, std::uintptr_t skills)
{
    constexpr std::size_t kMostLearnt = 1000; // far above any game's skills
    const auto withPoints = [&](std::int16_t number) {
        const std::uintptr_t skill = number < 0 ? 0 : pointerIn(skills, number * sizeof(void*));
        return skill && own_memory::readAs<std::uint8_t>(skill + line.bought).value_or(0) != 0 &&
               std::ranges::contains(line.kinds, own_memory::readAs<std::int32_t>(skill + line.kind));
    };
    std::vector<std::int16_t> numbers;
    for (const std::uintptr_t node : treeNodes(tree, kMostLearnt)) {
        const auto number = own_memory::readAs<std::int16_t>(node - line.number);
        if (number && own_memory::readAs<std::int32_t>(node - line.how) == 0 && withPoints(*number))
            numbers.push_back(*number);
    }
    return numbers;
}

// The components of that class in the engine's pool: one block of memory they lie in side by side, each on a slot's start.
std::vector<Component> componentsOf(std::uintptr_t pool, const std::string& type)
{
    constexpr std::size_t kSlot = 16, kBlock = 0x1000; // bytes: a component's alignment, a page read at once
    constexpr std::size_t kMost = 1u << 30;            // of the pool: never past it
    std::vector<Component> found;
    const auto [first, last] = executable::extent(g_game);
    const auto inGame = [&](std::uintptr_t at) { return at > first && at < last && at % sizeof(void*) == 0; };
    const auto isClass = [&](std::uintptr_t table) {
        const auto part = reinterpret_cast<std::uintptr_t>(&table); // as an object starts
        const bool named = inGame(own_memory::readPointer(table - sizeof(void*)).value_or(0)); // it says its class
        return named && class_layout::startsObject(part) && class_layout::classOf(part) == type;
    };
    std::map<std::uintptr_t, bool> tables; // the virtual functions met, in the game's library: whether each is the class's
    std::uintptr_t block[kBlock / sizeof(std::uintptr_t)];
    std::size_t size = 0;
    for (std::uintptr_t at = pool; at - pool < kMost; at += size) {
        size = kBlock - at % kBlock; // to its page's end: the pool may start within one, and its last page still reads whole
        if (!own_memory::readBytes(at, block, size))
            break;
        for (std::size_t i = 0; i < size; i += kSlot) {
            const std::uintptr_t table = block[i / sizeof(std::uintptr_t)];
            if (!inGame(table))
                continue;
            const auto [known, added] = tables.try_emplace(table, false);
            if (added)
                known->second = isClass(table);
            if (known->second)
                found.push_back({at + i, table});
        }
    }
    return found;
}

} // namespace

bool callOnAll(std::uintptr_t function, const std::function<std::uintptr_t()>& pool, const Each& each, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t start = pool();
            const std::vector<Component> components = start ? componentsOf(start, each.type) : std::vector<Component>();
            if (components.empty())
                return "no " + each.type + " found";
            std::size_t faults = 0;
            for (const Component& component : components) { // one's call may take others away
                const Object object = component.object;
                const auto set = [&](std::size_t at) { return own_memory::readAs<std::uint8_t>(object + at).value_or(0) != 0; };
                const bool wanted = !(each.done && set(each.done)) && !(each.open && !set(each.open));
                if (!wanted || own_memory::readPointer(object) != component.table)
                    continue;
                auto call = [&] { reinterpret_cast<void (*)(Object)>(function)(object); };
                faults += !guarded(call); // each apart: one the game cannot take leaves the others theirs
            }
            return faults ? std::format("a fault in the game's code, caught, for {} of {}; the others done", faults, components.size()) : "";
        },
        why);
}

bool forgetBought(const Forget& line, const std::function<std::uintptr_t()>& object, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t from = object();
            const std::uintptr_t keeper = pointerIn(from, line.learnt.holder);
            const std::uintptr_t skills = pointerIn(pointerIn(from, line.skills.holder), line.skills.in);
            if (!keeper || !skills)
                return "its object does not read";
            const std::vector<std::int16_t> numbers = boughtSkills(line, pointerIn(keeper, line.learnt.in), skills);
            constexpr int kEveryLevel = -1;
            for (const std::int16_t number : numbers)
                virtualOf<bool(Object, int number, int levels)>(keeper, line.call)(keeper, number, kEveryLevel);
            return numbers.empty() ? "no skill bought with points" : "";
        },
        why);
}

bool addAmount(const Amount& line, const std::function<std::uintptr_t()>& object, int amount, int& added, std::string& why)
{
    return withPlayer(
        [&](const Player&) -> std::string {
            const std::uintptr_t holder = object();
            const auto now = holder ? own_memory::readAs<std::int32_t>(holder + line.at) : std::nullopt;
            if (!now || *now < 0)
                return "what there is does not read";
            added = amountAdded(*now, amount) - *now;
            if (added < 0 && line.gain)
                return "the game only adds some";
            const std::uintptr_t noText = kEmptyText; // a reason some of these functions take
            if (added)
                virtualOf<void*(Object, long long amount, int with, const std::uintptr_t* reason)>(holder, line.call)(holder, added, line.with, &noText);
            return "";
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

// A character's health now, and what it lies in; none when its line gives no path or the game made it none.
struct Health {
    Object holder = 0;
    float now = 0, most = 0;
};
std::optional<Health> healthOf(Object script, const std::optional<HealthPath>& path)
{
    std::optional<std::uintptr_t> at = script;
    for (std::size_t i = 0; path && at && i < path->hops.size(); ++i)
        at = own_memory::readPointer(*at + path->hops[i]);
    if (!path || !at)
        return std::nullopt;
    const auto now = own_memory::readAs<float>(*at + path->health), most = own_memory::readAs<float>(*at + path->most);
    return now && most && *most > 0 ? std::optional(Health{*at, *now, *most}) : std::nullopt;
}

constexpr std::uint32_t kShown = 0x28; // the engine's flags of an object drawn: both off for one picked up, or too far

// Whether nothing is left in an object of that class: its list says so at any distance, its byte is remembered from when
// the player was near. One that does not read keeps its mark.
bool emptied(const MarkClass& type, Object script, Object control, const Vec3& player)
{
    if (type.contents == 0)
        return false;
    if (!type.emptyByte) {
        const auto list = listThere(script + type.contents);
        return list && list->count == 0;
    }
    const bool now = own_memory::readAs<std::uint8_t>(script + type.contents).value_or(0) != 0;
    return g_emptied.emptied(control, vector(g_functions.place, control), player, now);
}

// Whether the line leaves out an object of its classes and presets: emptied, not drawn, or too common.
bool leftOut(const MarkLine& mark, const MarkClass& type, Object script, Object control, const Vec3& player)
{
    if (emptied(type, script, control, player) || (mark.shown && (g_functions.flags(control) & kShown) != kShown))
        return true;
    int value = 0;
    if (!mark.unlessField.empty() && g_functions.readInt(script, mark.unlessField.c_str(), &value) && value == mark.unlessValue)
        return true;
    return mark.leastColour > 0 && colourOf(own_memory::readAs<std::uint32_t>(script + mark.item).value_or(0)) < mark.leastColour;
}

// `act(script, control, its presets)` for each of the mark line's objects within `range` metres of the player; "" or why
// not. On the game's thread.
template <typename Act>
std::string eachAround(const Player& player, const MarkLine& mark, float range, Act act)
{
    const Vec3 at = vector(g_functions.place, player.control);
    const float centre[4] = {at[0], at[1], at[2]};
    for (const MarkClass& wanted : mark.classes) {
        const void* type = g_functions.type(g_functions.types(), wanted.name.c_str(), 0, false);
        if (!type)
            return "the engine has no class " + wanted.name;
        static ObjectList list; // the game's thread's; kept, the engine's memory: it only grows
        list.size = 0;          // the engine adds to what the list holds
        int count = 0;
        g_functions.around(player.level, &list, centre, range, type, false, &count);
        for (std::uint32_t i = 0; i < list.size; ++i) {
            const Object control = reinterpret_cast<const Object*>(list.items)[i];
            const Object script = class_layout::baseOf(control, "IGSObject");
            if (!script)
                continue;
            const char* given = g_functions.presets(script); // null: it has none
            const char* presets = given ? given : "";
            if (mark.names(presets) && !leftOut(mark, wanted, script, control, at))
                act(script, control, presets);
        }
    }
    return "";
}

// A control object's transform is one of a block's, its matrix in the block's: what the engine's own GetWorldPosition
// reads. It moves there at each frame, never far from what that call says (the block's other matrices, the drawing's,
// are empty for some objects).
constexpr std::uintptr_t kControlEntity = 0x08, kEntityTransform = 0x148; // from the object to its transform
constexpr std::uintptr_t kTransformBlock = 0x20, kTransformIndex = 0x28;  // a transform: its block, its number in it
constexpr std::uint32_t kIndexBits = 0xFFF;
constexpr std::uintptr_t kBlockMatrices = 0x70;
using Matrix = std::array<float, 12>; // three rows of four, the place at each one's end

std::uintptr_t transformOf(Object control)
{
    const auto entity = own_memory::readPointer(control + kControlEntity);
    return entity ? own_memory::readPointer(*entity + kEntityTransform).value_or(0) : 0;
}

} // namespace

std::optional<Vec3> placeKept(std::uintptr_t placeAt)
{
    const auto block = own_memory::readPointer(placeAt + kTransformBlock);
    const auto index = own_memory::readAs<std::uint32_t>(placeAt + kTransformIndex);
    const auto matrices = block ? own_memory::readPointer(*block + kBlockMatrices) : std::nullopt;
    const auto matrix = matrices && index ? own_memory::readAs<Matrix>(*matrices + (*index & kIndexBits) * sizeof(Matrix)) : std::nullopt;
    return matrix ? std::optional(Vec3{(*matrix)[3], (*matrix)[7], (*matrix)[11]}) : std::nullopt;
}

bool readAround(const MarkLine& mark, float range, std::vector<Found>& found, std::string& why)
{
    return withPlayer(
        [&](const Player& player) {
            return eachAround(player, mark, range, [&](Object script, Object control, const char* presets) {
                const auto health = healthOf(script, mark.health);
                if (!health || health->now > 0) // the dead left out
                    found.push_back({script, vector(g_functions.place, control), presets, health ? std::min(health->now / health->most, 1.0f) : -1,
                                     transformOf(control)});
            });
        },
        why);
}

bool killAround(const MarkLine& mark, std::size_t kill, float range, int& killed, std::string& why)
{
    return withPlayer(
        [&](const Player& player) {
            return eachAround(player, mark, range, [&](Object script, Object, const char*) {
                const auto health = healthOf(script, mark.health);
                if (!health || health->now <= 0)
                    return;
                virtualOf<void(Object)>(health->holder, kill)(health->holder);
                ++killed;
            });
        },
        why);
}

namespace {

constexpr float kAhead = 3;           // metres from the player to a character summoned
constexpr float kFarthestBehind = 6;  // a view that far behind the player at most is theirs (third person), farther a free camera
constexpr float kClear = 0.6f;        // kept between it and a wall
constexpr float kNearest = 1.2f;      // nearer the player, no room
constexpr float kDeepest = 6;         // the ground looked for this far under the view
constexpr float kAboveGround = 0.05f; // put that high over it: not caught in the floor

// How far before the view the player stands, along its heading (x, z); 0 when it is no view of theirs, or from their eyes.
float beforeView(const Camera& camera, float x, float z)
{
    const float before = (camera.player[0] - camera.place[0]) * x + (camera.player[2] - camera.place[2]) * z;
    return before > 0 && before < kFarthestBehind ? before : 0;
}

// The ground kAhead metres in front of the player (of the view, a free camera's) and `side` to the right, before any wall in
// the way; none without room or ground.
std::optional<Vec3> groundAhead(const Player& player, const Camera& camera, float side)
{
    const float length = std::hypot(camera.ahead[0], camera.ahead[2]);
    constexpr float kLeastGround = 0.05f; // looking straight up or down: no way along the ground
    if (length < kLeastGround)
        return std::nullopt;
    const float x = camera.ahead[0] / length, z = camera.ahead[2] / length;
    const float toPlayer = beforeView(camera, x, z), ahead = toPlayer + kAhead;
    const float reachX = x * ahead + z * side, reachZ = z * ahead - x * side;
    const float reach = std::hypot(reachX, reachZ);
    const float wayX = reachX / reach, wayZ = reachZ / reach;
    const Vec3& from = camera.place;
    float distance = reach;
    if (const auto wall = hit(player, from, {from[0] + wayX * (reach + kClear), from[1], from[2] + wayZ * (reach + kClear)}))
        distance = std::min(distance, std::hypot((*wall)[0] - from[0], (*wall)[2] - from[2]) - kClear);
    if (distance < toPlayer + kNearest)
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
