// The Overlay page. Once a second, on the holder's thread, the live objects the mark lines name, within range, become
// points (a place, a label, a color, a distance); at each frame the menu is closed, the menu's overlay draws them where
// the player's camera sees them (the camera read at that frame), or as an arrow at the screen's edge. The detector beeps
// faster and higher as the player nears the closest point of a line marked "beep" (the treasures).

#include "overlay.hpp"

#include "descriptions.hpp"
#include "objects.hpp"
#include "world_map.hpp"
#include "../common/map_page.hpp"
#include "../common/overlay_alerts.hpp"
#include "../common/overlay_screen.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <ranges>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace overlay {
namespace {

const PwHost* g_host = nullptr;
std::vector<xm::ManifestDetect> g_lines;

// The page's switches and choices (overlay_screen's), and this module's own: written by the menu's thread, the others
// read them through std::atomic_ref.
screen::Switches g_switches;
bool g_marker = true;  // "Map marker"
bool g_herbalist = false; // "Herbalist"
constexpr double kCmPerMetre = 100; // Unreal's unit
constexpr double metres(double cm)
{
    return cm / kCmPerMetre;
}
float rangeCm()
{
    return static_cast<float>(g_switches.rangeMetres() * kCmPerMetre);
}
constexpr double kLiftCm = 50;          // a marker a little above the place (an actor's root is at its feet)
constexpr double kDegrees = 3.14159265358979 / 180.0;

struct Point {
    double x, y, z;
    std::size_t line;
    float distance; // centimetres
    std::uintptr_t object = 0; // what made it (0 for the map's marker)
    std::int32_t index = -1;   // its index in the object table: another object made at its address is not it
    std::string title; // the item's, or empty
    int value = -1;    // its price, -1 if none
    int rarity = -1;   // its rarity, -1 if none
    bool stolen = false, locked = false;
    bool missing = false; // an ingredient a recipe lacks (the herbalist)
    float bar = -1;    // the bar's fill, 0 to 1, -1 if none
};

Sources g_sources;
// Where the game's "show the mouse cursor" bit is (its player controller's bShowMouseCursor) and its mask, found by
// each look; 0 while unknown. Read at each frame to hide the marks over the game's map and menus.
std::atomic<std::uintptr_t> g_cursorAt = 0;
std::atomic<std::uint8_t> g_cursorMask = 0;
std::unordered_set<std::uintptr_t> g_missing; // the holder's thread only
constexpr unsigned long long kRecipesMs = 30000; // the recipes asked again after this
constexpr unsigned long long kRecipesRetryMs = 5000; // or after this when they could not be asked yet
constexpr double kStrideCm = 2500; // more in a second is a jump of the game's (fast travel, a teleport), not walked
constexpr std::uint32_t kMarkerColor = 0xFFFFFFFF;
// The rarities' colors (0xAABBGGRR), from junk to mythic.
constexpr std::uint32_t kQuestColor = 0xFF30E8FF; // yellow: a quest item, whatever its rarity's place
constexpr std::array<std::uint32_t, 7> kRarityColors{0xFF9A9A9A, 0xFFF0F0F0, 0xFF5AD25A, 0xFFFFA04A, 0xFFF060C8, 0xFF30A0FF, 0xFF4040FF};

// Whether `object` passes a line's conditions (without `states`: its named and tagged ones only, what it is rather
// than whether it is used up).
bool passes(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line, bool states = true);
std::uintptr_t definitionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line);
std::optional<objects::FieldAt> lineField(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line,
                                          std::string_view path);
// A number a path of fields leads to: an attribute's current value, a float or an int; 0 if unreadable.
float numberAt(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& path);

// Where the camera's view is (PlayerCameraManager's CameraCachePrivate.POV), and the places in it, as reflection gives
// them: a location and a rotation of doubles (UE5) or floats (UE4), the field of view, the aspect ratio (-1 if none).
struct View {
    std::uintptr_t pov = 0;
    std::int32_t location = 0, rotation = 0, fov = -1, aspect = -1;
    bool doubles = true;
};

// What the holder's thread publishes, under g_lock; draw() copies it whole.
struct Shared {
    std::vector<Point> points; // the latest look
    View view;
    std::array<double, 3> here{}; // the player's place at the last look
    std::optional<std::array<double, 3>> markerAt; // the map's marker
    // The session so far, since the game started: per line, what was used up before the player (a chest emptied, a
    // plant gathered) or killed; the distance walked.
    std::vector<int> done;
    double walkedCm = 0;
    std::optional<mappage::Goal> goal; // the Map tab's route's first stop (metres), guided to with the overlay off too
};
std::mutex g_lock;
Shared g_shared;
std::atomic<int> g_axis = 1; // the local player's AspectRatioAxisConstraint: 0 vertical field kept, 1 horizontal, 2 major axis
std::atomic<float> g_nearest = -1; // centimetres to the closest point of a "beep" line, -1 if none
std::atomic<float> g_enemyNear = -1; // centimetres to the closest point of a "hostile" line, -1 if none
std::atomic<bool> g_looking = false; // a look queued or running: the next waits
// When the points were last looked for: the holder runs only with a character there, so at the main menu or during a
// load they would be the last world's; older than this, they are not drawn.
std::atomic<unsigned long long> g_lookedAt = 0;
constexpr unsigned long long kStaleMs = 10000; // the holder's thread is shared: a look may wait a few seconds
// The object table is walked a slice per look: the objects of the mark lines' classes found there are the
// candidates each look weighs (a full walk each second would keep the holder's thread, which holds the values, busy).
constexpr std::size_t kSlice = 60000;
// The last look within this, the session follows on: what was used up meanwhile and the way walked count.
constexpr unsigned long long kFollowedMs = 3000;
struct Candidate {
    std::uintptr_t object;
    std::int32_t index; // its InternalIndex: an object freed and another made at its address is not taken for it
    const std::vector<std::size_t>* lines;
};

