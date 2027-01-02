// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Summon page: creatures made in front of the player through the game's own function (the summoner line), as the
// game makes its own: their definition loaded through the engine, then the call, then Activate on what it returns (an
// asynchronous action). The creature appears a moment later; the module takes the new characters that appear near
// where it asked as its own, to count them on the tiles and take them away (Remove).

#include "summons.hpp"

#include "core/bytes.hpp"
#include "core/i18n.hpp"
#include "core/lower_case.hpp"
#include "core/replaced.hpp"
#include "../common/module.hpp"
#include "../common/grid_refresh.hpp"
#include "../common/page_rows.hpp"
#include "objects.hpp"
#include "unreal/calls.hpp"
#include "unreal/inventory.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

namespace summons {
namespace {

using xm::bytes::toHex;
using xm::modules::g_host;
using xm::modules::say;
xm::unreal::Holder* g_holder = nullptr;
std::optional<xm::ManifestCall> g_unsummon; // called on an object reached from a creature once it is dead or gone
// The summoner's steps: its call, then each one after "then": the object called (a class's; "{made}", what the step
// before gave, with object fields after it: "{made}/SpawnedActor"), its function and its words.
struct Step {
    std::string target;
    std::string function;
    std::vector<std::string> args;

    // Whether it acts on, or passes, what the step before made.
    bool usesMade() const
    {
        return target.starts_with("{made}") || std::ranges::find(args, std::string("{made}")) != args.end();
    }
};
std::vector<Step> g_steps;

// The steps of a summoner line: its call, then one per "then" (the object, the function, then its words).
std::vector<Step> stepsOf(const xm::ManifestCall& summoner)
{
    std::vector<Step> steps{{summoner.objectClass, summoner.function, {}}};
    for (std::size_t i = 0; i < summoner.args.size(); ++i) {
        if (summoner.args[i] == "then" && i + 2 < summoner.args.size()) {
            steps.push_back({summoner.args[i + 1], summoner.args[i + 2], {}});
            i += 2;
        } else {
            steps.back().args.push_back(summoner.args[i]);
        }
    }
    return steps;
}
// Whether a step's object is reached through {made} ("{made}/SpawnedActor"): the last step's object is then the creature
// itself, taken as summoned without walking the object table (a second or two each on a game of many objects).
bool g_madeReachesCreature = false;
std::vector<xm::ManifestSummon> g_lines;
Calls g_calls;
Pictures g_pictures;

constexpr double kAheadCm = 400;         // in front of the player
constexpr double kApartCm = 150;         // side by side when several
constexpr int kPerRow = 5;               // creatures side by side, then another row behind
constexpr unsigned long long kClaimMs = 15000; // a character appearing this long after the call may be the one asked for
constexpr double kClaimCm = 1500;        // this near the place asked
constexpr unsigned long long kKillingMs = 5000; // a creature Remove kills is hit again this long, until dead
constexpr unsigned long long kHitMs = 1000;     // the pace of those hits
// One the game's death function killed: called again after kDyingRetryMs if still there (a call made while it was still
// arriving is ignored; a death took 10 to 21 s, so one under way is never started over), given kDyingMs in all.
constexpr unsigned long long kDyingRetryMs = 25000;
constexpr unsigned long long kDyingMs = 75000;
using xm::unreal::kRadiansPerDegree;
// The pictures: loads asked of the engine together, passes a load has to show its Direct3D texture, loads of one picture
// (the game frees many before they are filled), the wait for a texture to be filled, and the tries at loading the table.
constexpr std::size_t kLoadsAtOnce = 16;
constexpr int kLooksPerLoad = 100, kAskEvery = 50; // passes a load has to come (10 s), and those between two asks
constexpr int kTriesPerLoad = 400; // 40 s, at one pass every 100 ms while pictures load
constexpr int kReloads = 100;
constexpr unsigned long long kFilledMs = 3000;
constexpr int kTableTries = 10;                     // tries at loading the table, kTableTryMs apart
constexpr unsigned long long kTableTryMs = 1000;    // a load may be waited for: not at each pass
constexpr unsigned long long kCountsMs = 1000;      // the creatures' steps and counts, while no summoner's steps wait

// The holder's thread only.
struct Kept {
    std::uintptr_t object = 0;
    std::int32_t index = -1;
    bool lived = false; // seen with its health above 0: one just made may have none yet
    // What the unsummon line calls once it is dead or gone (its spawner), found when it appeared.
    std::uintptr_t leftover = 0;
    std::int32_t leftoverIndex = -1;
};
struct Pending {
    std::size_t line = 0;
    std::array<double, 3> place{};
    unsigned long long since = 0;
};
std::unordered_map<std::uintptr_t, std::int32_t> g_known; // the characters at the last look, by address: their index
std::vector<Pending> g_pending;                           // creatures asked for, not seen yet
std::deque<std::pair<std::size_t, int>> g_waiting;        // tiles asked for (line, count), summoned one after the other
std::vector<std::vector<Kept>> g_made;                    // per line: the creatures summoned, alive or dead

// A definition loaded: its class, its default object, and a soft reference to it.
struct Definition {
    std::uintptr_t structure = 0;
    std::uintptr_t defaults = 0;
    std::vector<std::uint8_t> soft;
    std::string id; // its line's row: what the game knows it by ("text:{row}")
};

// The steps left of creatures being made, each tried at a later tick: a step on a field of {made} still empty (a
// character the game loads first) again at each tick, the claim's time at most since the step before.
struct Later {
    std::size_t line = 0;
    std::size_t step = 0;
    std::uintptr_t made = 0;
    Definition loaded;
    std::array<double, 3> place{};
    double yaw = 0;
    unsigned long long since = 0;
};
std::vector<Later> g_later;

// Creatures Remove kills, still counted until dead: a game may take one hit of several in a frame (three wolves, one
// died), so each is hit again at the next ticks.
struct Dying {
    Kept kept;
    unsigned long long since = 0, hitAt = 0; // killed, last hit
};
std::vector<Dying> g_dying;

// Each line's picture and name from the summontable, the holder's thread only: the texture loaded, the Direct3D one
// found under it, when it was found (handed to the menu 3 s later, once filled), tries left.
struct Look {
    // Its row's picture field, copied: the table is freed by the game's collector.
    // shortcut: a shallow copy, its SubPathString (empty for a texture) still points into the table; deep-copy it if a
    // game's pictures have one.
    std::vector<std::uint8_t> soft;
    std::uintptr_t texture = 0;
    std::string name; // the texture's, to tell it from another object made at its address once freed
    std::uintptr_t native = 0;
    unsigned long long seen = 0;
    int tries = kTriesPerLoad; // passes left for this load to show its Direct3D texture
    int reloads = kReloads;    // loads left
    int looks = 0;             // passes it was looked for in, its load asked of the engine
};
std::vector<Look> g_looks;
std::atomic<bool> g_looking = false; // pictures still being loaded

// For the tiles (render thread), from the holder's thread.
std::mutex g_tileLock;
std::vector<int> g_counts;
std::vector<std::string> g_names;           // per line: its name in the game's language, "" for its title
std::vector<std::uintptr_t> g_pictureOf;   // per line: its Direct3D texture, 0 for its letter
std::vector<bool> g_pictureLeft;           // per line: its picture still to come
std::vector<std::size_t> g_shown;          // the lines on screen, then those after them, as the page's last fill said
unsigned long long g_pageAt = 0;           // that fill's time: pictures load only while the page is open
std::atomic<int> g_tracked = 0; // pending and summoned: while there are none, nothing is looked at
// Steps of a summoner waiting (g_later): ticks every 100 ms meanwhile, a step needing only a few frames of the game
// after the last (a summoner of one step never has any: its pace is unchanged).
std::atomic<bool> g_stepping = false;
std::atomic<bool> g_queued = false;

// Whether an object is a character (a Pawn): its class's chain compared by address, each class's answer kept (by name,
// every object of the game took seconds).
bool isCharacter(const xm::unreal::Reader& ue, std::uintptr_t object)
{
    // With the class's InternalIndex: a class unloaded and another made at its address is weighed again.
    static std::unordered_map<std::uintptr_t, std::pair<std::int32_t, bool>> byClass; // the holder's thread
    const std::uintptr_t structure = ue.classOf(object);
    const std::int32_t classIndex = objects::indexOf(*g_host, structure);
    if (const auto known = byClass.find(structure); known != byClass.end() && known->second.first == classIndex)
        return known->second.second;
    const std::uintptr_t pawn = objects::classNamed(ue, *g_host, "Pawn");
    const bool character = pawn && ue.firstOfChain(structure, [&](std::uintptr_t c) { return c == pawn; });
    byClass[structure] = {classIndex, character};
    return character;
}

// The characters (pawns) now; those that were not there at the last look are given back.
std::vector<std::uintptr_t> lookAtCharacters(const xm::unreal::Reader& ue)
{
    std::unordered_map<std::uintptr_t, std::int32_t> now;
    std::vector<std::uintptr_t> fresh;
    ue.eachObject([&, seen = std::size_t{0}](std::uintptr_t object) mutable {
        if (seen++ % objects::kHoldEvery == 0)
            g_holder->holdMeanwhile(ue);
        if (!isCharacter(ue, object) || objects::isDefault(ue, object))
            return;
        const std::int32_t index = objects::indexOf(*g_host, object);
        now.emplace(object, index);
        if (const auto known = g_known.find(object); known == g_known.end() || known->second != index)
            fresh.push_back(object);
    });
    g_known.swap(now);
    return fresh;
}

void unsummon(const xm::unreal::Reader& ue, const Kept& kept, std::uintptr_t pawn);

// A line's title in the player's language.
std::string titleOf(std::size_t line)
{
    return xm::tr(g_lines[line].shownTitle().c_str());
}

// A line's name in `names` (g_names, or the page's copy): the game's own for its row, else its title.
std::string nameIn(const std::vector<std::string>& names, std::size_t line)
{
    return line < names.size() && !names[line].empty() ? names[line] : titleOf(line);
}

// A line's name as its tile shows it: the game's own, else the line's title.
std::string shownName(std::size_t line)
{
    const std::lock_guard guard(g_tileLock);
    return nameIn(g_names, line);
}

// A creature of a line, kept as summoned: the object the unsummon line acts on found from it now.
void adopt(const xm::unreal::Reader& ue, std::size_t line, std::uintptr_t creature)
{
    say(std::format("summon: {} appeared", g_lines[line].shownTitle()));
    const std::uintptr_t leftover = g_unsummon ? objects::follow(ue, *g_host, creature, std::string_view(g_unsummon->objectClass)) : 0;
    const std::int32_t index = objects::indexOf(*g_host, creature);
    g_made[line].push_back({creature, index, false, leftover, objects::indexOf(*g_host, leftover)});
    g_known.insert_or_assign(creature, index); // not new to the next look: one still awaited beside it would take it too
}

// Another character (a save loaded): the places asked were the last world's, its characters are not the ones asked; the
// steps waiting and the creatures being killed belong to it. Its InternalIndex too: a save loaded may make the new
// character at the old one's address.
void forgetOnLoad(std::uintptr_t pawn)
{
    static std::uintptr_t lastPawn = 0;
    static std::int32_t lastIndex = -1;
    const std::int32_t index = objects::indexOf(*g_host, pawn);
    if ((std::exchange(lastPawn, pawn) != pawn) | (std::exchange(lastIndex, index) != index)) {
        g_pending.clear();
        g_waiting.clear();
        g_later.clear();
        g_dying.clear();
    }
}

// The new characters near a place asked for become the summoned ones; the dead and gone are let go; the counts follow.
// shortcut: another character appearing there in those seconds (an enemy arriving) is taken too; a summoner
// giving back the made character would be exact, when a game's has one.
void claim(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    forgetOnLoad(pawn);
    // The object table walked only while creatures are awaited: the summoned ones need no walk to be kept counted.
    for (const std::uintptr_t fresh : g_pending.empty() ? std::vector<std::uintptr_t>{} : lookAtCharacters(ue)) {
        if (fresh == pawn)
            continue;
        const auto at = objects::placeOf(ue, *g_host, fresh);
        const auto distance = [&](const Pending& p) { return std::hypot(p.place[0] - (*at)[0], p.place[1] - (*at)[1], p.place[2] - (*at)[2]); };
        const auto asked = at && !g_pending.empty() ? std::ranges::min_element(g_pending, {}, distance) : g_pending.end();
        if (asked != g_pending.end() && distance(*asked) < kClaimCm) {
            const std::size_t line = asked->line;
            adopt(ue, line, fresh);
            g_pending.erase(asked);
            // A game that makes its creatures seconds after the call: the player told once the last one asked is there.
            if (std::ranges::none_of(g_pending, [line](const Pending& p) { return p.line == line; }))
                g_host->notify(xm::trf("Summoned: {}", shownName(line)).c_str());
        } else if (!g_pending.empty()) {
            g_known.erase(fresh); // not placed yet (made, then moved), or not one asked: weighed again at the next look
        }
    }
    const unsigned long long now = GetTickCount64();
    std::erase_if(g_pending, [now](const Pending& p) {
        const bool late = now - p.since > kClaimMs;
        if (late) // the call went through, but nothing appeared near the place asked
            say(std::format("summon: a {} asked for did not appear within {} s", g_lines[p.line].shownTitle(), kClaimMs / 1000));
        return late;
    });
    int tracked = static_cast<int>(g_pending.size() + g_later.size() + g_waiting.size());
    std::vector<int> counts(g_made.size());
    for (std::size_t line = 0; line < g_made.size(); ++line) {
        std::erase_if(g_made[line], [&ue, pawn](Kept& kept) {
            bool done = !objects::alive(ue, *g_host, kept.object, kept.index);
            if (!done && g_calls.dead) {
                const std::optional<bool> dead = g_calls.dead(ue, kept.object); // none: its health not readable yet
                kept.lived |= dead == false;
                done = dead == true && kept.lived;
            }
            if (done)
                unsummon(ue, kept, pawn);
            return done;
        });
        counts[line] = static_cast<int>(g_made[line].size());
        tracked += counts[line];
    }
    const std::lock_guard guard(g_tileLock);
    g_counts = std::move(counts);
    g_tracked = tracked;
}

// The place of the `k`th of `count` creatures: rows of kPerRow side by side, one behind the other, in front of `here`
// facing `yaw` (degrees).
std::array<double, 3> spotOf(const std::array<double, 3>& here, double yaw, int k, int count)
{
    const int row = k / kPerRow, columns = std::min(kPerRow, count - row * kPerRow);
    const double side = (k % kPerRow - (columns - 1) / 2.0) * kApartCm, ahead = kAheadCm + row * kApartCm;
    const double c = std::cos(yaw * kRadiansPerDegree), s = std::sin(yaw * kRadiansPerDegree);
    return {here[0] + c * ahead - s * side, here[1] + s * ahead + c * side, here[2]};
}

// Where the player stands and faces (the controller's yaw, degrees); none without a character in the world.
std::optional<std::pair<std::array<double, 3>, double>> standing(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const auto here = objects::placeOf(ue, *g_host, pawn);
    const std::uintptr_t controller = objects::controllerOf(ue, *g_host, pawn);
    const auto rotation = controller ? objects::fieldOf(ue, ue.classOf(controller), "ControlRotation") : std::nullopt;
    if (!here || !rotation)
        return std::nullopt;
    const std::uintptr_t at = controller + static_cast<std::uintptr_t>(rotation->offset);
    double yaw = 0; // pitch, yaw, roll: doubles on Unreal 5, floats on Unreal 4
    float yawFloat = 0;
    if (rotation->size == 24 ? !g_host->read(at + 8, &yaw, 8) : !g_host->read(at + 4, &yawFloat, 4))
        return std::nullopt;
    return std::pair{*here, rotation->size == 24 ? yaw : yawFloat};
}

// The unsummon line's call on what a creature left (its spawner), once it is dead or gone: logged if it fails.
void unsummon(const xm::unreal::Reader& ue, const Kept& kept, std::uintptr_t pawn)
{
    if (!g_unsummon)
        return;
    // Not found when it appeared (a field the game fills a moment later): looked for again, while the creature is there.
    std::uintptr_t leftover = kept.leftover;
    std::int32_t leftoverIndex = kept.leftoverIndex;
    if (!leftover && objects::alive(ue, *g_host, kept.object, kept.index)) {
        leftover = objects::follow(ue, *g_host, kept.object, std::string_view(g_unsummon->objectClass));
        leftoverIndex = objects::indexOf(*g_host, leftover);
    }
    if (!leftover || !objects::alive(ue, *g_host, leftover, leftoverIndex)) {
        if (!leftover)
            say("summon: unsummon: no " + g_unsummon->objectClass + " found");
        return;
    }
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(leftover), g_unsummon->function);
    std::vector<std::string> args;
    for (const std::string& word : g_unsummon->args)
        args.push_back(g_calls.argument(ue, word, pawn));
    std::vector<std::uint8_t> params;
    if (const std::string failed = function ? objects::callFilled(ue, *g_host, leftover, function, args, params) : g_unsummon->function + " not found";
        !failed.empty())
        say("summon: unsummon: " + failed);
}

// A summoner's word as the call takes it, for a parameter of `size` bytes and the creature to make at `place`:
// {definition}, {default:Field}, {class}, text:{row}, {world}, {place}, {x}, {y}, {z}, {transform}, {rotation}, {yaw},
// {facing}, {made} (what the step before gave), else the module's own words. `failed` says why when it cannot be given.
std::string argumentFor(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::string& word, std::int32_t size,
                        const Definition& definition, const std::array<double, 3>& place, double yaw, std::uintptr_t made,
                        std::string& failed)
{
    const double towardPlayer = std::fmod(yaw + 180, 360);
    if (word == "{class}")
        return std::format("{:X}", definition.structure);
    if (word == xm::ManifestSummon::kRowWord)
        return "text:" + definition.id;
    if (word == "{world}") // the character's: its level's owner
        return std::format("{:X}", ue.outerOf(ue.outerOf(pawn)));
    if (word == "{made}") {
        if (!made)
            failed = "{made}: the step before gave no object";
        return std::format("{:X}", made);
    }
    if (word == "{transform}") {
        // An FTransform: the rotation (a quaternion facing the player, as {rotation}), the place, the scale (1), each
        // padded to 16 bytes; floats on Unreal 4 (48 bytes), doubles on Unreal 5 (96).
        const double half = (yaw + 180) * kRadiansPerDegree / 2;
        const std::array<double, 12> parts{0, 0, std::sin(half), std::cos(half), place[0], place[1], place[2], 0, 1, 1, 1, 0};
        if (size == 96)
            return "hex:" + toHex(parts.data(), 96);
        std::array<float, 12> floats{};
        std::ranges::transform(parts, floats.begin(), [](double v) { return static_cast<float>(v); });
        if (size != 48)
            failed = word + ": the parameter is no transform";
        return "hex:" + toHex(floats.data(), 48);
    }
    if (word == "{definition}") {
        // The call copies the parameter's size from it: a smaller one (a class pointer) would get the empty weak pointer.
        if (size != static_cast<std::int32_t>(definition.soft.size()))
            failed = word + ": the parameter is no soft class reference";
        return std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(definition.soft.data()));
    }
    if (word.starts_with("{default:") && word.ends_with('}')) {
        const auto field = objects::fieldOf(ue, definition.structure, word.substr(9, word.size() - 10));
        const std::uintptr_t at = field ? definition.defaults + static_cast<std::uintptr_t>(field->offset) : 0;
        // An empty one (a definition naming no AI): the game's function would read through it and crash.
        std::vector<std::uint8_t> value(static_cast<std::size_t>(field ? std::max(field->size, 0) : 0));
        if (!field || size != field->size || !g_host->read(at, value.data(), value.size()) ||
            std::ranges::all_of(value, [](std::uint8_t b) { return b == 0; }))
            failed = word + ": no such field, not the parameter's size, or empty";
        return std::format("copy:{:X}", at);
    }
    if (word == "{place}") {
        const std::array<float, 3> floats{static_cast<float>(place[0]), static_cast<float>(place[1]), static_cast<float>(place[2])};
        return "hex:" + (size >= 24 ? toHex(place.data(), 24) : toHex(floats.data(), 12));
    }
    if (word == "{rotation}") {
        // An FRotator facing the player (pitch, yaw, roll): a creature made looking away does not see them. Floats on
        // Unreal 4 (12 bytes), doubles on Unreal 5 (24).
        const std::array<double, 3> facing{0, towardPlayer, 0};
        const std::array<float, 3> floats{0, static_cast<float>(towardPlayer), 0};
        if (size != 12 && size != 24)
            failed = word + ": the parameter is no rotator";
        return "hex:" + (size == 24 ? toHex(facing.data(), 24) : toHex(floats.data(), 12));
    }
    if (word == "{x}" || word == "{y}" || word == "{z}") // the place, a number at a time
        return std::format("{}", place[static_cast<std::size_t>(word[1] - 'x')]);
    if (word == "{yaw}")
        return std::format("{}", yaw);
    if (word == "{facing}")
        return std::format("{}", towardPlayer);
    return g_calls.argument(ue, word, pawn);
}

