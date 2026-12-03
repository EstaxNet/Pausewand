// The Overlay page. Once a second, on the holder's thread, the live objects the detect lines name, within range, become
// points (a place, a label, a color, a distance); at each frame the menu is closed, the menu's overlay draws them where
// the player's camera sees them (the camera read at that frame), or as an arrow at the screen's edge. The detector beeps
// faster and higher as the player nears the closest point of a line marked "beep" (the treasures).

#include "overlay.hpp"

#include "descriptions.hpp"
#include "objects.hpp"
#include "overlay_icons.hpp"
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
#include <memory>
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

// The page's switches and choices, written by the menu's thread: the others read them through std::atomic_ref.
bool g_on = false;
bool g_arrows = true;
bool g_sound = false;
int g_range = 1;
int g_minimum = 0;
std::unique_ptr<bool[]> g_shown; // one per line
bool g_marker = true;  // "Map marker"
bool g_radar = false;  // "Radar"
bool g_summary = false; // "Session summary"
bool g_herbalist = false; // "Herbalist"
bool g_threat = false; // "Threat alert"
constexpr std::array<const char*, 4> kRanges{"30 m", "50 m", "80 m", "120 m"};
constexpr std::array<float, 4> kRangeCm{3000, 5000, 8000, 12000};
constexpr std::array<const char*, 6> kMinimums{"Any", "25", "50", "100", "250", "500"};
constexpr std::array<int, 6> kMinimumValues{0, 25, 50, 100, 250, 500};
constexpr std::array<std::uint32_t, 6> kColors{0xFF3FC8FF, 0xFF6BD96B, 0xFFFFB45A, 0xFFE070E0, 0xFF5A8CFF, 0xFFE0E0E0};
// The page's choices as values; the menu may write any index, so it is kept within the lists.
float rangeCm()
{
    return kRangeCm[static_cast<std::size_t>(std::clamp(std::atomic_ref(g_range).load(), 0, static_cast<int>(kRangeCm.size()) - 1))];
}
int minimumValue()
{
    return kMinimumValues[static_cast<std::size_t>(std::clamp(std::atomic_ref(g_minimum).load(), 0, static_cast<int>(kMinimumValues.size()) - 1))];
}
constexpr float kBeepRangeCm = 3000;
constexpr float kThreatCm = 2000;          // an enemy closer sets off the threat alert
constexpr std::uint32_t kThreatColor = 0xFF4040FF;
constexpr double kLiftCm = 50;          // a marker a little above the place (an actor's root is at its feet)
constexpr float kEdgePx = 40;           // nearer the screen's edge than this, a point counts as out of view
constexpr float kArrowInsetPx = 60;     // the arrows' ellipse, inside the screen's edge
constexpr float kShrinkCm = 15000;      // a marker shrinks with distance, down to its smallest at this one
constexpr std::uint32_t kShade = 0x90101010; // under a marker's ring: readable over any ground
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
constexpr std::uint32_t kMissingColor = 0xFF40D0FF; // gold
constexpr double kStrideCm = 2500; // more in a second is a jump of the game's (fast travel, a teleport), not walked
constexpr float kRadarPx = 80;     // the radar's radius, times the menu's scale
constexpr float kLeftPx = 30;      // the radar and the summary, from the screen's left, times the menu's scale
constexpr float kLeftTop = 0.25f;  // the radar's top (or the summary's, without it), a part of the screen's height
constexpr std::uint32_t kMarkerColor = 0xFFFFFFFF;
constexpr std::uint32_t kBarBack = 0xC0101010, kBarFill = 0xFF4040E0;
// The rarities' colors (0xAABBGGRR), from junk to mythic.
constexpr std::uint32_t kQuestColor = 0xFF30E8FF; // yellow: a quest item, whatever its rarity's place
constexpr std::array<std::uint32_t, 7> kRarityColors{0xFF9A9A9A, 0xFFF0F0F0, 0xFF5AD25A, 0xFFFFA04A, 0xFFF060C8, 0xFF30A0FF, 0xFF4040FF};
constexpr std::uint32_t kTheft = 0xFF3030F0;
constexpr float kTitleCm = 1500; // within this, every point shows its title; farther, only the closest of its line