std::vector<Candidate> g_candidates; // the holder's thread only: the mark lines' objects walked so far
std::vector<Thing> g_things;         // under g_lock: the +map lines' things of the last pass
unsigned long long g_thingsAt = 0;   // under g_lock: when
unsigned g_walks = 0;                // the holder's thread only: whole walks of the object table so far (walk)
unsigned g_thingsWalks = 0;          // under g_lock: g_walks at the last pass

bool readGame(std::uintptr_t address, void* to, std::size_t size)
{
    return g_host->read(address, to, size);
}

using objects::fieldOf;

// Whether a point is still to be shown: alive (objects::alive), and not marked unreachable in its table entry, which
// on UE4 is the first sign of an actor destroyed (its pending kill is not read). Only for what is drawn: the bit's
// meaning varies between engine versions, so nothing else acts on it.
bool shown(const xm::unreal::Reader& ue, std::uintptr_t object, std::int32_t index)
{
    constexpr std::uint32_t kUnreachable = 1u << 28; // EInternalObjectFlags
    std::uint32_t internal = 0;
    const std::uintptr_t entry = ue.flagsOf(object);
    return objects::alive(ue, *g_host, object, index) && !(entry && g_host->read(entry, &internal, 4) && (internal & kUnreachable));
}

// Whether the points are too old to show (the last world's, or the holder's thread stuck).
bool stale()
{
    const unsigned long long lookedAt = g_lookedAt; // before the clock: one stored in between would wrap
    return GetTickCount64() - lookedAt > kStaleMs;
}

// The map's marker is the point past the last mark line.
bool isMapMarker(const Point& point)
{
    return point.line == g_lines.size();
}

// The camera's view: PlayerCameraManager.CameraCachePrivate.POV, looked for at each look (a level loaded makes another
// camera manager), and how its field of view is kept (the local player's setting).
void findCamera(const xm::unreal::Reader& ue)
{
    const std::uintptr_t controller = ue.playerController();
    const std::uintptr_t managerAt = controller ? objects::fieldAddress(ue, *g_host, controller, "PlayerCameraManager") : 0;
    std::uintptr_t manager = 0;
    if (!managerAt || !readGame(managerAt, &manager, 8) || !manager)
        return;
    const auto cache = fieldOf(ue, ue.classOf(manager), "CameraCachePrivate");
    const auto pov = cache && cache->structure ? fieldOf(ue, cache->structure, "POV") : std::nullopt;
    if (!pov || !pov->structure)
        return;
    const auto location = fieldOf(ue, pov->structure, "Location");
    const auto rotation = fieldOf(ue, pov->structure, "Rotation");
    const auto fov = fieldOf(ue, pov->structure, "FOV");
    const auto aspect = fieldOf(ue, pov->structure, "AspectRatio");
    if (!location || !rotation || !fov)
        return;
    // The local player's AspectRatioAxisConstraint (the controller's Player, not a class's defaults: a game's own
    // LocalPlayer class or its settings may change it): 0 keeps the vertical field of view, 1 the horizontal one.
    if (const std::uintptr_t player = objects::follow(ue, *g_host, controller, std::string_view("Player")))
        if (const auto axis = fieldOf(ue, ue.classOf(player), "AspectRatioAxisConstraint")) {
            std::uint8_t value = 1;
            if (readGame(player + static_cast<std::uintptr_t>(axis->offset), &value, 1))
                g_axis = value;
        }
    const std::lock_guard lock(g_lock);
    g_shared.view = {manager + static_cast<std::uintptr_t>(cache->offset + pov->offset), location->offset, rotation->offset, fov->offset,
              aspect ? aspect->offset : -1, location->size == 24};
}

// The item definitions' titles, from the inventory's catalog: taken once it is read (it fills once a game is loaded),
// asked again at each look until then. The holder's thread only.
std::unordered_map<std::uintptr_t, std::string> g_titles;
std::unordered_map<std::string, std::uintptr_t> g_byTag; // the catalog's ids: an item named by its table row
std::unordered_map<std::uintptr_t, std::uintptr_t> g_defaults; // an item class's default object, as the catalog found it

void takeTitles(std::uintptr_t pawn)
{
    static std::uintptr_t takenFor = 0; // another character: the catalog is read again, its classes maybe elsewhere
    if (std::exchange(takenFor, pawn) != pawn)
        g_titles.clear();
    if (!g_titles.empty() || !g_sources.catalog)
        return;
    g_byTag.clear();
    g_defaults.clear();
    for (const auto& item : g_sources.catalog()) {
        g_titles.emplace(item.definition, item.title);
        g_byTag.emplace(item.tag, item.definition);
        if (item.defaults)
            g_defaults.emplace(item.definition, item.defaults);
    }
}

std::string titleOf(std::uintptr_t definition)
{
    const auto found = g_titles.find(definition);
    return found == g_titles.end() ? std::string{} : found->second;
}

// Whether `object` is of one of the classes a mark line names, separated by '|' (the kinds of merchants).
bool isAny(const xm::unreal::Reader& ue, std::uintptr_t object, std::string_view classes)
{
    for (const auto part : std::views::split(classes, '|'))
        if (ue.isA(object, std::string(std::string_view(part))))
            return true;
    return false;
}