// The object a step calls: a class's, or what the step before gave ("{made}"), and object fields from it. 0 if none.
std::uintptr_t targetOf(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::string& target, std::uintptr_t made)
{
    if (!target.starts_with("{made}"))
        return g_calls.object(ue, target, pawn);
    const std::string_view path = std::string_view(target).substr(6);
    if (path.empty() || !made)
        return made;
    return path.starts_with('/') ? objects::follow(ue, *g_host, made, path.substr(1)) : 0;
}

// One creature at `place`: the summoner's step `first` on its object, the object it gives back passed on as {made}; the
// next step waits in g_later for the next tick (a spawner made and finished in one frame made nothing: the game finishes
// it the frames after), as does a step on a field of {made} still empty. A single step that gives back an object with
// an Activate function (an asynchronous action) gets it called. Once the last step is done, the creature is awaited
// there. "" on success, else what failed.
std::string summonOne(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::size_t line, const Definition& loaded,
                      const std::array<double, 3>& place, double yaw, std::size_t first = 0, std::uintptr_t made = 0,
                      unsigned long long since = GetTickCount64())
{
    const Step& step = g_steps[first];
    const std::uintptr_t object = targetOf(ue, pawn, step.target, made);
    if (!object && made && step.target.starts_with("{made}/")) {
        g_later.push_back({line, first, made, loaded, place, yaw, since});
        return {};
    }
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), step.function) : 0;
    if (!function)
        return step.target + "." + step.function + " not found";
    std::vector<std::int32_t> sizes;
    for (const auto& p : ue.fields(function))
        if (p.flags & xm::unreal::kParm && !(p.flags & xm::unreal::kReturnParm))
            sizes.push_back(p.size);
    std::vector<std::string> args;
    for (std::size_t i = 0; i < step.args.size(); ++i) {
        std::string failed;
        args.push_back(argumentFor(ue, pawn, step.args[i], i < sizes.size() ? sizes[i] : 0, loaded, place, yaw, made, failed));
        if (!failed.empty())
            return step.function + ": " + failed;
    }
    std::vector<std::uint8_t> params;
    if (const std::string failed = objects::callFilled(ue, *g_host, object, function, args, params); !failed.empty())
        return step.function + ": " + failed;
    if (ue.returnField(function, "ObjectProperty")) { // an object it gives back is the next steps' {made}
        const auto answer = objects::returned(ue, function, params);
        std::uintptr_t given = 0;
        std::memcpy(&given, answer.data(), std::min(answer.size(), sizeof given));
        if (given)
            made = given;
    }
    if (first + 1 < g_steps.size()) {
        g_later.push_back({line, first + 1, made, loaded, place, yaw, GetTickCount64()});
        return {};
    }
    // An asynchronous action comes back: it does its work once activated.
    if (const std::uintptr_t activate = g_steps.size() == 1 && made ? calls::findFunction(ue, ue.classOf(made), "Activate") : 0)
        if (std::string failed = objects::callBare(ue, *g_host, made, activate); !failed.empty())
            return "Activate: " + failed;
    // The last step called the creature itself (what the step before made, or a field of it): kept as summoned now, not
    // one of the others that come with it (a dog tamer's dog). Else the character appearing near the place.
    if ((step.target == "{made}" || step.target.starts_with("{made}/")) && isCharacter(ue, object)) {
        adopt(ue, line, object);
    } else if (made && isCharacter(ue, made)) { // given back by a step, the last or one before (a game's two kinds of creatures)
        adopt(ue, line, made);
    } else if (g_madeReachesCreature) {
        // No snapshot of the characters there was taken (see next()): one appearing nearby cannot be told apart.
        return step.target + " is no character: the creature is not counted";
    } else {
        g_pending.push_back({line, place, GetTickCount64()});
    }
    return {};
}

