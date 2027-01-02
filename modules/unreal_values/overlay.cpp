// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// What the common Overlay page shows in an Unreal game: once a second, on the holder's thread, the live objects the mark
// lines name, within range, become points (a place, a title, a color, a bar); the camera is read at each frame.

#include "overlay.hpp"

#include "first_person.hpp"
#include "library.hpp"
#include "objects.hpp"
#include "../common/module.hpp"
#include "../common/overlay.hpp"
#include "core/i18n.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <ranges>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace unrealoverlay {
namespace {

using overlay::Point;

using xm::modules::g_host;
using xm::modules::say;
std::vector<xm::ManifestDetect> g_lines;

// This module's own switches: written by the menu's thread, read through std::atomic_ref.
bool g_marker = true;  // "Map marker"
bool g_herbalist = false; // "Herbalist"
using objects::metres;
constexpr double kLiftCm = 50;          // a marker a little above the place (an actor's root is at its feet)
using xm::unreal::kRadiansPerDegree;

// A point a line found, as the page takes it (metres), and the object that made it.
struct Found {
    Point point;
    std::uintptr_t object = 0;
    std::int32_t index = -1; // its index in the object table: another object made at its address is not it
    std::uintptr_t actor = 0; // the object, or the actor it is a part of
};

Sources g_sources;
// Where the game's "show the mouse cursor" bit is (its player controller's bShowMouseCursor) and its mask, found by
// each look; 0 while unknown. Read at each frame to hide the marks over the game's map and menus.
constexpr unsigned long long kSlowMs = 50; // a look or a pass longer than this is logged: the holder's other work waits meanwhile
constexpr unsigned long long kSlowSaidMs = 60000; // a slow look said once in this long: in a game of many objects, each of them is
std::atomic<std::uintptr_t> g_cursorAt = 0;
std::atomic<std::uint8_t> g_cursorMask = 0;
std::unordered_set<std::uintptr_t> g_missing; // the holder's thread only
std::atomic<bool> g_placeDoubles = true;      // how the engine keeps a place (Point::placeAt): the same for every actor
constexpr unsigned long long kRecipesMs = 30000; // the recipes asked again after this
constexpr unsigned long long kRecipesRetryMs = 5000; // or after this when they could not be asked yet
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
std::optional<float> numberAt(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& path);

// Where the camera's view is (PlayerCameraManager's CameraCachePrivate.POV), and the places in it, as reflection gives
// them: a location and a rotation of doubles (UE5) or floats (UE4), the field of view, the aspect ratio (-1 if none).
struct View {
    std::uintptr_t pov = 0;
    std::int32_t location = 0, rotation = 0, fov = -1, aspect = -1;
    bool doubles = true;
};

std::mutex g_lock;
View g_camera; // under g_lock: as the last look found it
std::atomic<int> g_axis = 1; // the local player's AspectRatioAxisConstraint: 0 vertical field kept, 1 horizontal, 2 major axis
// The object table is walked a slice per look: the objects of the mark lines' classes found there are the
// candidates each look weighs (a full walk each second would keep the holder's thread, which holds the values, busy).
constexpr std::size_t kSlice = 60000;
// The last look within this, what was used up meanwhile is told.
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

// What the player looks through: where the camera manager keeps it (ViewTarget.Target), and the last one seen that was no
// film camera. A cutscene (a level sequence) shows its own CineCameraActor; play, the character or a camera of the game's.
std::atomic<std::uintptr_t> g_targetAt = 0, g_playedThrough = 0;

void findViewTarget(const xm::unreal::Reader& ue, std::uintptr_t manager)
{
    const auto view = fieldOf(ue, ue.classOf(manager), "ViewTarget");
    const auto target = view && view->structure ? fieldOf(ue, view->structure, "Target") : std::nullopt;
    const std::uintptr_t at = target ? manager + static_cast<std::uintptr_t>(view->offset + target->offset) : 0;
    std::uintptr_t through = 0;
    if (at && readGame(at, &through, sizeof(through)))
        g_playedThrough = through && !ue.isA(through, "CineCameraActor") ? through : 0;
    g_targetAt = at;
}

// Whether a cutscene shows, asked at each frame. A view through something the last look has not seen yet counts as one:
// nothing of the overlay flashes over a cutscene's start, and a view new in play waits for the next look.
bool filmed()
{
    const std::uintptr_t at = g_targetAt;
    std::uintptr_t through = 0;
    return at && readGame(at, &through, sizeof(through)) && through && through != g_playedThrough;
}

// The camera's view: PlayerCameraManager.CameraCachePrivate.POV, looked for at each look (a level loaded makes another
// camera manager), and how its field of view is kept (the local player's setting).
void findCamera(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const std::uintptr_t controller = objects::controllerOf(ue, *g_host, pawn);
    const std::uintptr_t managerAt = controller ? objects::fieldAddress(ue, *g_host, controller, "PlayerCameraManager") : 0;
    std::uintptr_t manager = 0;
    if (!managerAt || !readGame(managerAt, &manager, 8) || !manager)
        return;
    findViewTarget(ue, manager);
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
    if (const std::uintptr_t player = objects::engineObject(ue, *g_host, controller, "Player"))
        if (const auto axis = fieldOf(ue, ue.classOf(player), "AspectRatioAxisConstraint")) {
            std::uint8_t value = 1;
            if (readGame(player + static_cast<std::uintptr_t>(axis->offset), &value, 1))
                g_axis = value;
        }
    const std::lock_guard lock(g_lock);
    g_camera = {manager + static_cast<std::uintptr_t>(cache->offset + pov->offset), location->offset, rotation->offset, fov->offset,
              aspect ? aspect->offset : -1, location->size == 24};
}

// The item definitions' titles, from the inventory's catalog: taken once it is read (it fills once a game is loaded),
// asked again at each look until then. The holder's thread only.
std::unordered_map<std::uintptr_t, std::string> g_titles;
std::unordered_map<std::string, std::uintptr_t> g_byTag; // the catalog's ids: an item named by its table row
std::unordered_map<std::uintptr_t, std::uintptr_t> g_defaults; // an item class's default object, as the catalog found it
std::unordered_map<std::int32_t, std::uintptr_t> g_byNumber; // the numbers of the game's table of texts met: their item, 0 none

void takeTitles(std::uintptr_t pawn)
{
    static std::uintptr_t takenFor = 0; // another character: the catalog's items taken again
    if (std::exchange(takenFor, pawn) != pawn)
        g_titles.clear();
    if (!g_titles.empty() || !g_sources.catalog)
        return;
    g_byTag.clear();
    g_defaults.clear();
    g_byNumber.clear();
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

// What names an object: the text of its line's key (a place's id in it), each asked of the engine once; else its item's title.
std::string pointTitle(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line, std::uintptr_t definition)
{
    static std::unordered_map<std::string, std::string> texts; // by key; the holder's thread only
    const auto keyed = xm::keyedTitle(line.titlePath);
    if (!keyed)
        return definition ? titleOf(definition) : std::string{};
    const auto field = objects::fieldAt(ue, *g_host, object, keyed->path);
    std::int32_t id = 0;
    if (!field || field->field.type != "IntProperty" || !readGame(field->address, &id, 4) || !id)
        return {};
    const std::string key = keyed->text.keyOf(std::to_string(id));
    if (const auto known = texts.find(key); known != texts.end())
        return known->second;
    if (!calls::worldSettled(ue))
        return {};
    const auto text = objects::keyedText(ue, *g_host, keyed->text.space, key);
    return text ? texts[key] = *text : std::string{}; // not asked: again at the next look
}

// Whether `object` is of one of the classes a mark line names, separated by '|' (the kinds of merchants).
bool isAny(const xm::unreal::Reader& ue, std::uintptr_t object, std::string_view classes)
{
    for (const auto part : std::views::split(classes, '|'))
        if (ue.isA(object, std::string(std::string_view(part))))
            return true;
    return false;
}

// The next slice of the object table: its objects of the mark lines' classes join the candidates, those of the slice that
// were and no longer are (freed, replaced) leave. Asked by the overlay's look and by the map's pass: once a second
// whoever asks.
void walk(const xm::unreal::Reader& ue)
{
    constexpr unsigned long long kWalkEveryMs = 900;
    static unsigned long long walkedAt = 0;
    const unsigned long long now = GetTickCount64();
    if (now - walkedAt < kWalkEveryMs)
        return;
    walkedAt = now;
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
    std::erase_if(g_candidates, [&](const Candidate& c) {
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
            g_candidates.push_back({object, static_cast<std::int32_t>(i), &lines});
    }
    cursor = end;
}

// A rarity's color, as its line's manifest places it.
std::uint32_t rarityColor(const xm::ManifestDetect& line, int rarity)
{
    if (rarity == line.rarityQuest)
        return kQuestColor;
    return kRarityColors[static_cast<std::size_t>(std::clamp(rarity - line.rarityLowest, 0, static_cast<int>(kRarityColors.size()) - 1))];
}

// How the characters around stand with the player, by the game's own number (Sources::attitude).
using Side = xm::ManifestAttitude::Side;
using Attitudes = std::unordered_map<std::uintptr_t, Side>;

// A call of the attitude line's function for each of these characters, made on the game thread by askAttitudes.
struct AttitudeCall {
    const xm::ManifestAttitude& line;
    const xm::unreal::Reader& ue; // the holder's: its thread waits for the call
    std::uintptr_t pawn;
    std::vector<std::pair<std::uintptr_t, std::int32_t>> characters; // each with its index, to know it freed
    Attitudes answers;
};

// On the game thread, everything it takes read there: a character may leave between two of its ticks, and one freed since
// it was listed is not asked.
void askAttitudes(void* context)
{
    auto& call = *static_cast<AttitudeCall*>(context);
    using Function = std::int32_t (*)(std::uintptr_t player, std::uintptr_t other);
    const auto function = reinterpret_cast<Function>(objects::loadedAt(call.line.function));
    // What the line's path leads to: the 8 bytes its function takes; 0 when unreadable.
    const auto standing = [&](std::uintptr_t character) {
        return objects::numberThrough<std::uintptr_t>(*g_host, character, call.line.path).value_or(0);
    };
    const std::uintptr_t player = standing(call.pawn);
    for (const auto& [character, index] : call.characters)
        if (const std::uintptr_t other = player && shown(call.ue, character, index) ? standing(character) : 0)
            call.answers[character] = call.line.sideOf(function(player, other));
}

// A candidate still there and within `range` metres of `here`: its actor and its place.
std::optional<objects::Placed> nearby(const xm::unreal::Reader& ue, const Candidate& candidate, const std::array<double, 3>& here, double range)
{
    if (!shown(ue, candidate.object, candidate.index))
        return std::nullopt; // freed since its slice was walked
    const auto there = objects::placed(ue, *g_host, candidate.object);
    return there && objects::within(here, there->at, range * objects::kCmPerMetre) ? there : std::nullopt;
}

// Those of the characters the +hostile lines may name, all asked at once. The game busy (paused, loading): as they were.
const Attitudes& attitudesNow(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& here, double range)
{
    static Attitudes known; // the holder's thread only
    AttitudeCall call{*g_sources.attitude, ue, pawn, {}, {}};
    for (const Candidate& candidate : g_candidates)
        if (std::ranges::any_of(*candidate.lines, [](std::size_t l) { return g_lines[l].hostile; }))
            if (const auto there = nearby(ue, candidate, here, range); there && there->actor != pawn)
                call.characters.emplace_back(there->actor, objects::indexOf(*g_host, there->actor));
    if (call.characters.empty())
        return known;
    const std::string failed = calls::callNative(pawn, askAttitudes, &call);
    if (failed.empty())
        known = std::move(call.answers);
    static std::string told;
    if (!calls::notTaken(failed) && std::exchange(told, failed) != failed && !failed.empty())
        say("hostiles: not asked: " + failed);
    return known;
}

// Where an actor's place is kept (Point::placeAt); 0 when it is attached to something.
std::uintptr_t placeKept(const xm::unreal::Reader& ue, std::uintptr_t actor)
{
    const auto kept = objects::placeKept(ue, *g_host, actor);
    if (!kept)
        return 0;
    g_placeDoubles = kept->doubles;
    return kept->address;
}

// Where the marker of something at `at` stands, in metres: a little above it.
overlay::Place markedAt(const std::array<double, 3>& at)
{
    return metres({at[0], at[1], at[2] + kLiftCm});
}

// The bars' paths that are a library's function (a game that keeps no health in reflection), and what each answered about
// the characters near at the last look. The holder's thread only.
std::map<std::string, xm::ManifestCall, std::less<>> g_answered;
std::map<std::pair<std::uintptr_t, std::string>, float> g_answers;

// The paths a line's bars are read at, "" for one it has not got.
std::array<std::string_view, 4> barPaths(const xm::ManifestDetect& line)
{
    return {line.barPath, line.barMaxPath, line.posturePath, line.postureMaxPath};
}

// Asks them about the characters around, all at once. The game busy (paused, loading): as they were.
void askNumbers(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& here, const overlay::Asked& asked)
{
    std::vector<library::Question> questions;
    std::vector<std::pair<std::uintptr_t, std::string>> about;
    for (const Candidate& candidate : g_candidates) {
        std::set<std::string_view> paths; // each once, whatever the lines it may answer
        for (const std::size_t l : *candidate.lines)
            for (const std::string_view path : barPaths(g_lines[l]))
                if (asked.lines[l] && g_answered.contains(path))
                    paths.insert(path);
        if (paths.empty() || candidate.object == pawn || !nearby(ue, candidate, here, asked.range) || objects::isDefault(ue, candidate.object))
            continue;
        for (const std::string_view path : paths) {
            questions.push_back({&g_answered.find(path)->second, candidate.object});
            about.emplace_back(candidate.object, path);
        }
    }
    const auto answers = questions.empty() ? std::vector<std::optional<float>>{} : library::numbers(ue, g_sources.calls, pawn, questions);
    if (answers.empty() && !questions.empty())
        return;
    g_answers.clear();
    for (std::size_t i = 0; i < answers.size(); ++i)
        if (answers[i])
            g_answers[about[i]] = *answers[i];
}

// What a candidate is now: the point it makes, or none (freed, out of range, used up, switched off, below the minimum
// value, dead).
std::optional<Found> pointOf(const xm::unreal::Reader& ue, std::uintptr_t pawn, const Candidate& candidate, const std::array<double, 3>& here,
                             const overlay::Asked& asked, const std::function<bool(std::uintptr_t)>& hostile, const Attitudes& attitudes)
{
    const std::uintptr_t object = candidate.object;
    const auto there = nearby(ue, candidate, here, asked.range);
    if (!there || objects::isDefault(ue, object)) // the near ones only first: a name (isDefault) is slow to read
        return std::nullopt;
    const auto& [actor, at] = *there;
    const auto attitude = attitudes.find(actor);
    // Whether a line may take this character: by the game's number when it is known, its enemies +hostile lines' only, a
    // +neutral or +friend line its own side alone; else a +hostile line asks the game's list of enemies, and without one
    // its conditions alone say who is one (a line without any marks no one: the player's own character would pass).
    const auto enemyBy = [&](const xm::ManifestDetect& line) { return g_sources.hostile ? hostile && hostile(actor) : !line.conditions.empty(); };
    // The game not asked yet (the first seconds after a load) or not answering: any of them may be an enemy.
    const bool enemiesUnknown = g_sources.attitude || (g_sources.hostile && !hostile);
    const auto takes = [&](const xm::ManifestDetect& line) {
        if (attitude != attitudes.end())
            return line.neutral ? attitude->second == Side::Neutral
                   : line.ally  ? attitude->second == Side::Friend
                                : line.hostile == (attitude->second == Side::Enemy);
        if (!line.peaceful())
            return !line.hostile || enemyBy(line);
        // A passer-by or an ally: neither the player's character nor one a +hostile line may mark, switched on or not.
        return actor != pawn && std::ranges::none_of(*candidate.lines, [&](std::size_t l) {
            return g_lines[l].hostile && passes(ue, object, g_lines[l]) && (enemiesUnknown || enemyBy(g_lines[l]));
        });
    };
    // The first line it passes; a line switched off keeps it from the next ones (rare equipment is no plain item),
    // an enemy excepted: a boss is one of the enemies while its own line is off.
    std::size_t index = g_lines.size();
    for (const std::size_t l : *candidate.lines)
        if ((asked.lines[l] || !g_lines[l].hostile) && passes(ue, object, g_lines[l]) && takes(g_lines[l])) {
            index = l;
            break;
        }
    if (index == g_lines.size() || !asked.lines[index])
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
    if (!line.valuePath.empty() && asked.minimum > 0 && (!priced || value < asked.minimum))
        return std::nullopt;
    const auto [x, y, z] = markedAt(at);
    Point point{.x = x, .y = y, .z = z, .line = index, .hostile = line.hostile, .treasure = line.treasure};
    if (attitude != attitudes.end() && !line.hostile)
        point.color = attitude->second == Side::Friend ? screen::kFriendColor : screen::kNeutralColor;
    if (ue.isA(actor, "Pawn")) // a character walks: its marker follows it at each frame
        point.placeAt = placeKept(ue, actor);
    // What names, colors and marks it: its item's title and price, its rarity, theft, a lock.
    point.title = pointTitle(ue, object, line, definition);
    point.missing = definition && g_missing.contains(definition);
    if (priced && !point.title.empty())
        point.value = value; // a price is said with an item's own name
    std::uint8_t flag = 0;
    if (readItem(line.rarityPath, &flag, 1) && (line.rarityHighest < 0 || flag <= line.rarityHighest || flag == line.rarityQuest))
        point.color = rarityColor(line, flag);
    point.stolen = readAt(line.stolenPath, &flag, 1) && flag;
    if (point.stolen)
        point.color = screen::kTheftColor; // over its rarity's
    point.locked = readAt(line.lockedPath, &flag, 1) && flag;
    if (!line.barPath.empty()) {
        const float now = numberAt(ue, object, line.barPath).value_or(0), most = numberAt(ue, object, line.barMaxPath).value_or(0);
        if (now <= 0)
            return std::nullopt; // dead
        if (!line.neutral) // a passer-by's health is not drawn
            point.bar = most > 0 ? std::clamp(now / most, 0.0f, 1.0f) : 1.0f;
    }
    if (!line.posturePath.empty())
        if (const float most = numberAt(ue, object, line.postureMaxPath).value_or(0); most > 0)
            point.posture = std::clamp(numberAt(ue, object, line.posturePath).value_or(0) / most, 0.0f, 1.0f);
    return Found{std::move(point), object, candidate.index, actor};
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
// killed, if its state changed (still what its line names) or its bar is empty; anything else (out of range, an enemy
// no longer listed, a spawner whose character left) is no event. Without `followed` (the last look long ago), nothing is compared.
std::vector<std::size_t> usedUp(const xm::unreal::Reader& ue, const std::vector<Found>& points, const overlay::Asked& asked, bool followed)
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
    for (const Found& found : points)
        now.push_back({found.object, found.index, found.point.line});
    std::vector<std::size_t> done;
    for (const auto& [object, objectIndex, l] : before) {
        if (std::ranges::contains(now, Seen{object, objectIndex, l}) || !asked.lines[l] || !shown(ue, object, objectIndex))
            continue; // still there, switched off, or freed (another object may be at its address)
        const xm::ManifestDetect& line = g_lines[l];
        if ((passes(ue, object, line, false) && !passes(ue, object, line)) || (!line.barPath.empty() && numberAt(ue, object, line.barPath).value_or(1) <= 0))
            done.push_back(l);
    }
    before = std::move(now);
    return done;
}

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
        ue.firstOfChain(structure, [&](std::uintptr_t c) {
            const auto fields = ue.fields(c);
            const auto cursor = std::ranges::find(fields, std::string("bShowMouseCursor"), &xm::unreal::Field::name);
            if (cursor == fields.end())
                return false;
            const auto rank = std::ranges::count_if(fields.begin(), cursor, [&](const auto& f) { return f.type == "BoolProperty" && f.offset == cursor->offset; });
            offset = rank < 8 ? cursor->offset : -1;
            mask = static_cast<std::uint8_t>(1u << rank);
            return offset >= 0;
        });
    }
    g_cursorMask = mask;
    g_cursorAt = offset >= 0 ? controller + static_cast<std::uintptr_t>(offset) : 0;
}

// Whether the game shows its mouse cursor now, for a manifest that hides the marks then.
bool gameCursorShown()
{
    const std::uintptr_t at = g_cursorAt;
    std::uint8_t byte = 0;
    return g_sources.hideWithCursor && at && g_host->read(at, &byte, 1) && (byte & g_cursorMask);
}

// Whether a function of the character's ("overlayhide <Function>()") said at the last look that nothing may be drawn.
std::atomic<bool> g_characterHides{false};

// What the character's function answers, a bool; false when it cannot, said once for each function.
bool characterSays(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::string& name)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(pawn), name);
    const auto answer = ue.returnField(function, "BoolProperty");
    std::vector<std::uint8_t> params;
    const std::string failed = !answer ? "no such function giving a bool" : objects::callFilled(ue, *g_host, pawn, function, {}, params);
    if (calls::notTaken(failed)) // the game paused or loading: as it answered at the last look
        return g_characterHides;
    static std::set<std::string> told; // the holder's thread only
    if (!failed.empty() && told.insert(name).second)
        say(std::format("overlayhide {}(): {}", name, failed));
    return failed.empty() && params[static_cast<std::size_t>(answer->offset)] != 0;
}