// The next slice of the object table: its objects of the mark lines' classes join the candidates, those of the
// slice that were and no longer are (freed, replaced) leave.
void walk(const xm::unreal::Reader& ue, std::vector<Candidate>& candidates)
{
    // Per class: its InternalIndex (a class unloaded and another made at its address is weighed again) and the lines it
    // may answer.
    static std::unordered_map<std::uintptr_t, std::pair<std::int32_t, std::vector<std::size_t>>> ofLines;
    static std::size_t cursor = 0;
    const std::size_t count = ue.objectCount();
    if (cursor >= count) {
        cursor = 0;
        ++g_walks;
    }
    const std::size_t end = std::min(count, cursor + kSlice);
    std::erase_if(candidates, [&](const Candidate& c) {
        // seen again below; past the table's end (it shrank) never walked again
        return (c.index >= static_cast<std::int32_t>(cursor) && c.index < static_cast<std::int32_t>(end)) || c.index >= static_cast<std::int32_t>(count);
    });
    for (std::size_t i = cursor; i < end; ++i) {
        const std::uintptr_t object = ue.object(i);
        if (!object)
            continue;
        const std::uintptr_t structure = ue.classOf(object);
        const std::int32_t classIndex = objects::indexOf(*g_host, structure);
        const auto [known, added] = ofLines.try_emplace(structure);
        auto& [knownIndex, lines] = known->second;
        if (added || knownIndex != classIndex || classIndex < 0) {
            knownIndex = classIndex;
            lines.clear(); // in place: the candidates of the class gone point here, and are freed
            for (std::size_t l = 0; l < g_lines.size(); ++l)
                if (isAny(ue, object, g_lines[l].objectClass))
                    lines.push_back(l);
        }
        if (!lines.empty())
            candidates.push_back({object, static_cast<std::int32_t>(i), &lines});
    }
    cursor = end;
}

// What a candidate is now: the point it makes, or none (freed, out of range, used up, switched off, below the minimum
// value, dead).
std::optional<Point> pointOf(const xm::unreal::Reader& ue, const Candidate& candidate, const std::array<double, 3>& here, float range,
                             int minimum, const std::function<bool(std::uintptr_t)>& hostile)
{
    const std::uintptr_t object = candidate.object;
    if (!shown(ue, object, candidate.index))
        return std::nullopt; // freed since its slice was walked
    // A component: the actor it belongs to gives the place.
    std::uintptr_t actor = object;
    auto at = objects::placeOf(ue, *g_host, object);
    if (!at && !(at = objects::placeOf(ue, *g_host, actor = ue.outerOf(object))))
        return std::nullopt;
    const double dx = (*at)[0] - here[0], dy = (*at)[1] - here[1], dz = (*at)[2] - here[2];
    const float distance = static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
    if (distance > range || ue.nameOf(object).starts_with("Default__")) // a name is slow to read: the near ones only
        return std::nullopt;
    // The first line it passes; a line switched off keeps it from the next ones (rare equipment is no plain item).
    std::size_t index = g_lines.size();
    for (const std::size_t l : *candidate.lines)
        // Without the game's list of enemies (no hostiles line), a hostile line's conditions alone say who is one; a line
        // without any marks no one (the player's own character would pass).
        if (passes(ue, object, g_lines[l]) &&
            (!g_lines[l].hostile || (g_sources.hostile ? hostile && hostile(actor) : !g_lines[l].conditions.empty()))) {
            index = l;
            break;
        }
    if (index == g_lines.size() || !g_switches.lineShown(index))
        return std::nullopt;
    const xm::ManifestDetect& line = g_lines[index];
    const auto readAt = [&](const std::string& path, void* to, std::size_t size) {
        const std::uintptr_t address = path.empty() ? 0 : objects::fieldAddress(ue, *g_host, object, path);
        return address && readGame(address, to, size);
    };
    const std::uintptr_t definition = definitionOf(ue, object, line);
    // A path starting with '@' is read on that definition; a price kept as a float is read as one.
    const auto readItem = [&](const std::string& path, void* to, std::size_t size) {
        if (!path.starts_with('@'))
            return readAt(path, to, size);
        const auto field = lineField(ue, object, line, path);
        if (!field)
            return false;
        if (field->field.type == "FloatProperty" && size == 4) { // a price kept as a float
            float number = 0;
            const std::int32_t whole = readGame(field->address, &number, 4) ? static_cast<std::int32_t>(number) : 0;
            std::memcpy(to, &whole, 4);
            return true;
        }
        return readGame(field->address, to, size);
    };
    // Its price: below the page's minimum, a line with a price leaves it out (one without has no minimum).
    std::int32_t value = 0;
    const bool priced = readItem(line.valuePath, &value, 4);
    if (!line.valuePath.empty() && minimum > 0 && (!priced || value < minimum))
        return std::nullopt;
    Point point{(*at)[0], (*at)[1], (*at)[2] + kLiftCm, index, distance, object, candidate.index};
    // What names, colors and marks it: its item's title and price, its rarity, theft, a lock.
    if (definition) {
        point.title = titleOf(definition);
        point.missing = g_missing.contains(definition);
    }
    if (priced)
        point.value = value;
    std::uint8_t flag = 0;
    if (readItem(line.rarityPath, &flag, 1) && (line.rarityHighest < 0 || flag <= line.rarityHighest || flag == line.rarityQuest))
        point.rarity = flag;
    point.stolen = readAt(line.stolenPath, &flag, 1) && flag;
    point.locked = readAt(line.lockedPath, &flag, 1) && flag;
    if (!line.barPath.empty()) {
        const float now = numberAt(ue, object, line.barPath), most = numberAt(ue, object, line.barMaxPath);
        if (now <= 0)
            return std::nullopt; // dead
        point.bar = most > 0 ? std::clamp(now / most, 0.0f, 1.0f) : 1.0f;
    }
    return point;
}

// What the player's recipes lack (the herbalist's), asked again every 30 s while it is on.
void askRecipes(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool settled)
{
    static unsigned long long recipesAt = 0;
    if (!std::atomic_ref(g_herbalist).load() || !settled) { // off, or another character: asked as soon as on and settled
        g_missing.clear();
        recipesAt = 0;
    } else if (g_sources.missing && GetTickCount64() - recipesAt > kRecipesMs) {
        auto missing = g_sources.missing(ue, pawn);
        // Not askable yet (what the player carries not read, the recipes' object not there): asked again sooner.
        recipesAt = GetTickCount64() - (missing ? 0 : kRecipesMs - kRecipesRetryMs);
        g_missing = missing ? std::move(*missing) : std::unordered_set<std::uintptr_t>{};
    }
}