// Whether `object` passes a line's conditions.
bool passes(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line);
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
// The object table is walked a slice per look: the objects of the detect lines' classes found there are the
// candidates each look weighs (a full walk each second would keep the holder's thread, which holds the values, busy).
constexpr std::size_t kSlice = 60000;
// The last look within this, the session follows on: what was used up meanwhile and the way walked count.
constexpr unsigned long long kFollowedMs = 3000;
struct Candidate {
    std::uintptr_t object;
    std::int32_t index; // its InternalIndex: an object freed and another made at its address is not taken for it
    const std::vector<std::size_t>* lines;
};

bool readGame(std::uintptr_t address, void* to, std::size_t size)
{
    return g_host->read(address, to, size);
}

using objects::fieldOf;

// Whether `object` is still the one at `index` in the object table (freed, another may have been made at its address),
// and not destroyed: a destroyed actor stays in the table until the collector runs, marked as garbage (UE5's
// RF_MirroredGarbage, an object flag no earlier engine uses), or unreachable in its table entry (every engine).
// shortcut: UE4's pending kill (bit 29, another meaning from UE 5.4) is not read; there a destroyed actor stays until
// the collector runs.
bool alive(const xm::unreal::Reader& ue, std::uintptr_t object, std::int32_t index)
{
    constexpr std::uint32_t kMirroredGarbage = 0x40000000;
    constexpr std::uint32_t kUnreachable = 1u << 28; // EInternalObjectFlags
    std::uint32_t flags = 0, internal = 0;
    const std::uintptr_t entry = ue.flagsOf(object);
    return objects::indexOf(*g_host, object) == index && ue.object(static_cast<std::size_t>(index)) == object &&
           g_host->read(object + 8, &flags, 4) && !(flags & kMirroredGarbage) &&
           !(entry && g_host->read(entry, &internal, 4) && (internal & kUnreachable));
}

// Whether the points are too old to show (the last world's, or the holder's thread stuck).
bool stale()
{
    const unsigned long long lookedAt = g_lookedAt; // before the clock: one stored in between would wrap
    return GetTickCount64() - lookedAt > kStaleMs;
}

// The map's marker is the point past the last detect line.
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

// Whether `object` is of one of the classes a detect line names, separated by '|' (the kinds of merchants).
bool isAny(const xm::unreal::Reader& ue, std::uintptr_t object, std::string_view classes)
{
    for (const auto part : std::views::split(classes, '|'))
        if (ue.isA(object, std::string(std::string_view(part))))
            return true;
    return false;
}

// The next slice of the object table: its objects of the detect lines' classes join the candidates, those of the
// slice that were and no longer are (freed, replaced) leave.
void walk(const xm::unreal::Reader& ue, std::vector<Candidate>& candidates)
{
    // Per class: its InternalIndex (a class unloaded and another made at its address is weighed again) and the lines it
    // may answer.
    static std::unordered_map<std::uintptr_t, std::pair<std::int32_t, std::vector<std::size_t>>> ofLines;
    static std::size_t cursor = 0;
    const std::size_t count = ue.objectCount();
    if (cursor >= count)
        cursor = 0;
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
    if (!alive(ue, object, candidate.index))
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
    if (index == g_lines.size() || !std::atomic_ref(g_shown[index]).load())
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
        if (std::ranges::contains(now, Seen{object, objectIndex, l}) || !std::atomic_ref(g_shown[l]).load() || !alive(ue, object, objectIndex))
            continue; // still there, switched off, or freed (another object may be at its address)
        const xm::ManifestDetect& line = g_lines[l];
        if (!passes(ue, object, line) || (!line.barPath.empty() && numberAt(ue, object, line.barPath) <= 0))
            done.push_back(l);
    }
    before = std::move(now);
    return done;
}