// `count` creatures of a line, in rows in front of the player. "" on success, else what failed.
std::string summon(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::size_t line, int count)
{
    const xm::ManifestSummon& summon = g_lines[line];
    Definition loaded{.id = summon.row};
    loaded.structure = objects::loadAsset(ue, *g_host, summon.path, true);
    // Its default object and its soft reference only when a step's words take them: finding the default object walks
    // the object table (a second on a game of many objects).
    bool wantsDefaults = false, wantsSoft = false;
    for (const Step& step : g_steps)
        for (const std::string& word : step.args) {
            wantsDefaults |= word.starts_with("{default:");
            wantsSoft |= word == "{definition}";
        }
    loaded.defaults = loaded.structure && wantsDefaults ? objects::defaultOf(ue, *g_host, loaded.structure) : 0;
    if (wantsSoft)
        loaded.soft = objects::softReference(ue, *g_host, summon.path, true);
    if (!loaded.structure || (wantsDefaults && !loaded.defaults) || (wantsSoft && loaded.soft.empty()))
        return summon.path + " not loaded";
    const auto where = standing(ue, pawn);
    if (!where)
        return "no place in front of the player";
    const auto [here, yaw] = *where;
    // Those there before were looked at by next(), just before.
    for (int k = 0; k < count; ++k) {
        const std::array<double, 3> place = spotOf(here, yaw, k, count);
        if (std::string failed = summonOne(ue, pawn, line, loaded, place, yaw); !failed.empty()) {
            if (k == 0)
                return failed;
            // A failure after some were made: those appear and are counted, so the tile is not said to fail; logged only.
            say(std::format("summon {}: {} of {} made, then {}", summon.path, k, count, failed));
            return {};
        }
    }
    return {};
}