// The lines of what the last look had and this one (`points`) has not, still alive: used up before the player, or
// killed, if it no longer passes its line (its state changed) or its bar is empty; anything else (out of range, an
// enemy no longer listed) is no event. Without `followed` (the last look long ago), nothing is compared.
std::vector<std::size_t> usedUp(const xm::unreal::Reader& ue, const std::vector<Point>& points, bool followed)
{
    struct Seen {
        std::uintptr_t object;
        std::int32_t index;
        std::size_t line;
        bool operator==(const Seen&) const = default;
    };
    static std::vector<Seen> before;
    if (!followed)
        before.clear();
    std::vector<Seen> now;
    for (const Point& point : points)
        now.push_back({point.object, point.index, point.line});
    std::vector<std::size_t> done;
    for (const auto& [object, objectIndex, l] : before) {
        if (std::ranges::contains(now, Seen{object, objectIndex, l}) || !g_switches.lineShown(l) || !shown(ue, object, objectIndex))
            continue; // still there, switched off, or freed (another object may be at its address)
        const xm::ManifestDetect& line = g_lines[l];
        if (!passes(ue, object, line) || (!line.barPath.empty() && numberAt(ue, object, line.barPath) <= 0))
            done.push_back(l);
    }
    before = std::move(now);
    return done;
}

// What the mark lines name around the player, now.
// The character's controller's bShowMouseCursor: its byte and its bit. A bool of a bit field has no mask in what the
// reader gives, but the engine declares these bools in order from the lowest bit, and reflection lists them in that
// order: the field's rank among the bools at its offset is its bit.
void findCursor(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const std::int32_t controllerAt = pawn ? ue.offsetOf(ue.classOf(pawn), "Controller") : -1;
    std::uintptr_t controller = 0;
    if (controllerAt < 0 || !g_host->read(pawn + static_cast<std::uintptr_t>(controllerAt), &controller, 8) || !controller) {
        g_cursorAt = 0;
        return;
    }
    static std::uintptr_t knownClass = 0;
    static std::int32_t offset = -1;
    static std::uint8_t mask = 0;
    if (const std::uintptr_t structure = ue.classOf(controller); structure != knownClass) {
        knownClass = structure;
        offset = -1;
        for (std::uintptr_t c = structure; c && offset < 0; c = ue.superOf(c)) {
            const auto fields = ue.fields(c);
            const auto cursor = std::ranges::find(fields, std::string("bShowMouseCursor"), &xm::unreal::Field::name);
            if (cursor == fields.end())
                continue;
            int rank = 0;
            for (auto f = fields.begin(); f != cursor; ++f)
                rank += f->type == "BoolProperty" && f->offset == cursor->offset;
            offset = rank < 8 ? cursor->offset : -1;
            mask = static_cast<std::uint8_t>(1u << rank);
        }
    }
    g_cursorMask = mask;
    g_cursorAt = offset >= 0 ? controller + static_cast<std::uintptr_t>(offset) : 0;
}

// Whether the game shows its mouse cursor now, for a manifest that hides the marks then.
bool cursorShown()
{
    const std::uintptr_t at = g_cursorAt;
    std::uint8_t byte = 0;
    return g_sources.hideWithCursor && at && g_host->read(at, &byte, 1) && (byte & g_cursorMask);
}

void look(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (g_sources.hideWithCursor)
        findCursor(ue, pawn);
    const unsigned long long started = GetTickCount64();
    const std::vector<Candidate>& candidates = g_candidates; // walked by the page's thread before
    const unsigned long long walkedAt = GetTickCount64();
    takeTitles(pawn);
    const unsigned long long titledAt = GetTickCount64();
    const auto here = pawn ? objects::placeOf(ue, *g_host, pawn) : std::nullopt;
    if (!here)
        return; // the points go stale, and are not drawn
    const bool settled = objects::settled(*g_host, pawn);
    // The game's own list of enemies, asked once per look, only when a line shown needs it.
    std::function<bool(std::uintptr_t)> hostile;
    bool hostileShown = false;
    for (std::size_t l = 0; l < g_lines.size(); ++l)
        hostileShown |= g_lines[l].hostile && g_switches.lineShown(l);
    if (settled && hostileShown && g_sources.hostile)
        hostile = g_sources.hostile(ue, pawn);
    const unsigned long long hostileAt = GetTickCount64();
    askRecipes(ue, pawn, settled);
    const unsigned long long recipesAt = GetTickCount64();
    // The map's marker, at the player's height when the map gives none.
    std::optional<std::array<double, 3>> marker;
    if (settled && g_sources.marker && std::atomic_ref(g_marker).load())
        if ((marker = g_sources.marker(ue, pawn)) && (*marker)[2] == 0)
            (*marker)[2] = (*here)[2];
    const unsigned long long markerAt = GetTickCount64();
    const float range = rangeCm();
    const int minimum = g_switches.minimumValue();
    std::vector<Point> points;
    float nearest = -1, enemy = -1;
    for (const Candidate& candidate : candidates)
        if (auto point = pointOf(ue, candidate, *here, range, minimum, hostile)) {
            if (g_lines[point->line].treasure && (nearest < 0 || point->distance < nearest))
                nearest = point->distance;
            if (g_lines[point->line].hostile && (enemy < 0 || point->distance < enemy))
                enemy = point->distance;
            points.push_back(std::move(*point));
        }
    static std::optional<std::array<double, 3>> lastHere;
    // Not from a look long ago (the overlay switched off meanwhile): what changed then, and the way followed, are not
    // the session's.
    // Its own time, not g_lookedAt: the route's guidance alone (lookForGoal) refreshes that with no points looked at.
    static unsigned long long lookedAt = 0;
    const bool followed = started - lookedAt < kFollowedMs;
    const unsigned long long pointsAt = GetTickCount64();
    const std::vector<std::size_t> done = usedUp(ue, points, followed);
    const double stride = lastHere && followed ? std::hypot((*here)[0] - (*lastHere)[0], (*here)[1] - (*lastHere)[1]) : 0;
    lastHere = here;
    g_nearest = nearest;
    g_enemyNear = enemy;
    const std::size_t found = points.size();
    std::vector<std::array<double, 3>> foes;
    for (const Point& point : points)
        if (g_lines[point.line].hostile)
            foes.push_back({point.x, point.y, point.z});
    worldmap::followFoes(std::move(foes));
    {
        const std::lock_guard lock(g_lock);
        g_shared.points = std::move(points);
        g_shared.markerAt = marker;
        g_shared.here = *here;
        g_shared.done.resize(g_lines.size());
        for (const std::size_t l : done)
            ++g_shared.done[l];
        if (stride < kStrideCm)
            g_shared.walkedCm += stride;
    }
    g_lookedAt = GetTickCount64(); // after the points: a fresh time never shows the last world's
    lookedAt = g_lookedAt;
    if (const unsigned long long took = g_lookedAt - started; took > 50) // the holder's other work waits meanwhile
        g_host->log(g_host, std::format("overlay: a look took {} ms ({} points of {} candidates; walk {}, titles {}, hostile {}, recipes {}, "
                                        "marker {}, points {}, rest {})", took, found, candidates.size(), walkedAt - started,
                                        titledAt - walkedAt, hostileAt - titledAt, recipesAt - hostileAt, markerAt - recipesAt,
                                        pointsAt - markerAt, g_lookedAt - pointsAt).c_str());
}