void askCharacter(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    g_characterHides = pawn && objects::settled(*g_host, pawn) &&
                       std::ranges::any_of(g_sources.hideWhile, [&](const std::string& name) { return characterSays(ue, pawn, name); });
}

// The game's own list of enemies, asked once per look and only when a line shown needs it.
std::function<bool(std::uintptr_t)> hostileTest(const xm::unreal::Reader& ue, std::uintptr_t pawn, const overlay::Asked& asked)
{
    for (std::size_t l = 0; l < g_lines.size(); ++l)
        if (g_lines[l].any() && asked.lines[l])
            return g_sources.hostile ? g_sources.hostile(ue, pawn, asked.range * objects::kCmPerMetre) : nullptr;
    return nullptr;
}

// The map's marker, at the player's height when the map gives none.
std::optional<Point> markerPoint(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& here)
{
    const auto marker = g_sources.marker && std::atomic_ref(g_marker).load() ? g_sources.marker(ue, pawn) : std::nullopt;
    if (!marker)
        return std::nullopt;
    const auto& [toX, toY, toZ] = *marker;
    const auto [x, y, z] = markedAt({toX, toY, toZ == 0 ? here[2] : toZ});
    return Point{.x = x, .y = y, .z = z, .title = xm::tr(overlay::kMapMarker),
                 .line = g_lines.size(), .color = overlay::kMapMarkerColor, .pinned = true};
}