// The rows of the summontable, by name in lower case (FNames compare without it).
std::unordered_map<std::string, std::uintptr_t> rowsOf(const xm::unreal::Reader& ue, std::uintptr_t table)
{
    std::unordered_map<std::string, std::uintptr_t> rows;
    for (const auto& r : objects::tableRows(ue, *g_host, table))
        rows.emplace(xm::lowered(r.name), r.row);
    return rows;
}

// The summontable loaded through the engine: one try per kTableTryMs (the passes run every 100 ms while pictures load,
// and a load is waited for), kTableTries at most. 0 until then.
std::uintptr_t loadTable(const xm::unreal::Reader& ue)
{
    static unsigned long long lastTry = 0;
    static int failures = 0;
    const unsigned long long now = GetTickCount64();
    if (now - lastTry < kTableTryMs || !calls::worldSettled(ue))
        return 0; // not settled: loadAsset would refuse it, not counted as a failure
    lastTry = now;
    const std::uintptr_t loaded = objects::loadAsset(ue, *g_host, g_pictures.table->path, false);
    if (!loaded && ++failures >= kTableTries) {
        say("summon: cannot load " + g_pictures.table->path + ": no pictures or names");
        g_looking = false;
    }
    return loaded;
}

// The names read, for the page; the pictures whose reference is in g_looks are to load.
void takeTable(std::vector<std::string> names)
{
    const std::lock_guard guard(g_tileLock);
    g_names = std::move(names);
    g_pictureLeft.resize(g_looks.size());
    for (std::size_t line = 0; line < g_looks.size(); ++line)
        g_pictureLeft[line] = !g_looks[line].soft.empty();
}