float numberAt(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& path)
{
    // The last field's kind: an attribute (FGameplayAttributeData: its current value), a float or an int.
    const auto at = objects::fieldAt(ue, *g_host, object, path);
    if (!at)
        return 0;
    float f = 0;
    std::int32_t i = 0;
    if (at->field.type == "StructProperty")
        return readGame(at->address + xm::unreal::kAttributeCurrentValue, &f, 4) ? f : 0;
    if (at->field.type == "FloatProperty")
        return readGame(at->address, &f, 4) ? f : 0;
    if (double d = 0; at->field.type == "DoubleProperty")
        return readGame(at->address, &d, 8) ? static_cast<float>(d) : 0;
    return readGame(at->address, &i, 4) ? static_cast<float>(i) : 0;
}

// A point's item definition, by the line's title path: an object field, or a name the catalog knows as an item's id (a
// pickup naming its table row). 0 if none.
// A loot table's rows by name and its row structure, read once it is there (the holder's thread).
struct LootTable {
    std::uintptr_t table = 0;
    std::int32_t index = 0; // its InternalIndex: the table freed (collected, a level left), its rows are read again
    std::uintptr_t rowStruct = 0;
    std::unordered_map<std::string, std::uintptr_t> rows;
};
std::unordered_map<std::string, LootTable> g_lootTables; // by object path
std::unordered_map<std::string, unsigned long long> g_lootTriedAt; // by object path: its last failed load (GetTickCount64)

const LootTable* lootTableOf(const xm::unreal::Reader& ue, const std::string& path)
{
    constexpr unsigned long long kLoadAgainMs = 5000; // a blocking load each candidate each pass would stall the holder
    if (const auto found = g_lootTables.find(path); found != g_lootTables.end()) {
        if (objects::alive(ue, *g_host, found->second.table, found->second.index))
            return &found->second;
        g_lootTables.erase(found);
    }
    const unsigned long long now = GetTickCount64();
    if (const auto tried = g_lootTriedAt.find(path); tried != g_lootTriedAt.end() && now - tried->second < kLoadAgainMs)
        return nullptr;
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, path, false);
    LootTable read{table, table ? objects::indexOf(*g_host, table) : 0, objects::rowStructOf(ue, *g_host, table), {}};
    if (!table || !read.rowStruct) {
        g_lootTriedAt[path] = now; // not loaded yet: asked again a little later
        return nullptr;
    }
    for (const objects::TableRow& row : objects::tableRows(ue, *g_host, table))
        read.rows.emplace(row.name, row.row);
    return &g_lootTables.emplace(path, std::move(read)).first->second;
}

// The first element of the array (TArray) at `at`; none when unreadable or empty.
std::optional<std::uintptr_t> firstElement(std::uintptr_t at)
{
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    return readGame(at, &data, 8) && readGame(at + 8, &count, 4) && data && count > 0 ? std::optional(data) : std::nullopt;
}