// A passer-by another line marks by one of their parts (a merchant, by their trade) is left to it.
void leavePassersBy(std::vector<Found>& points)
{
    std::unordered_set<std::uintptr_t> marked;
    for (const Found& found : points)
        if (!g_lines[found.point.line].neutral)
            marked.insert(found.actor);
    std::erase_if(points, [&](const Found& found) { return g_lines[found.point.line].neutral && marked.contains(found.actor); });
}

// What each part of a look took, for the log: "camera 3, walk 12" (milliseconds).
class Laps {
public:
    void end(std::string_view part)
    {
        const unsigned long long now = GetTickCount64();
        text_ += std::format("{}{} {}", text_.empty() ? "" : ", ", part, now - std::exchange(last_, now));
    }
    const std::string& text() const { return text_; }

private:
    unsigned long long last_ = GetTickCount64();
    std::string text_;
};

// What the mark lines name around the player, now; only where the character is, without asked.points; none while it is
// nowhere. The holder's thread.
std::optional<overlay::Look> look(const xm::unreal::Reader& ue, std::uintptr_t pawn, const overlay::Asked& asked)
{
    const unsigned long long started = GetTickCount64();
    Laps laps;
    findCamera(ue, pawn);
    if (g_sources.hideWithCursor)
        findCursor(ue, pawn);
    askCharacter(ue, pawn);
    laps.end("camera");
    const auto here = pawn ? objects::placeOf(ue, *g_host, pawn) : std::nullopt;
    if (!here)
        return std::nullopt;
    overlay::Look seen;
    seen.here = metres(*here);
    seen.hereAt = placeKept(ue, pawn);
    if (!asked.points)
        return seen;
    walk(ue);
    laps.end("walk");
    takeTitles(pawn);
    laps.end("titles");
    const bool settled = objects::settled(*g_host, pawn);
    const auto hostile = settled ? hostileTest(ue, pawn, asked) : nullptr;
    laps.end("hostile");
    static const Attitudes kUnasked;
    const Attitudes& attitudes = settled && g_sources.attitude ? attitudesNow(ue, pawn, *here, asked.range) : kUnasked;
    laps.end("attitudes");
    if (settled && !g_answered.empty())
        askNumbers(ue, pawn, *here, asked);
    laps.end("numbers");
    askRecipes(ue, pawn, settled);
    laps.end("recipes");
    std::vector<Found> points;
    for (const Candidate& candidate : g_candidates)
        if (auto point = pointOf(ue, pawn, candidate, *here, asked, hostile, attitudes))
            points.push_back(std::move(*point));
    leavePassersBy(points);
    laps.end("points");
    static unsigned long long lookedAt = 0;
    seen.done = usedUp(ue, points, asked, started - lookedAt < kFollowedMs);
    lookedAt = GetTickCount64();
    for (Found& found : points)
        seen.points.push_back(std::move(found.point));
    seen.read.assign(g_lines.size(), true);
    if (auto marker = settled ? markerPoint(ue, pawn, *here) : std::nullopt)
        seen.points.push_back(std::move(*marker));
    static unsigned long long saidAt = 0;
    if (const unsigned long long took = GetTickCount64() - started; took > kSlowMs && (!saidAt || started - saidAt > kSlowSaidMs)) {
        saidAt = started;
        say(std::format("overlay: a look took {} ms ({} points of {} candidates; {})", took, points.size(), g_candidates.size(), laps.text()));
    }
    return seen;
}