// The summontable read once: each line's name (when it has no title of its own) and its picture's soft reference, copied
// (the table is freed by the game's collector). False if the table cannot be loaded yet.
bool readTable(const xm::unreal::Reader& ue)
{
    const auto& table = *g_pictures.table;
    const std::uintptr_t loaded = loadTable(ue);
    if (!loaded)
        return false;
    g_looks.resize(g_lines.size());
    const auto rows = rowsOf(ue, loaded);
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, loaded);
    // Only the types the engine's calls take: another field would be read as one and crash the game.
    // "Class.Function", given the row's name; its class looked for once here, not again for each line when the game lacks it.
    const std::size_t dot = table.name.rfind('.');
    const bool nameByFunction = dot != std::string::npos && objects::classNamed(ue, *g_host, table.name.substr(0, dot)) != 0;
    auto name = rowStruct && !nameByFunction ? objects::fieldOf(ue, rowStruct, table.name) : std::nullopt;
    auto picture = rowStruct ? objects::fieldOf(ue, rowStruct, table.picture) : std::nullopt;
    // A name kept as a localization key (a structure with Namespace and Key strings) is read through the engine.
    const auto keyedParts = name && name->type == "StructProperty" ? calls::keyedTextParts(ue, name->structure) : std::nullopt;
    const bool keyed = keyedParts.has_value();
    const auto [keySpace, keyAt] = keyedParts.value_or(std::pair{-1, -1});
    if (name && name->type != "TextProperty" && !keyed) {
        say(std::format("summon: {} is a {}, not a text: no names", table.name, name->type));
        name.reset();
    }
    if (picture && picture->type != "SoftObjectProperty") {
        say(std::format("summon: {} is a {}, not a soft object reference: no pictures", table.picture, picture->type));
        picture.reset();
    }
    std::vector<std::string> names(g_lines.size());
    for (std::size_t line = 0; line < g_lines.size(); ++line) {
        const xm::ManifestSummon& summon = g_lines[line];
        if (nameByFunction && summon.title.empty() && !summon.row.empty())
            names[line] = objects::textBy(ue, *g_host, table.name, summon.row);
        const auto row = rows.find(xm::lowered(summon.picture.empty() ? summon.row : summon.picture));
        if (summon.row.empty() || row == rows.end())
            continue;
        if (picture && !g_pictures.iconPath.empty()) {
            g_looks[line].soft.resize(static_cast<std::size_t>(std::max(picture->size, 0)));
            g_host->read(row->second + static_cast<std::uintptr_t>(picture->offset), g_looks[line].soft.data(), g_looks[line].soft.size());
        }
        if (name && g_lines[line].title.empty()) { // a line with a title of its own keeps it (a variant, its base's picture)
            const std::uintptr_t at = row->second + static_cast<std::uintptr_t>(name->offset);
            names[line] = keyed ? objects::keyedTextOf(ue, *g_host, at, keySpace, keyAt) : objects::textOf(ue, *g_host, at);
        }
    }
    say(std::format("summon: {} rows in {}, {} lines found in them", rows.size(), table.path,
                                    std::ranges::count_if(g_lines, [&rows](const xm::ManifestSummon& line) { return rows.contains(xm::lowered(line.row)); })));
    takeTable(std::move(names));
    return true;
}