// The last field of `path` from `at` (of `structure`) and where it lies: field by field, into an array's first element
// or a structure's fields at each step before it; none when a step is missing or an array on the way empty.
std::optional<objects::FieldAt> fieldThrough(const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, std::string_view path)
{
    for (std::size_t start = 0; at && structure && start <= path.size();) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const auto field = objects::fieldOf(ue, structure, path.substr(start, end - start));
        if (!field)
            return std::nullopt;
        at += static_cast<std::uintptr_t>(field->offset);
        if (end == path.size())
            return objects::FieldAt{at, *field};
        start = end + 1;
        if (field->type == "ArrayProperty") {
            const auto first = firstElement(at);
            if (!first)
                return std::nullopt;
            at = *first, structure = field->elementStructure;
        } else if (field->type == "StructProperty") {
            structure = field->structure;
        } else {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

// A name (FName's text) at the end of `path` (fieldThrough); "" when none.
std::string nameThrough(const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, std::string_view path)
{
    const auto last = fieldThrough(ue, at, structure, path);
    std::uint32_t name[2] = {};
    return last && last->field.type == "NameProperty" && readGame(last->address, name, 8) && name[0] ? ue.name(name[0], name[1]) : std::string{};
}

// Whether `path` (fieldThrough) ends at an array with elements.
bool filledThrough(const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, std::string_view path)
{
    const auto last = fieldThrough(ue, at, structure, path);
    return last && last->field.type == "ArrayProperty" && firstElement(last->address);
}

// An object's row of its line's loot table (and the table); none when it names none.
std::optional<std::pair<const LootTable*, std::uintptr_t>> lootRowOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto at = objects::fieldAt(ue, *g_host, object, line.lootPath);
    std::uint32_t name[2] = {};
    if (!at || at->field.type != "NameProperty" || !readGame(at->address, name, 8) || !name[0])
        return std::nullopt;
    const LootTable* table = lootTableOf(ue, line.lootTable);
    const auto row = table ? table->rows.find(ue.name(name[0], name[1])) : decltype(table->rows)::const_iterator{};
    if (!table || row == table->rows.end())
        return std::nullopt;
    return std::pair{table, row->second};
}

// Whether what an object holds is money only (its line's lootmoney), when no item names it.
bool lootIsMoney(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto row = line.lootMoneyPath.empty() ? std::nullopt : lootRowOf(ue, object, line);
    return row && filledThrough(ue, row->second, row->first->rowStruct, line.lootMoneyPath);
}

// What an object holds (its line's loot), as an item definition of the catalog: the first lootitem path of its row
// naming one; 0 none.
std::uintptr_t lootDefinitionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto row = lootRowOf(ue, object, line);
    if (!row)
        return 0;
    const auto [table, data] = *row;
    for (const std::string& path : line.lootItems)
        if (const std::string item = nameThrough(ue, data, table->rowStruct, path); !item.empty())
            if (const auto found = g_byTag.find(item); found != g_byTag.end())
                return found->second;
    return 0;
}

std::uintptr_t definitionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto title = line.titlePath.empty() ? std::nullopt : objects::fieldAt(ue, *g_host, object, line.titlePath);
    if (!title)
        return line.lootPath.empty() ? 0 : lootDefinitionOf(ue, object, line);
    if (title->field.type == "NameProperty") {
        std::uint32_t name[2] = {}; // its index, then its number: "Arrow_2" is "Arrow" numbered 3
        if (!readGame(title->address, name, 8) || !name[0]) // None: what it holds names it, if the line says how
            return line.lootPath.empty() ? 0 : lootDefinitionOf(ue, object, line);
        const auto found = g_byTag.find(ue.name(name[0], name[1]));
        return found == g_byTag.end() ? 0 : found->second;
    }
    std::uintptr_t definition = 0;
    return readGame(title->address, &definition, 8) ? definition : 0;
}

// A field a line's path names: from the object, or, starting with '@', from its item definition (its class's defaults,
// as the catalog found them, when the definition is a class: looking for them here would walk the object table). None if
// not there.
std::optional<objects::FieldAt> lineField(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line,
                                          std::string_view path)
{
    if (!path.starts_with('@'))
        return objects::fieldAt(ue, *g_host, object, path);
    const std::uintptr_t definition = definitionOf(ue, object, line);
    const auto known = g_defaults.find(definition);
    // shortcut: the catalog's classes reloaded (its defaults gone) leave '@' paths unread until the catalog is read
    // again (a new character); have the inventory rebuild it if a game reloads item classes during play.
    if (known != g_defaults.end() && !ue.itemOf(known->second))
        return std::nullopt;
    const std::uintptr_t base = !definition ? 0 : known != g_defaults.end() ? known->second : ue.isClass(definition) ? 0 : definition;
    return base ? objects::fieldAt(ue, *g_host, base, path.substr(1)) : std::nullopt;
}

constexpr std::uintptr_t kArrayCountAt = 8; // a TArray: the elements' pointer (8 bytes), then their count (int32)

bool passes(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line, bool states)
{
    for (const xm::ManifestDetect::Condition& condition : line.conditions) {
        if (!states && condition.tag.empty() && condition.name.empty())
            continue; // a state: whether used up, not what it is
        const auto field = lineField(ue, object, line, condition.path);
        const std::uintptr_t at = field ? field->address : 0;
        if (!at)
            return false;
        if (!condition.tag.empty()) {
            if (!objects::namesHold(ue, *g_host, at, condition.tag))
                return false;
        } else if (condition.name.empty() && field->field.type == "ArrayProperty") {
            // An array state tests how many elements it holds: a looted container is empty (its items array at 0).
            std::int32_t count = 0;
            if (!readGame(at + kArrayCountAt, &count, sizeof(count)) || count < condition.min || count > condition.max)
                return false;
        } else if (condition.name.empty()) {
            std::uint8_t state = 0;
            if (!readGame(at, &state, 1) || state < condition.min || state > condition.max)
                return false; // used up, another rarity...
        } else {
            std::uintptr_t named = 0;
            if (!readGame(at, &named, 8) || !named || ue.nameOf(named) != condition.name)
                return false;
        }
    }
    return true;
}

// The camera at this frame: location, then rotation (pitch, yaw, roll), its field of view and aspect ratio; none if
// unreadable.
struct Eye {
    std::array<double, 6> view{};
    float fov = 90, aspect = 16.0f / 9.0f;
};
std::optional<Eye> readEye(const View& camera)
{
    Eye eye;
    const std::size_t size = camera.doubles ? 8 : 4;
    for (std::size_t i = 0; i < 6; ++i) {
        const std::uintptr_t at = camera.pov + static_cast<std::uintptr_t>(i < 3 ? camera.location : camera.rotation) + (i % 3) * size;
        float value = 0;
        if (camera.doubles ? !readGame(at, &eye.view[i], 8) : !readGame(at, &value, 4))
            return std::nullopt;
        if (!camera.doubles)
            eye.view[i] = value;
    }
    if (!readGame(camera.pov + static_cast<std::uintptr_t>(camera.fov), &eye.fov, 4) || eye.fov < 5 || eye.fov > 170)
        return std::nullopt;
    if (camera.aspect >= 0)
        readGame(camera.pov + static_cast<std::uintptr_t>(camera.aspect), &eye.aspect, 4);
    return eye;
}