// A bar's number: 0 for a field that cannot be read; none for what a library was not asked about (out of range by now).
std::optional<float> numberAt(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& path)
{
    if (!g_answered.contains(path))
        return objects::numberOf(ue, *g_host, object, path).value_or(0);
    const auto answer = g_answers.find({object, path});
    return answer == g_answers.end() ? std::nullopt : std::optional(answer->second);
}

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

// Whether one of its line's lootitem paths names something in the object's row, in the catalog or not.
bool lootNamed(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    const auto row = lootRowOf(ue, object, line);
    return row && std::ranges::any_of(line.lootItems, [&](const std::string& path) { return !nameThrough(ue, row->second, row->first->rowStruct, path).empty(); });
}

// The number a title kept out of reflection leads to: what the object holds first, 0 when it holds nothing.
std::int32_t heldNumber(std::uintptr_t object, const xm::NumberedText& text)
{
    return objects::numberThrough(*g_host, object, text.path).value_or(0);
}

// Whether the name of the object's number is one of these, separated by '|'.
bool numberedOneOf(std::uintptr_t object, const xm::NumberedText& text, std::string_view names)
{
    const std::string name = objects::numberedName(*g_host, heldNumber(object, text), text);
    return !name.empty() && std::ranges::any_of(std::views::split(names, '|'), [&](auto part) { return std::string_view(part) == name; });
}