// A game without a table of creatures: each line's name is the text of a localization key and its picture a texture by its
// path, both with the line's row in place of {}. False while the engine cannot be asked yet.
bool readPatterns(const xm::unreal::Reader& ue)
{
    if (!calls::worldSettled(ue))
        return false;
    const auto& table = *g_pictures.table;
    const xm::TextKey text = xm::textKey(table.name).value_or(xm::TextKey{}); // one, by the manifest's check
    std::vector<std::string> names(g_lines.size()), paths;
    std::vector<std::size_t> pictured;
    for (std::size_t line = 0; line < g_lines.size(); ++line) {
        const xm::ManifestSummon& summon = g_lines[line];
        if (summon.row.empty())
            continue;
        if (summon.title.empty()) {
            auto name = objects::keyedText(ue, *g_host, text.space, text.keyOf(summon.row));
            if (!name)
                return false; // the game paused or loading: all read again later
            names[line] = std::move(*name);
        }
        if (summon.picture == xm::ManifestSummon::kNoPicture)
            continue;
        paths.push_back(xm::unreal::assetPath(xm::replaced(table.picture, "{}", summon.picture.empty() ? summon.row : summon.picture)));
        pictured.push_back(line);
    }
    g_looks.resize(g_lines.size()); // read: not again
    if (!g_pictures.iconPath.empty()) {
        std::vector<std::vector<std::uint8_t>> softs = objects::softReferences(ue, *g_host, paths, false);
        for (std::size_t n = 0; n < std::min(softs.size(), pictured.size()); ++n)
            g_looks[pictured[n]].soft = std::move(softs[n]);
    }
    say(std::format("summon: {} names by key, of {} lines with a row", std::ranges::count_if(names, [](const std::string& name) { return !name.empty(); }),
                    pictured.size()));
    takeTable(std::move(names));
    return true;
}

// The textures of the first lines of `order` without theirs: asked of the engine together, taken as they come and kept from
// garbage collection. None is waited for: the holder's thread holds the player's values meanwhile.
void loadLooks(const xm::unreal::Reader& ue, const std::vector<std::size_t>& order)
{
    std::vector<Look*> next;
    std::vector<const void*> softs, asked;
    for (std::size_t n = 0; n < order.size() && next.size() < kLoadsAtOnce; ++n)
        if (Look& look = g_looks[order[n]]; !look.texture)
            next.push_back(&look), softs.push_back(look.soft.data());
    if (next.empty())
        return;
    const std::vector<std::uintptr_t> loaded = objects::loadedSoft(ue, *g_host, softs);
    for (std::size_t n = 0; n < next.size(); ++n)
        if (Look& look = *next[n]; loaded[n]) {
            look.texture = loaded[n];
            look.name = ue.nameOf(look.texture);
            calls::keep(ue, look.texture);
        } else if (look.looks++ % kAskEvery == 0) { // again: one that came while the page was closed may be freed since
            asked.push_back(softs[n]);
        }
    objects::askSoft(ue, *g_host, asked);
}

// One line's picture a step further, once asked (loadLooks): loaded again if freed, then its Direct3D texture handed to the
// menu once filled. True while it is still on its way.
bool advance(const xm::unreal::Reader& ue, std::size_t line)
{
    Look& look = g_looks[line];
    if (!look.texture)
        return look.looks < kLooksPerLoad; // else no picture for this one
    // Freed meanwhile despite the RootSet flag (Unreal 5 games do, the inventory saw it too): loaded again.
    if (!ue.itemOf(look.texture) || ue.nameOf(look.texture) != look.name) {
        look.texture = look.native = 0;
        look.looks = 0;
        look.tries = --look.reloads > 0 ? kTriesPerLoad : 0;
        return look.tries > 0;
    }
    const std::uintptr_t native = objects::nativeOf(*g_host, look.texture, g_pictures.iconPath);
    const unsigned long long now = GetTickCount64();
    if (!native)
        return --look.tries > 0; // the render thread has not made it yet
    if (native != look.native) {
        look.native = native; // found: filled a little later
        look.seen = now;
        return true;
    }
    if (now - look.seen < kFilledMs)
        return true;
    g_host->keep(reinterpret_cast<void*>(native));
    look.tries = 0;
    const std::lock_guard guard(g_tileLock);
    g_pictureOf.resize(g_lines.size());
    g_pictureOf[line] = native;
    return false;
}

// Whether the Summon page was filled lately: it is open.
bool pageOpen()
{
    const std::lock_guard guard(g_tileLock);
    return GetTickCount64() - g_pageAt < xm::modules::GridRefresh::kOpenMs;
}