// A point's color on the screen: the map's marker, theft, a quest item, its rarity, else its line's.
std::uint32_t colorOf(const Point& point)
{
    if (isMapMarker(point))
        return kMarkerColor;
    if (point.stolen)
        return screen::kTheftColor;
    const xm::ManifestDetect& line = g_lines[point.line];
    if (point.rarity >= 0 && point.rarity == line.rarityQuest)
        return kQuestColor;
    if (point.rarity >= 0)
        return kRarityColors[static_cast<std::size_t>(std::clamp(point.rarity - line.rarityLowest, 0, static_cast<int>(kRarityColors.size()) - 1))];
    return screen::lineColor(point.line);
}

// A point as the screen marks it, in metres: its item's title (and price) or its line's label, its colors and marks.
screen::Mark markOf(const Point& point)
{
    const bool isMarker = isMapMarker(point);
    screen::Mark mark;
    mark.x = metres(point.x), mark.y = metres(point.y), mark.z = metres(point.z);
    mark.line = point.line;
    mark.color = colorOf(point);
    mark.icon = isMarker ? std::string("pin") : g_lines[point.line].icon;
    mark.name = !point.title.empty() ? point.title : std::string(xm::tr(g_lines[point.line].label.c_str()));
    mark.value = point.title.empty() ? -1 : point.value; // a price is said with an item's own name
    mark.stolen = point.stolen;
    mark.locked = point.locked;
    mark.missing = point.missing;
    mark.pinned = isMarker;
    mark.bar = point.bar;
    return mark;
}

// The camera as the screen needs it, in metres: its axes from its pitch and yaw, and its focal length in pixels per unit
// of tangent: the horizontal field of view fills the width, unless the vertical one is kept (it then fills the height
// as it would at the camera's own aspect ratio).
screen::Camera cameraOf(const Eye& eye, float width, float height)
{
    const auto& view = eye.view;
    const double pitch = view[3] * kDegrees, yaw = view[4] * kDegrees;
    const double cp = std::cos(pitch), sp = std::sin(pitch), cw = std::cos(yaw), sw = std::sin(yaw);
    const double tanHalf = std::tan(eye.fov * kDegrees / 2.0);
    const bool keepVertical = g_axis == 0 || (g_axis == 2 && width < height);
    const double focal = keepVertical && eye.aspect > 0.1f ? (height / 2.0) / (tanHalf / eye.aspect) : (width / 2.0) / tanHalf;
    return {{metres(view[0]), metres(view[1]), metres(view[2])},
            {cp * cw, cp * sw, sp},
            {-sp * cw, -sp * sw, cp},
            focal,
            true}; // Unreal's axes: y to the right of x
}

// The +map lines' things among the candidates: each one's actor's name, place, title, and whether its line's conditions
// no longer hold (used up). Every one, whatever the range and the switches. The holder's thread.
void passThings(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const unsigned long long started = GetTickCount64();
    takeTitles(pawn);
    std::vector<Thing> found;
    for (const Candidate& candidate : g_candidates) {
        if (!shown(ue, candidate.object, candidate.index))
            continue;
        // Its line: the first +map line it passes; used up, the first whose named and tagged conditions it passes (a
        // hidden cache opened stays one, not a plain chest).
        const auto passing = [&](bool states) {
            return std::ranges::find_if(*candidate.lines, [&](std::size_t l) { return g_lines[l].onMap && passes(ue, candidate.object, g_lines[l], states); });
        };
        auto line = passing(true);
        if (line == candidate.lines->end())
            line = passing(false);
        if (line == candidate.lines->end())
            continue;
        std::uintptr_t actor = candidate.object;
        auto at = objects::placeOf(ue, *g_host, actor);
        if (!at && !(at = objects::placeOf(ue, *g_host, actor = ue.outerOf(candidate.object))))
            continue;
        std::string id = ue.nameOf(actor);
        if (id.empty() || id.starts_with("Default__"))
            continue;
        const std::uintptr_t definition = definitionOf(ue, candidate.object, g_lines[*line]);
        std::string title = definition ? titleOf(definition) : std::string{};
        if (title.empty() && lootIsMoney(ue, candidate.object, g_lines[*line]))
            title = g_lines[*line].lootMoneyName; // translated where it is shown
        found.push_back({std::move(id), *line, *at, std::move(title), !passes(ue, candidate.object, g_lines[*line]), definition});
    }
    if (const unsigned long long took = GetTickCount64() - started; took > 50) // the holder's other work waits meanwhile
        g_host->log(g_host, std::format("map: a pass over the things took {} ms ({} of {} candidates)", took, found.size(), g_candidates.size()).c_str());
    const std::lock_guard lock(g_lock);
    g_things = std::move(found);
    g_thingsAt = GetTickCount64();
    g_thingsWalks = g_walks;
}

// The route's goal reached: the character this near across, and up or down.
constexpr double kReachedMetres = 4, kReachedHeight = 5;

// The route's first stop read again and kept for the drawing; reached by the character (at the last look), taken off.
void followGoal()
{
    auto goal = mappage::goal();
    std::array<double, 3> here{};
    {
        const std::lock_guard lock(g_lock);
        g_shared.goal = goal;
        here = g_shared.here;
    }
    if (goal && !stale() && std::hypot(goal->x - metres(here[0]), goal->y - metres(here[1])) <= kReachedMetres &&
        std::abs(goal->z - metres(here[2])) <= kReachedHeight)
        mappage::reached(*goal);
}