// The item of that number, by its id in the catalog. 0 if none.
std::uintptr_t numberedDefinition(std::int32_t number, const xm::NumberedText& text)
{
    if (const auto known = g_byNumber.find(number); known != g_byNumber.end())
        return known->second;
    const std::string name = objects::numberedName(*g_host, number, text);
    if (name.empty())
        return 0; // not read: asked again at the next look
    const auto found = g_byTag.find(name);
    return g_byNumber[number] = found == g_byTag.end() ? 0 : found->second;
}

// A point's item definition, by the line's title path: an object field, or a name the catalog knows as an item's id (a
// pickup naming its table row), or that id's number. 0 if none.
std::uintptr_t definitionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line)
{
    if (const auto text = xm::numberedText(line.titlePath))
        return numberedDefinition(heldNumber(object, *text), *text);
    const auto title = line.titlePath.empty() || xm::keyedTitle(line.titlePath) ? std::nullopt : objects::fieldAt(ue, *g_host, object, line.titlePath);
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

// Whether one of the names (separated by '|') is the one name the field holds (a gameplay tag), or in its array of names.
bool taggedAny(const xm::unreal::Reader& ue, const objects::FieldAt& field, std::string_view names)
{
    std::uint32_t single[2]{}; // an FName: its index, then its number
    const bool alone = field.field.size == sizeof(single);
    if (alone && !readGame(field.address, single, sizeof(single)))
        return false;
    const std::string held = alone ? ue.name(single[0], single[1]) : std::string{};
    return std::ranges::any_of(std::views::split(names, '|'), [&](const auto part) {
        const std::string name{std::string_view(part)};
        return alone ? held == name : objects::namesHold(ue, *g_host, field.address, name);
    });
}

// Whether the field at `at`, reached by `path` from the object, differs from its class's default. Its first bytes tell: an
// object, a name, a text's data (shared with the default while unset).
bool ownValue(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t at, std::string_view path)
{
    const auto usual = objects::fieldAt(ue, *g_host, objects::defaultOf(ue, *g_host, ue.classOf(object)), path);
    std::uint64_t value = 0, unset = 0;
    return usual && readGame(at, &value, sizeof(value)) && readGame(usual->address, &unset, sizeof(unset)) && value != unset;
}

bool passes(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestDetect& line, bool states)
{
    if (states && line.held)
        if (const auto text = xm::numberedText(line.titlePath); text && !heldNumber(object, *text))
            return false; // emptied
    for (const xm::ManifestDetect::Condition& condition : line.conditions) {
        if (!states && condition.tag.empty() && condition.name.empty() && !condition.own)
            continue; // a state: whether used up, not what it is
        if (condition.own && condition.path == xm::ManifestDetect::kTitle) {
            if (pointTitle(ue, object, line, 0).empty())
                return false; // the game has no such text
            continue;
        }
        if (const auto text = xm::numberedText(condition.path)) {
            if (!numberedOneOf(object, *text, condition.name))
                return false;
            continue;
        }
        const auto field = lineField(ue, object, line, condition.path);
        const std::uintptr_t at = field ? field->address : 0;
        if (!at)
            return false;
        if (condition.own) {
            if (!ownValue(ue, object, at, condition.path))
                return false;
        } else if (!condition.tag.empty()) {
            if (!taggedAny(ue, *field, condition.tag))
                return false;
        } else if (!condition.still.empty()) {
            std::uintptr_t now = 0;
            if (!readGame(at, &now, sizeof now) || !now || !xm::nameMatches(condition.still, ue.nameOf(now)))
                return false; // used up: what it shows is another (an open chest's pose)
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
            if (!readGame(at, &named, 8) || !named || (ue.nameOf(named) != condition.name && !isAny(ue, named, condition.name)))
                return false;
        }
    }
    // What is held is known by its title's number (above), or by the loot.
    return !line.held || line.lootPath.empty() || xm::numberedText(line.titlePath) || lootNamed(ue, object, line);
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

// The +map lines' things among the candidates: each one's actor's name, place, title, and whether its line's conditions
// no longer hold (used up). Every one, whatever the range and the switches. The holder's thread.
void passThings(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    walk(ue);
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
        const auto there = objects::placed(ue, *g_host, candidate.object);
        if (!there)
            continue;
        std::string id = ue.nameOf(there->actor);
        if (id.empty() || id.starts_with("Default__"))
            continue;
        const std::uintptr_t definition = definitionOf(ue, candidate.object, g_lines[*line]);
        std::string title = pointTitle(ue, candidate.object, g_lines[*line], definition);
        if (title.empty() && lootIsMoney(ue, candidate.object, g_lines[*line]))
            title = g_lines[*line].lootMoneyName; // translated where it is shown
        found.push_back({std::move(id), *line, there->at, std::move(title), !passes(ue, candidate.object, g_lines[*line]), definition});
    }
    if (const unsigned long long took = GetTickCount64() - started; took > kSlowMs)
        say(std::format("map: a pass over the things took {} ms ({} of {} candidates)", took, found.size(), g_candidates.size()));
    const std::lock_guard lock(g_lock);
    g_things = std::move(found);
    g_thingsAt = GetTickCount64();
    g_thingsWalks = g_walks;
}

// The camera at this frame, in metres: its axes from its pitch and yaw; its field of view the horizontal one, unless the
// local player keeps the vertical one (the camera's, at its own aspect ratio).
std::optional<overlay::View> viewNow(std::string& error)
{
    View camera;
    {
        const std::lock_guard lock(g_lock);
        camera = g_camera;
    }
    auto eye = camera.pov ? readEye(camera) : std::nullopt;
    if (!eye) {
        error = "the game's camera could not be read";
        return std::nullopt;
    }
    auto& view = eye->view;
    if (const auto eyes = firstperson::eyes()) // what is drawn is seen from there, turned the same
        std::ranges::copy(*eyes, view.begin());
    const double pitch = view[3] * kRadiansPerDegree, yaw = view[4] * kRadiansPerDegree;
    const double cp = std::cos(pitch), sp = std::sin(pitch), cw = std::cos(yaw), sw = std::sin(yaw);
    RECT screen{};
    const bool tall = g_axis == 2 && GetClientRect(static_cast<HWND>(g_host->window()), &screen) && screen.right < screen.bottom;
    const bool keepVertical = (g_axis == 0 || tall) && eye->aspect > 0.1f;
    const double fov = eye->fov * kRadiansPerDegree;
    return overlay::View{{metres(view[0]), metres(view[1]), metres(view[2])},
                         {cp * cw, cp * sw, sp},
                         {-sp * cw, -sp * sw, cp},
                         keepVertical ? 2 * std::atan(std::tan(fov / 2) / eye->aspect) : fov,
                         !keepVertical,
                         true}; // Unreal's axes: y to the right of x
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
    if (lines.empty() || !PW_HAS(host, overlay))
        return;
    g_sources = std::move(sources);
    g_lines = lines;
    for (const xm::ManifestDetect& line : lines)
        for (const std::string_view path : barPaths(line))
            if (auto call = xm::libraryCall(path))
                g_answered.insert_or_assign(std::string(path), std::move(*call));
    overlay::Source source;
    for (const xm::ManifestDetect& line : lines)
        source.marks.push_back(overlay::markOfLine(line, true));
    source.minimumAtFirst = 0;
    if (g_sources.marker)
        source.extras.push_back({overlay::kMapMarker, overlay::kMapMarkerLine, &g_marker});
    if (g_sources.missing)
        source.extras.push_back({"Herbalist", "The plants and items your known recipes lack are circled in gold.", &g_herbalist});
    source.view = viewNow;
    source.viewAtDraw = true;
    source.placeNow = [](std::uintptr_t placeAt) -> std::optional<overlay::Place> {
        const auto at = objects::threeAt(*g_host, {placeAt, g_placeDoubles});
        return at ? std::optional(markedAt(*at)) : std::nullopt;
    };
    source.look = [&holder](overlay::Asked asked, std::function<void(std::optional<overlay::Look>)> answer) {
        holder.run([asked = std::move(asked), answer = std::move(answer)](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            answer(look(ue, pawn, asked));
        });
    };
    source.every = std::chrono::seconds(1);
    source.fresh = std::chrono::seconds(10); // the holder's thread is shared: a look may wait a few seconds
    source.ready = g_sources.playing;
    source.hidesNow = [] { return gameCursorShown() || filmed() || g_characterHides; };
    source.windowsCursorHides = !g_sources.hideWithCursor; // with overlayhide cursor, the game's own cursor tells
    source.minimap = g_sources.minimap;
    source.threat = std::ranges::any_of(lines, &xm::ManifestDetect::hostile);
    overlay::start(host, std::move(source));
    if (std::ranges::any_of(g_lines, &xm::ManifestDetect::onMap)) // the Map tab's things, the overlay off too
        objects::everySecond(holder, [](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            if (pawn && objects::settled(*g_host, pawn))
                passThings(ue, pawn);
        });
}

} // namespace unrealoverlay