// Whether the pictures have something to do: the table to read, or the open page's.
bool wantsLook()
{
    if (!g_looking)
        return false;
    {
        const std::lock_guard guard(g_tileLock);
        if (g_pictureLeft.empty()) // readTable's
            return true;
    }
    return pageOpen();
}

// The tiles' names, once, then, while the page is open, their pictures a few per pass, those on screen first: each
// texture followed down to its Direct3D texture, which the render thread makes a little after the load and fills after
// that.
void lookUp(const xm::unreal::Reader& ue)
{
    if ((g_looks.empty() && !(g_pictures.table->byPattern() ? readPatterns(ue) : readTable(ue))) || !pageOpen() || !calls::worldSettled(ue))
        return;
    std::vector<std::size_t> order; // the lines whose picture is still to come
    {
        const std::lock_guard guard(g_tileLock);
        std::vector<bool> left = g_pictureLeft;
        const auto take = [&](std::size_t line) {
            if (line < left.size() && left[line])
                order.push_back(line), left[line] = false;
        };
        std::ranges::for_each(g_shown, take);
        for (std::size_t line = 0; line < left.size(); ++line)
            take(line);
    }
    loadLooks(ue, order);
    for (const std::size_t line : order)
        if (!advance(ue, line)) {
            const std::lock_guard guard(g_tileLock);
            g_pictureLeft[line] = false;
        }
    const std::lock_guard guard(g_tileLock);
    if (std::ranges::find(g_pictureLeft, true) == g_pictureLeft.end()) {
        say(std::format("summon: {} pictures shown, of {} lines with a row", std::ranges::count_if(g_pictureOf, [](std::uintptr_t native) { return native != 0; }),
                                        std::ranges::count_if(g_looks, [](const Look& look) { return !look.soft.empty(); })));
        g_looking = false;
    }
}

void fill(PwPage* page, void*)
{
    std::vector<int> counts;
    std::vector<std::string> names;
    std::vector<std::uintptr_t> pictures;
    std::vector<std::size_t> shown = objects::shownTiles(*g_host, page);
    for (std::size_t line = 0, first = shown.empty() ? std::min(objects::kShownTiles, g_lines.size()) : 0; line < first; ++line)
        shown.push_back(line); // just opened: the first ones
    std::size_t left = 0;
    {
        const std::lock_guard guard(g_tileLock);
        counts = g_counts;
        names = g_names;
        pictures = g_pictureOf;
        g_shown = shown;
        g_pageAt = GetTickCount64();
        left = static_cast<std::size_t>(std::ranges::count_if(shown, [](std::size_t line) { return line < g_pictureLeft.size() && g_pictureLeft[line]; }));
    }
    int alive = 0;
    for (std::size_t i = 0; i < g_lines.size(); ++i) {
        const int made = i < counts.size() ? counts[i] : 0;
        alive += made;
        const std::string title = nameIn(names, i);
        g_host->tile(page, title.c_str(), g_lines[i].group.c_str(), xm::modules::tileCount(made).c_str(), "", false);
        if (i < pictures.size() && pictures[i])
            g_host->image(page, reinterpret_cast<void*>(pictures[i]));
    }
    g_host->decorate(page, "summon", xm::later("Creatures summoned: {}", alive).c_str());
    // While the pictures on screen load, a spinner says how far.
    if (left)
        g_host->loading(page, xm::later("Loading pictures {}/{}", shown.size() - left, shown.size()).c_str());
}

// A tile that could not be summoned: why in the log, and a banner.
void sayFailed(std::size_t line, const std::string& why)
{
    say(std::format("summon {}: {}", g_lines[line].path, why));
    g_host->notify(xm::trf("{} cannot be summoned", titleOf(line)).c_str());
}

// The creatures Remove killed, watched until gone or dead (logged), hit again meanwhile at their pace (each second, or
// every kDyingRetryMs for a game's own death), given up after kKillingMs or kDyingMs.
void watchDying(const xm::unreal::Reader& ue, unsigned long long now, std::uintptr_t pawn)
{
    std::erase_if(g_dying, [&](Dying& dying) {
        const bool gone = !objects::alive(ue, *g_host, dying.kept.object, dying.kept.index);
        if (gone || g_calls.dead(ue, dying.kept.object) == true) {
            say(std::format("summon: a creature removed is {} after {} s", gone ? "gone" : "dead",
                                            (now - dying.since) / 1000));
            return true;
        }
        if (now - dying.since > (g_calls.killsOnce ? kDyingMs : kKillingMs)) {
            say("summon: a creature removed is still alive");
            return true;
        }
        if (now - dying.hitAt >= (g_calls.killsOnce ? kDyingRetryMs : kHitMs)) { // whatever the ticks' pace
            if (g_calls.killsOnce)
                say("summon: a creature removed is still there: killed again");
            dying.hitAt = now;
            g_calls.kill(ue, dying.kept.object, pawn);
        }
        return false;
    });
}

// The next tile waiting, once the creatures of the last one have appeared: one tile at a time, so that what appears
// near the place asked is that tile's, and no definition is loaded while the game still loads the last ones (which
// waits for every load under way: three bosses asked for 3 s apart crashed the game once).
void next(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    forgetOnLoad(pawn); // first: a load meanwhile drops the steps waiting, made in the world gone
    const unsigned long long now = GetTickCount64();
    watchDying(ue, now, pawn);
    for (Later& later : std::exchange(g_later, {})) {
        if (g_steps[later.step].usesMade() && !ue.itemOf(later.made)) // what the step before made is gone (destroyed by the game), or none
            sayFailed(later.line, std::format("step {}: what the step before made is gone", later.step + 1));
        else if (now - later.since > kClaimMs)
            sayFailed(later.line, std::format("step {}: found nothing to call within {} s", later.step + 1, kClaimMs / 1000));
        else if (std::string failed = summonOne(ue, pawn, later.line, later.loaded, later.place, later.yaw, later.step, later.made, later.since); !failed.empty())
            sayFailed(later.line, failed);
    }
    claim(ue, pawn);
    // Not into a character just arrived (the ticker's tiles too): a call into a part still being set up may crash.
    if (!g_pending.empty() || !g_later.empty() || g_waiting.empty() || !objects::settled(*g_host, pawn))
        return;
    const auto [line, count] = g_waiting.front();
    g_waiting.pop_front();
    if (!g_madeReachesCreature)
        lookAtCharacters(ue); // those there before: not taken as summoned
    if (std::string failed = summon(ue, pawn, line, count); !failed.empty())
        sayFailed(line, failed);
    claim(ue, pawn);
}