// What the detect lines name around the player, now.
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
    static std::vector<Candidate> candidates;
    walk(ue, candidates);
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
        hostileShown |= g_lines[l].hostile && std::atomic_ref(g_shown[l]).load();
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
    const int minimum = minimumValue();
    std::vector<Point> points;
    float nearest = -1, enemy = -1;
    for (const Candidate& candidate : candidates)
        if (auto point = pointOf(ue, candidate, *here, range, minimum, hostile)) {
            if (g_lines[point->line].beep && (nearest < 0 || point->distance < nearest))
                nearest = point->distance;
            if (g_lines[point->line].hostile && (enemy < 0 || point->distance < enemy))
                enemy = point->distance;
            points.push_back(std::move(*point));
        }
    static std::optional<std::array<double, 3>> lastHere;
    // Not from a look long ago (the overlay switched off meanwhile): what changed then, and the way followed, are not
    // the session's.
    const bool followed = started - g_lookedAt < kFollowedMs;
    const unsigned long long pointsAt = GetTickCount64();
    const std::vector<std::size_t> done = usedUp(ue, points, followed);
    const double stride = lastHere && followed ? std::hypot((*here)[0] - (*lastHere)[0], (*here)[1] - (*lastHere)[1]) : 0;
    lastHere = here;
    g_nearest = nearest;
    g_enemyNear = enemy;
    const std::size_t found = points.size();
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
std::uintptr_t definitionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto title = line.titlePath.empty() ? std::nullopt : objects::fieldAt(ue, *g_host, object, line.titlePath);
    if (!title)
        return 0;
    if (title->field.type == "NameProperty") {
        std::uint32_t name[2] = {}; // its index, then its number: "Arrow_2" is "Arrow" numbered 3
        if (!readGame(title->address, name, 8) || !name[0])
            return 0;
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

bool passes(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    for (const xm::ManifestDetect::Condition& condition : line.conditions) {
        const auto field = lineField(ue, object, line, condition.path);
        const std::uintptr_t at = field ? field->address : 0;
        if (!at)
            return false;
        if (!condition.tag.empty()) {
            if (!objects::namesHold(ue, *g_host, at, condition.tag))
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

// The radar, at the screen's left: the points around the player seen from above, the view's direction up, the page's
// range at its edge; the map's marker white. Then, under it, the session's summary when switched on.
void drawRadar(PwCanvas* canvas, const std::vector<Point>& points, const std::array<double, 3>& here, double yaw, float range,
               float height, float scale)
{
    const float radius = kRadarPx * scale, cx = kLeftPx * scale + radius, cy = height * kLeftTop + radius;
    g_host->drawCircle(canvas, cx, cy, radius, kShade, 0.0f);
    g_host->drawCircle(canvas, cx, cy, radius, 0x80FFFFFF, 1.5f * scale);
    g_host->drawCircle(canvas, cx, cy, radius * 0.5f, 0x40FFFFFF, 1.0f * scale);
    const double cw = std::cos(yaw), sw = std::sin(yaw);
    for (const Point& point : points) {
        const double dx = point.x - here[0], dy = point.y - here[1];
        const double ahead = dx * cw + dy * sw, aside = -dx * sw + dy * cw; // forward and right of the view
        float px = cx + static_cast<float>(aside / range) * radius, py = cy - static_cast<float>(ahead / range) * radius;
        const bool isMarker = isMapMarker(point);
        if (const float d = std::hypot(px - cx, py - cy), rim = radius - 3.0f * scale; d > rim) {
            if (!isMarker)
                continue;
            px = cx + (px - cx) * rim / d; // the marker farther than the range: at the edge, toward it
            py = cy + (py - cy) * rim / d;
        }
        const std::uint32_t color = isMarker ? kMarkerColor : point.stolen ? kTheft : kColors[point.line % kColors.size()];
        g_host->drawCircle(canvas, px, py, (isMarker ? 4.5f : 3.5f) * scale, color, 0.0f);
    }
    // The player: an arrow at the middle, pointing up.
    const float s = 7.0f * scale;
    g_host->drawLine(canvas, cx, cy - s, cx - s * 0.7f, cy + s * 0.7f, 0xFFFFFFFF, 2.0f * scale);
    g_host->drawLine(canvas, cx, cy - s, cx + s * 0.7f, cy + s * 0.7f, 0xFFFFFFFF, 2.0f * scale);
}

void drawSummary(PwCanvas* canvas, const std::vector<int>& done, double walkedCm, float top, float scale)
{
    float y = top;
    const float x = kLeftPx * scale;
    g_host->drawText(canvas, x, y, xm::tr("Session"), 0xFFFFFFFF, 17.0f * scale, 0);
    y += 24.0f * scale;
    for (std::size_t l = 0; l < done.size() && l < g_lines.size(); ++l)
        if (done[l] > 0) {
            const std::string text = std::format("{}: {}", xm::tr(g_lines[l].label.c_str()), done[l]);
            g_host->drawText(canvas, x, y, text.c_str(), kColors[l % kColors.size()], 15.0f * scale, 0);
            y += 20.0f * scale;
        }
    const std::string walked = walkedCm >= 100000 ? std::format("{}: {:.1f} km", xm::tr("Walked"), walkedCm / 100000.0)
                                                  : std::format("{}: {:.0f} m", xm::tr("Walked"), walkedCm / 100.0);
    g_host->drawText(canvas, x, y, walked.c_str(), 0xFFE0E0E0, 15.0f * scale, 0);
}

// A point's color on the screen: the map's marker, theft, a quest item, its rarity, else its line's.
std::uint32_t colorOf(const Point& point)
{
    if (isMapMarker(point))
        return kMarkerColor;
    if (point.stolen)
        return kTheft;
    const xm::ManifestDetect& line = g_lines[point.line];
    if (point.rarity >= 0 && point.rarity == line.rarityQuest)
        return kQuestColor;
    if (point.rarity >= 0)
        return kRarityColors[static_cast<std::size_t>(std::clamp(point.rarity - line.rarityLowest, 0, static_cast<int>(kRarityColors.size()) - 1))];
    return kColors[point.line % kColors.size()];
}

// The text under a point: near ones and the closest of each line (`closest`) say what they are, the others their
// distance only; then its marks.
std::string labelOf(const Point& point, bool closest)
{
    std::string text = std::format("{:.0f} m", point.distance / 100.0f);
    if (closest || point.distance < kTitleCm) {
        const std::string name = !point.title.empty() ? point.title : std::string(xm::tr(g_lines[point.line].label.c_str()));
        text = point.value > 0 && !point.title.empty() ? std::format("{} · {}  {}", name, point.value, text) : std::format("{}  {}", name, text);
    }
    if (point.missing)
        text += std::string("  ") + xm::tr("Missing");
    if (point.stolen)
        text += std::string("  ") + xm::tr("Theft");
    if (point.locked)
        text += std::string("  ") + xm::tr("Locked");
    return text;
}

// A point out of view, at (x right, y up, z ahead) in the camera's frame: an arrow on an ellipse inside the screen,
// pointing where to turn. Behind the camera, it points down (turn around) and keeps its side.
void drawArrow(PwCanvas* canvas, double x, double y, double z, std::uint32_t color, float width, float height, float scale)
{
    const double ax = z > 1.0 ? x : (x == 0 ? 1.0 : x), ay = z > 1.0 ? y : -std::abs(y) - 1.0;
    const double angle = std::atan2(-ay, ax);
    const float rx = width / 2.0f - kArrowInsetPx * scale, ry = height / 2.0f - kArrowInsetPx * scale;
    const float px = width / 2.0f + static_cast<float>(std::cos(angle)) * rx, py = height / 2.0f + static_cast<float>(std::sin(angle)) * ry;
    const float s = 11.0f * scale, ca = static_cast<float>(std::cos(angle)), sa = static_cast<float>(std::sin(angle));
    g_host->drawLine(canvas, px + ca * s, py + sa * s, px - ca * s - sa * s, py - sa * s + ca * s, color, 3.0f * scale);
    g_host->drawLine(canvas, px + ca * s, py + sa * s, px - ca * s + sa * s, py - sa * s - ca * s, color, 3.0f * scale);
}

// A point in view, at (sx, sy) on the screen: its icon (smaller far away), with its ring, health bar and padlock when it
// has them, and its label under it (`closest`: the closest of its line).
void drawMarker(PwCanvas* canvas, const Point& point, float sx, float sy, std::uint32_t color, bool closest, float scale)
{
    const bool isMarker = isMapMarker(point);
    const std::string text = labelOf(point, closest);
    const float r = std::clamp(14.0f * scale * (1.0f - point.distance / kShrinkCm), 8.0f * scale, 14.0f * scale);
    icons::draw(*g_host, canvas, isMarker ? std::string("pin") : g_lines[point.line].icon, sx, sy, r, color, kShade, scale);
    if (point.missing) // the herbalist's: a gold ring around it
        g_host->drawCircle(canvas, sx, sy, r * 1.45f, kMissingColor, 2.0f * scale);
    if (point.bar >= 0) { // a health bar over the marker
        const float w = 40.0f * scale, h = 5.0f * scale, top = sy - r - 9.0f * scale;
        g_host->drawRect(canvas, sx - w / 2, top, sx + w / 2, top + h, kBarBack, 2.0f * scale, 0.0f);
        g_host->drawRect(canvas, sx - w / 2, top, sx - w / 2 + w * point.bar, top + h, kBarFill, 2.0f * scale, 0.0f);
    }
    if (point.locked) { // a small padlock at the icon's lower right
        const float px = sx + r * 0.95f, py = sy + r * 0.75f, k = r * 0.45f;
        g_host->drawRect(canvas, px - k, py - k * 0.2f, px + k, py + k, color, 1.0f * scale, 0.0f);
        g_host->drawCircle(canvas, px, py - k * 0.35f, k * 0.6f, color, 1.5f * scale);
    }
    g_host->drawText(canvas, sx, sy + r * 1.15f + 4.0f * scale, text.c_str(), color, 15.0f * scale, 1);
}

// Drawn at each frame the menu is closed: each point where the camera sees it, or an arrow at the edge.
void draw(PwCanvas* canvas, void*)
{
    if (!std::atomic_ref(g_on).load(std::memory_order_relaxed) || stale() || cursorShown())
        return;
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    Shared shared;
    {
        const std::lock_guard lock(g_lock);
        shared = g_shared;
    }
    auto& [points, camera, here, markerAt, done, walkedCm] = shared;
    if (markerAt) { // the map's marker, a point of its own
        Point marker{(*markerAt)[0], (*markerAt)[1], (*markerAt)[2] + kLiftCm, g_lines.size(), 0};
        marker.title = xm::tr("Map marker");
        points.push_back(std::move(marker));
    }
    if (!camera.pov) // no camera found yet: nothing drawn, the radar and the summary included
        return;
    const auto eye = readEye(camera);
    if (!eye)
        return;
    const auto& view = eye->view;
    const float fov = eye->fov, aspect = eye->aspect;
    // The radar and the summary, at the left.
    const bool radar = std::atomic_ref(g_radar).load(std::memory_order_relaxed);
    if (radar)
        drawRadar(canvas, points, here, view[4] * kDegrees, rangeCm(), height, scale);
    if (std::atomic_ref(g_summary).load(std::memory_order_relaxed))
        drawSummary(canvas, done, walkedCm, radar ? height * kLeftTop + 2.0f * kRadarPx * scale + 16.0f * scale : height * kLeftTop, scale);
    // The threat alert, at the top middle: the closest enemy within 20 m.
    if (const float enemy = g_enemyNear.load(); std::atomic_ref(g_threat).load(std::memory_order_relaxed) && enemy >= 0 && enemy <= kThreatCm) {
        const std::string text = std::format("{}  {:.0f} m", xm::tr("Enemy near"), enemy / 100.0f);
        g_host->drawText(canvas, width / 2.0f, height * 0.12f, text.c_str(), kThreatColor, 24.0f * scale, 1);
    }
    const double pitch = view[3] * kDegrees, yaw = view[4] * kDegrees;
    const double cp = std::cos(pitch), sp = std::sin(pitch), cw = std::cos(yaw), sw = std::sin(yaw);
    const double forward[3] = {cp * cw, cp * sw, sp}, right[3] = {-sw, cw, 0}, up[3] = {-sp * cw, -sp * sw, cp};
    // Pixels per unit of tangent: the horizontal field of view fills the width, unless the vertical one is kept (it
    // then fills the height as it would at the camera's own aspect ratio).
    const double tanHalf = std::tan(fov * kDegrees / 2.0);
    const bool keepVertical = g_axis == 0 || (g_axis == 2 && width < height);
    const double focal = keepVertical && aspect > 0.1f ? (height / 2.0) / (tanHalf / aspect) : (width / 2.0) / tanHalf;
    // The marker's distance, from the camera (the player's place is not read here).
    for (Point& point : points)
        if (isMapMarker(point))
            point.distance = static_cast<float>(std::hypot(point.x - view[0], point.y - view[1], point.z - view[2]));
    std::sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.distance > b.distance; }); // near on top
    // Each point in the camera's frame (x right, y up, z ahead) and on the screen; seen if ahead and inside the edge.
    struct Seen {
        double x, y, z;
        float sx, sy;
        bool inView;
    };
    std::vector<Seen> seen;
    seen.reserve(points.size());
    for (const Point& point : points) {
        const double d[3] = {point.x - view[0], point.y - view[1], point.z - view[2]};
        const double x = d[0] * right[0] + d[1] * right[1] + d[2] * right[2];
        const double y = d[0] * up[0] + d[1] * up[1] + d[2] * up[2];
        const double z = d[0] * forward[0] + d[1] * forward[1] + d[2] * forward[2];
        const float sx = static_cast<float>(width / 2.0 + x / std::max(z, 1.0) * focal);
        const float sy = static_cast<float>(height / 2.0 - y / std::max(z, 1.0) * focal);
        const float edge = kEdgePx * scale;
        seen.push_back({x, y, z, sx, sy, z > 1.0 && sx > edge && sx < width - edge && sy > edge && sy < height - edge});
    }
    // Per line: its closest point gets the label, its closest out of view the one arrow (more would hide the edge).
    std::vector<const Point*> closest(g_lines.size() + 1, nullptr), closestHidden(g_lines.size() + 1, nullptr); // + the marker
    for (std::size_t i = 0; i < points.size(); ++i) {
        auto& best = seen[i].inView ? closest[points[i].line] : closestHidden[points[i].line];
        if (!best || points[i].distance < best->distance)
            best = &points[i];
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Point& point = points[i];
        const auto [x, y, z, sx, sy, inView] = seen[i];
        if (!inView && closestHidden[point.line] != &point)
            continue;
        const bool isMarker = isMapMarker(point);
        const std::uint32_t color = colorOf(point);
        if (!inView && !isMarker && !std::atomic_ref(g_arrows).load(std::memory_order_relaxed))
            continue; // the marker's arrow shows whatever the arrows switch says: where to go
        if (inView)
            drawMarker(canvas, point, sx, sy, color, closest[point.line] == &point, scale);
        else
            drawArrow(canvas, x, y, z, color, width, height, scale);
    }
}

// The detector: faster and higher as the closest treasure nears, within 30 m; quiet with the menu open.
void beepLoop()
{
    for (;;) {
        const float nearest = stale() ? -1.0f : g_nearest.load();
        const bool on = std::atomic_ref(g_on).load() && std::atomic_ref(g_sound).load() && !g_host->menuOpen();
        if (!on || nearest < 0 || nearest > kBeepRangeCm) {
            Sleep(300);
            continue;
        }
        const float closeness = 1.0f - nearest / kBeepRangeCm; // 0 far, 1 there
        g_host->tone(600.0f + 900.0f * closeness, 70, 0.35f);
        Sleep(static_cast<DWORD>(1400.0f - 1250.0f * closeness));
    }
}

// The threat alert's sound: two low beeps when an enemy comes within 20 m, again only after none was that near for 5 s
// (a fight does not keep beeping); quiet with the menu open.
void threatLoop()
{
    unsigned long long clearSince = 0; // when no enemy was near any more; 0 while one is
    bool armed = true;
    for (;; Sleep(250)) {
        const float enemy = stale() ? -1.0f : g_enemyNear.load();
        const bool enemyNear = enemy >= 0 && enemy <= kThreatCm;
        const bool on = std::atomic_ref(g_on).load() && std::atomic_ref(g_threat).load() && !g_host->menuOpen();
        if (!enemyNear) {
            if (!clearSince)
                clearSince = GetTickCount64();
            if (GetTickCount64() - clearSince > 5000)
                armed = true;
            continue;
        }
        clearSince = 0;
        if (!on || !armed)
            continue;
        armed = false;
        g_host->tone(260.0f, 120, 0.5f);
        Sleep(180);
        g_host->tone(220.0f, 160, 0.5f);
    }
}

// The Overlay page: its switches and choices, each described, and one switch per detect line.
void addPage(const PwHost* host, const std::vector<xm::ManifestDetect>& lines)
{
    PwPage* page = host->page(host->root, "Overlay");
    host->decorate(page, "radar", xm::tr("Marks around you, menu closed"));
    host->toggle(page, "Show the overlay", &g_on);
    host->describe(page, "Markers over what is switched on below, while the menu is closed.");
    host->choice(page, "Range", &g_range, kRanges.data(), static_cast<int>(kRanges.size()));
    host->describe(page, "How far around you things are marked.");
    host->choice(page, "Minimum value", &g_minimum, kMinimums.data(), static_cast<int>(kMinimums.size()));
    host->describe(page, "Items worth less are not marked.");
    for (std::size_t i = 0; i < lines.size(); ++i) {
        g_shown[i] = true;
        host->toggle(page, lines[i].label.c_str(), &g_shown[i]);
        host->describe(page, descriptions::of(lines[i].label, "Marked when it is near."));
    }
    if (g_sources.marker) {
        host->toggle(page, "Map marker", &g_marker);
        host->describe(page, "The marker set on the game's map: its distance, and an arrow toward it when out of view.");
    }
    if (g_sources.missing) {
        host->toggle(page, "Herbalist", &g_herbalist);
        host->describe(page, "The plants and items your known recipes lack are circled in gold.");
    }
    if (std::ranges::any_of(lines, &xm::ManifestDetect::hostile)) {
        host->toggle(page, "Threat alert", &g_threat);
        host->describe(page, "An enemy within 20 m: two low beeps and a red warning at the top of the screen.");
    }
    host->toggle(page, "Radar", &g_radar);
    host->describe(page, "A small map at the screen's left: what is around you, the view's direction up.");
    host->toggle(page, "Session summary", &g_summary);
    host->describe(page, "What you emptied, gathered and defeated while the overlay was on, and how far you walked.");
    host->toggle(page, "Arrows at the screen's edge", &g_arrows);
    host->describe(page, "What is out of view shows as an arrow, where to turn.");
    host->toggle(page, "Treasure detector", &g_sound);
    host->describe(page, "Beeps faster and higher as you near the closest treasure, within 30 m.");
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestDetect>& lines, Sources sources)
{
    if (lines.empty() || !PW_HAS(host, tone))
        return;
    g_host = host;
    g_sources = std::move(sources);
    g_lines = lines;
    g_shown = std::make_unique<bool[]>(lines.size());
    addPage(host, lines);
    std::thread([&holder] {
        bool drawing = false;
        for (;; Sleep(1000)) {
            // The overlay only while switched on: while one is set, the menu draws at every frame of the game.
            const bool on = std::atomic_ref(g_on).load();
            if (on != drawing)
                g_host->overlay(on ? draw : nullptr, nullptr);
            drawing = on;
            if (!on || g_looking.exchange(true))
                continue; // off, or the last look not done yet
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                findCamera(ue);
                look(ue, pawn);
                g_looking = false;
            });
        }
    }).detach();
    std::thread(beepLoop).detach();
    std::thread(threatLoop).detach();
}

} // namespace overlay