// Without the overlay, only what the route's guidance needs: the camera, where the character is, and the game's cursor
// (the goal hidden over its screens too).
void lookForGoal(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (g_sources.hideWithCursor)
        findCursor(ue, pawn);
    const auto here = pawn ? objects::placeOf(ue, *g_host, pawn) : std::nullopt;
    if (!here)
        return;
    {
        const std::lock_guard lock(g_lock);
        g_shared.points.clear();
        g_shared.markerAt.reset();
        g_shared.here = *here;
    }
    g_lookedAt = GetTickCount64();
}

// Drawn at each frame the menu is closed: the camera read now, the points of the last look (overlay_screen); with
// the overlay off, the route's goal alone.
void draw(PwCanvas* canvas, void*)
{
    if (cursorShown())
        return;
    // The minimap follows the character on its own, and places the last look's enemies (worldmap::followFoes).
    if (g_switches.minimapOn())
        mappage::drawMinimap(canvas, g_switches.minimapZoomScale(), g_switches.sideCornerNow(), {});
    const bool on = g_switches.isOn(), radar = g_switches.radarOn();
    if (stale())
        return;
    Shared shared;
    {
        const std::lock_guard lock(g_lock);
        shared = g_shared;
    }
    auto& [points, camera, here, markerAt, done, walkedCm, goal] = shared;
    if (!on && !radar && !goal)
        return;
    if (!camera.pov) // no camera found yet: nothing drawn, the radar and the summary included
        return;
    const auto eye = readEye(camera);
    if (!eye)
        return;
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    screen::Frame frame;
    frame.camera = cameraOf(*eye, width, height);
    for (std::size_t i = 0; i < 3; ++i)
        frame.centre[i] = metres(here[i]);
    if (markerAt) { // the map's marker, a point of its own
        Point marker{(*markerAt)[0], (*markerAt)[1], (*markerAt)[2] + kLiftCm, g_lines.size(), 0};
        marker.title = xm::tr("Map marker");
        points.push_back(std::move(marker));
    }
    frame.marks.reserve(points.size() + 1);
    for (const Point& point : points)
        frame.marks.push_back(markOf(point));
    if (goal) // a line of its own, past the marker's
        frame.marks.push_back(screen::goalMark(goal->x, goal->y, goal->z, goal->name, goal->count, g_lines.size() + 1));
    for (std::size_t l = 0; l < done.size() && l < g_lines.size(); ++l)
        frame.summary.push_back({g_lines[l].label, done[l], screen::lineColor(l)});
    frame.walkedMetres = metres(walkedCm);
    const float enemy = g_enemyNear.load();
    frame.enemyMetres = enemy < 0 ? -1.0f : static_cast<float>(metres(enemy));
    if (on || radar)
        screen::draw(*g_host, canvas, g_switches, std::move(frame), on); // radar on its own; the markers only when the overlay is on
    else
        screen::drawMarksOnly(*g_host, canvas, frame);
}

// The Overlay page (overlay_screen's rows): one switch per mark line, then the map's marker and the herbalist.
void addPage(const PwHost* host, const std::vector<xm::ManifestDetect>& lines)
{
    screen::Page page;
    for (const xm::ManifestDetect& line : lines)
        page.lines.push_back({line.label, descriptions::of(line.label, "Marked when it is near.")});
    if (g_sources.marker)
        page.extras.push_back({"Map marker", "The marker set on the game's map: its distance, and an arrow toward it when out of view.",
                               &g_marker});
    if (g_sources.missing)
        page.extras.push_back({"Herbalist", "The plants and items your known recipes lack are circled in gold.", &g_herbalist});
    page.threat = std::ranges::any_of(lines, &xm::ManifestDetect::hostile);
    page.minimap = g_sources.minimap && PW_HAS(host, canvasPage); // a world map and a host that draws pages
    screen::addPage(host, g_switches, page);
}

} // namespace

std::vector<Thing> things(unsigned long long& when, unsigned& walks)
{
    const std::lock_guard lock(g_lock);
    when = g_thingsAt;
    walks = g_thingsWalks;
    return g_things;
}

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestDetect>& lines, Sources sources)
{
    if (lines.empty() || !PW_HAS(host, tone))
        return;
    g_host = host;
    g_sources = std::move(sources);
    g_lines = lines;
    addPage(host, lines);
    std::thread([&holder] {
        bool drawing = false;
        for (;; Sleep(1000)) {
            // The overlay only while switched on, or while a route is guided: while one is set, the menu draws at every
            // frame of the game.
            followGoal();
            bool guiding = false;
            {
                const std::lock_guard lock(g_lock);
                guiding = g_shared.goal.has_value();
            }
            const bool marks = g_switches.marksWanted(), wanted = marks || guiding;
            if (wanted != drawing)
                g_host->overlay(wanted ? draw : nullptr, nullptr);
            drawing = wanted;
            const bool mapped = std::ranges::any_of(g_lines, &xm::ManifestDetect::onMap);
            if ((!wanted && !mapped) || g_looking.exchange(true))
                continue; // nothing to look for, or the last look not done yet
            holder.run([marks, wanted, mapped](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                walk(ue, g_candidates);
                if (wanted)
                    findCamera(ue);
                if (marks)
                    look(ue, pawn);
                else if (wanted)
                    lookForGoal(ue, pawn);
                if (mapped && pawn && objects::settled(*g_host, pawn))
                    passThings(ue, pawn);
                g_looking = false;
            });
        }
    }).detach();
    // The sounds: what each needs, read here (a distance from an old look is none).
    alerts::startSounds(host, {[] { return g_switches.detectorOn(); }, [] { return g_switches.threatOn(); },
                               [] { return stale() || g_nearest.load() < 0 ? -1.0f : g_nearest.load() / 100.0f; },
                               [] { return stale() || g_enemyNear.load() < 0 ? -1.0f : g_enemyNear.load() / 100.0f; }});
}

} // namespace overlay