void run(void*, const size_t* tiles, size_t count, int quantity)
{
    std::vector<std::size_t> lines(tiles, tiles + count);
    const int each = std::clamp(quantity, 1, xm::modules::kMostSummonedAtOnce);
    g_holder->run([lines, each](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (!objects::settled(*g_host, pawn)) {
            g_host->notify(xm::tr("The character has just arrived: try again in a few seconds"));
            return;
        }
        claim(ue, pawn); // a new character's reset done before queuing, not on the tiles just queued
        for (const std::size_t line : lines)
            g_waiting.emplace_back(line, each);
        next(ue, pawn);
    });
}

// One creature Remove takes: already gone (unsummoned), killed through the game (counted until dead, then dropped:
// kept), or else destroyed. True when it is no longer to be counted as is; false keeps it counted (dying, or neither
// killed nor destroyed: Remove may try again).
bool removeOne(const xm::unreal::Reader& ue, std::size_t line, Kept& kept, std::uintptr_t pawn)
{
    if (!objects::alive(ue, *g_host, kept.object, kept.index)) { // its name not read: freed, the address may hold another
        say(std::format("summon: a {} already gone", g_lines[line].shownTitle()));
        unsummon(ue, kept, pawn);
        return true;
    }
    const std::string what = ue.nameOf(kept.object);
    if (g_calls.kill && g_calls.kill(ue, kept.object, pawn)) {
        say(std::format("summon: {} killed through the game", what));
        if (!g_calls.dead) {
            unsummon(ue, kept, pawn);
            return true;
        }
        // Counted until dead (the count drops it then, and unsummons it), watched meanwhile (watchDying).
        kept.lived = true; // killed alive: dropped once dead even if never counted alive before
        g_dying.push_back({kept, GetTickCount64(), GetTickCount64()});
        return false;
    }
    const std::uintptr_t destroy = calls::findFunction(ue, ue.classOf(kept.object), "K2_DestroyActor");
    const bool destroyed = destroy && objects::callBare(ue, *g_host, kept.object, destroy).empty();
    say(std::format("summon: {} {}", what, destroyed ? "destroyed (not killed)" : "neither killed nor destroyed"));
    if (destroyed)
        unsummon(ue, kept, pawn);
    return destroyed;
}

// Takes `quantity` creatures of each tile away, the last summoned first: killed through the game's own death, which
// leaves the game's AI nothing pointing at them. Destroyed (K2_DestroyActor) only without a way to kill: a character
// destroyed in a fight crashed a game a few seconds later, its AI still targeting it.
void remove(void*, const size_t* tiles, size_t count, int quantity)
{
    std::vector<std::size_t> lines(tiles, tiles + count);
    const std::size_t most = static_cast<std::size_t>(std::max(quantity, 1));
    g_holder->run([lines, most](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        claim(ue, pawn); // the freed let go first: they would use up the quantity asked
        for (const std::size_t line : lines) {
            std::vector<Kept>& made = g_made[line];
            // The ones already being killed first (left alone): a second Remove takes others.
            const auto dying = [](const Kept& kept) { return std::ranges::any_of(g_dying, [&](const Dying& d) { return d.kept.object == kept.object; }); };
            const std::size_t beingKilled = static_cast<std::size_t>(std::ranges::count_if(made, dying));
            std::ranges::stable_partition(made, dying);
            const std::size_t taken = std::min(most, made.size() - beingKilled);
            say(std::format("summon: removing {} {}", taken, g_lines[line].shownTitle()));
            std::vector<Kept> left; // neither killed nor destroyed: still counted, Remove may try again
            for (std::size_t k = made.size() - taken; k < made.size(); ++k)
                if (!removeOne(ue, line, made[k], pawn))
                    left.push_back(made[k]);
            made.resize(made.size() - taken);
            made.insert(made.end(), left.begin(), left.end());
        }
        claim(ue, pawn);
    });
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestCall& summoner, const std::optional<xm::ManifestCall>& unsummon,
           const std::vector<xm::ManifestSummon>& lines, Calls calls, Pictures pictures)
{
    g_unsummon = unsummon;
    g_pictures = std::move(pictures);
    g_looking = g_pictures.table.has_value();
    g_holder = &holder;
    g_steps = stepsOf(summoner);
    g_madeReachesCreature = g_steps.size() > 1 && g_steps.back().target.starts_with("{made}/");
    g_lines = lines;
    g_calls = std::move(calls);
    g_made.resize(lines.size());
    xm::modules::addGrid(host, "Summon", "Summon", "summon", fill, run, remove);
    // Once a second while creatures are asked for or summoned (the new ones taken, the counts kept); every 100 ms while a
    // summoner's steps wait or pictures load (the page open).
    std::thread([] {
        for (;; Sleep(g_stepping || wantsLook() ? 100 : 1000))
            if ((g_tracked > 0 || wantsLook()) && !g_queued.exchange(true))
                g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                    // Not while creatures are awaited: a load waits for the game's own under way (see next()).
                    if (g_looking && g_pending.empty() && g_later.empty() && objects::settled(*g_host, pawn))
                        lookUp(ue);
                    // The creatures' steps and counts once a second, every pass only while a summoner's steps wait.
                    static unsigned long long lastNext = 0;
                    if (const unsigned long long now = GetTickCount64(); g_stepping || now - lastNext >= kCountsMs) {
                        lastNext = now;
                        next(ue, pawn);
                    }
                    g_stepping = !g_later.empty();
                    g_queued = false;
                });
    }).detach();
}

} // namespace summons
