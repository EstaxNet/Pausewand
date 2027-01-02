// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Super damage: every 100 ms, on the holder's thread, each character other than the player that lost health is killed, by
// the rule in unreal/enemies.hpp. What it applies to comes from the manifest's enemies line: where the characters keep
// their health (a GAS attribute, a float, a map's entry), who is an enemy (the hostiles line, or a list of names each
// keeps), and how one is killed (its health set to 0, or a game function, a mortal hit). A game that keeps no health in
// reflection has a library of its own say it, and kill (library.hpp).

#include "enemies.hpp"

#include "library.hpp"
#include "objects.hpp"
#include "one_request.hpp"

#include "core/i18n.hpp"
#include "unreal/calls.hpp"
#include "unreal/enemies.hpp"
#include "../common/module.hpp"
#include "../common/page_rows.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace enemies {
namespace {

using xm::modules::g_host;
using xm::modules::say;
xm::ManifestEnemies g_line;
std::optional<xm::ManifestCall> g_healthCall; // the line's health, when a library's function answers it
std::optional<xm::ManifestHostiles> g_hostiles;
Calls g_calls;
bool g_superDamage = false;
std::atomic<bool> g_superDamageOn = false; // the switch just turned on: what was seen before is forgotten
constexpr unsigned long long kNoSetLookMs = 10000; // a character found without a health object: looked at again after this
constexpr std::size_t kMostKnownCharacters = 4096; // the characters' health objects kept, at most
constexpr double kKillRangeCm = xm::modules::kKillRange * objects::kCmPerMetre;

// The holder's thread only.
struct State {
    std::uintptr_t baseClass = 0;                        // the attribute set's class
    std::unordered_map<std::uintptr_t, bool> derives;    // per class met in the walk under way: whether it derives from it
    std::vector<std::uintptr_t> sets;                    // the characters' attribute sets, but the player's: the last walk's
    std::vector<std::uintptr_t> walking;                 // the walk under way's
    std::size_t walkAt = 0;                              // where it goes on, + 1; 0: none under way
    std::unordered_map<std::uintptr_t, float> previous; // health at the last look, of the sets listed now
    // The sets just hit to death, while they still live: a game may ignore a hit that comes while the character takes
    // the last one (the player's), so they are hit again, every 300 ms for 3 s at most.
    struct Dying {
        std::chrono::steady_clock::time_point since, last;
    };
    std::unordered_map<std::uintptr_t, Dying> dying;
    std::uintptr_t pawn = 0; // the player's character at the last look: another one is another world
    std::chrono::steady_clock::time_point setsRead, baseTried;
};

// Work per look on the object table: it is walked in slices, so that the thread holding the values and running the
// menu's requests is never held up (a whole walk took up to 2.3 s on a game, every switch waiting as long).
constexpr auto kWalkBudget = std::chrono::milliseconds(20);
constexpr auto kSetsEvery = std::chrono::seconds(2); // a new walk at most this often
State g_state;

float readNumber(std::uintptr_t address)
{
    float value = 0;
    g_host->read(address, &value, sizeof(value));
    return value;
}

// Where a set keeps its health: a GAS attribute (its current value at kAttributeCurrentValue), or a float (a field, a
// map's entry); or what a library answered just before.
struct Health {
    std::uintptr_t at = 0;
    bool attribute = false;
    std::optional<float> answered;

    float value() const { return answered ? *answered : readNumber(at + (attribute ? xm::unreal::kAttributeCurrentValue : 0)); }
    // An attribute's current value, and its base with it: the game recomputes the current one from the base.
    void zero() const
    {
        constexpr float kNone = 0.0f;
        if (attribute)
            g_host->write(at + xm::unreal::kAttributeBaseValue, &kNone, sizeof(kNone));
        g_host->write(at + (attribute ? xm::unreal::kAttributeCurrentValue : 0), &kNone, sizeof(kNone));
    }
};

// Each set's health, none where it has not got any; the ones a library answers asked together.
std::vector<std::optional<Health>> healthsOf(const xm::unreal::Reader& ue, const std::vector<std::uintptr_t>& sets)
{
    std::vector<std::optional<Health>> healths(sets.size());
    if (g_healthCall) {
        std::vector<library::Question> questions;
        for (const std::uintptr_t set : sets)
            questions.push_back({&*g_healthCall, set});
        const auto answers = library::numbers(ue, g_calls, g_state.pawn, questions);
        for (std::size_t i = 0; i < answers.size(); ++i)
            if (answers[i])
                healths[i] = Health{.answered = answers[i]};
        return healths;
    }
    for (std::size_t i = 0; i < sets.size(); ++i) {
        const auto at = ue.itemOf(sets[i]) ? objects::fieldAt(ue, *g_host, sets[i], g_line.health) : std::nullopt; // freed since it was listed
        // A float, or an attribute (its current value a float): another kind would be read and zeroed wrongly.
        if (at && (at->field.type == "StructProperty" || at->field.type == "FloatProperty"))
            healths[i] = Health{at->address, at->field.type == "StructProperty", {}};
    }
    return healths;
}

std::optional<Health> healthOf(const xm::unreal::Reader& ue, std::uintptr_t set)
{
    return healthsOf(ue, {set}).front();
}

// The character a health object belongs to: its owner (an attribute set, a stats component), or the object itself when
// the enemies line names the characters' own class (their health kept on them: "+0x230>+0x5C").
// Asked of each object rather than once of the line's class by its name: two classes may share a name.
std::uintptr_t characterOf(const xm::unreal::Reader& ue, std::uintptr_t set)
{
    return ue.isA(set, "Pawn") ? set : ue.outerOf(set);
}

// Kills the character a set belongs to: the line's kill function called on it (a hit the game takes as mortal, its own
// death following), else its health set to 0 (the game runs the death of a character without health). False if neither
// could be done.
bool die(const xm::unreal::Reader& ue, std::uintptr_t set, const Health& health, std::uintptr_t pawn)
{
    if (g_line.kill.empty()) {
        health.zero();
        return true;
    }
    const std::uintptr_t character = characterOf(ue, set);
    const xm::ManifestCall& first = g_line.kill.front();
    if (!first.objectClass.empty())
        return library::run(ue, g_calls, pawn, g_line.kill, character);
    const std::uintptr_t function = character ? calls::findFunction(ue, ue.classOf(character), first.function) : 0;
    if (!function)
        return false;
    std::vector<std::string> args;
    for (const std::string& word : first.args)
        args.push_back(g_calls.argument(ue, word, pawn));
    std::vector<std::uint8_t> params;
    return objects::callFilled(ue, *g_host, character, function, args, params).empty();
}

// The objects the hostiles line's function gives (its return value or out array): the player's enemies; none if it cannot
// be asked. "{range}" among its arguments: how far to look.
std::optional<std::unordered_set<std::uintptr_t>> hostileObjects(const xm::unreal::Reader& ue, std::uintptr_t pawn, double rangeCm = kKillRangeCm)
{
    std::unordered_set<std::uintptr_t> out;
    const std::uintptr_t object = g_calls.object(ue, g_hostiles->objectClass, pawn);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), g_hostiles->function) : 0;
    if (!function) {
        static bool told = false; // asked every second by the Overlay page
        if (!std::exchange(told, true))
            say(std::format("kill nearby enemies: no {}.{}", g_hostiles->objectClass, g_hostiles->function));
        return std::nullopt;
    }
    std::vector<std::string> args;
    for (const std::string& word : g_hostiles->args) {
        args.push_back(word == "{range}" ? std::format("{:.0f}", rangeCm) : g_calls.argument(ue, word, pawn));
        // An object of the character's it lacks (a main menu's stand-in pawn has no AI stub): it has no enemies, and
        // the game's search without it took 4 s each time, holding the Overlay page and the game's menu clicks.
        if (word.starts_with('{') && args.back() == "-")
            return out;
    }
    std::vector<std::uint8_t> params;
    if (!objects::callFilled(ue, *g_host, object, function, args, params).empty())
        return std::nullopt;
    for (const auto& field : ue.fields(function)) {
        const auto array = field.type == "ArrayProperty" && (field.flags & (xm::unreal::kOutParm | xm::unreal::kReturnParm))
                               ? calls::arrayIn(params, field.offset)
                               : std::nullopt;
        for (std::int32_t i = 0; array && i < array->count && i < 4096; ++i) {
            std::uintptr_t each = 0;
            if (g_host->read(array->data + 8 * static_cast<std::uintptr_t>(i), &each, 8) && each)
                out.insert(each);
        }
    }
    return out;
}

// Whether the game counts a character as the player's enemy, by the hostiles line's function asked of it ("= value"):
// its answer kept 10 s, a "no" 2 s only (each call waits for the game thread, and the Overlay page asks every second; a
// character just made has no faction yet).
bool askedHostile(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::uintptr_t character)
{
    constexpr auto kYesKept = std::chrono::seconds(10), kNoKept = std::chrono::seconds(2);
    static std::unordered_map<std::uintptr_t, std::pair<bool, std::chrono::steady_clock::time_point>> known;
    const auto now = std::chrono::steady_clock::now();
    if (const auto it = known.find(character);
        it != known.end() && now - it->second.second < (it->second.first ? kYesKept : kNoKept))
        return it->second.first;
    if (known.size() > 4096)
        known.clear();
    bool hostile = false;
    const std::uintptr_t object = g_calls.object(ue, g_hostiles->objectClass, pawn);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), g_hostiles->function) : 0;
    const std::uintptr_t asked =
        g_hostiles->fromCharacter == "-" ? character : objects::follow(ue, *g_host, character, std::string_view(g_hostiles->fromCharacter));
    if (function && asked) {
        std::vector<std::string> args;
        for (const std::string& word : g_hostiles->args)
            args.push_back(word == "{character}" ? std::format("{:X}", asked) : g_calls.argument(ue, word, pawn));
        std::vector<std::uint8_t> params;
        const std::string failed = objects::callFilled(ue, *g_host, object, function, args, params);
        if (!failed.empty() && !known.contains(character))
            say(std::format("hostiles: {} not asked: {}", ue.nameOf(character), failed));
        if (failed.empty())
            if (const auto answer = objects::returned(ue, function, params); !answer.empty() && answer.size() <= sizeof(std::int64_t)) {
                std::int64_t value = 0, wanted = 0;
                std::memcpy(&value, answer.data(), answer.size());
                std::from_chars(g_hostiles->equals.data(), g_hostiles->equals.data() + g_hostiles->equals.size(), wanted);
                hostile = value == wanted;
            }
    }
    if (!known.contains(character)) // once per character: what the game answered, to check a hostiles line
        say(std::format("hostiles: {} {} ({})", ue.nameOf(character), hostile ? "enemy" : "not an enemy",
                                        !function ? "no function" : !asked ? "no object" : "asked"));
    known[character] = {hostile, now};
    return hostile;
}

// The characters' sets, again every 2 s: a slice of the object table walked per call, the whole of it if `whole`.
void listSets(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool whole, std::chrono::steady_clock::time_point now)
{
    State& s = g_state;
    // The characters' sets: every object whose class derives from the set's (classes compared by address, each class's
    // answer kept for the walk; a game loads new characters' classes as it goes), the walk in slices unless `whole`.
    if (!s.walkAt && (s.setsRead == std::chrono::steady_clock::time_point{} || now - s.setsRead > kSetsEvery)) {
        // The set's class, again when it is gone or another object took its address (a blueprint class reloaded).
        if (s.baseClass && (!ue.itemOf(s.baseClass) || ue.nameOf(s.baseClass) != g_line.setClass))
            s.baseClass = 0, s.baseTried = {};
        if (!s.baseClass && now - s.baseTried > std::chrono::seconds(10)) { // not loaded yet: looked for again later
            s.baseTried = now;
            s.baseClass = ue.findClass(g_line.setClass);
        }
        s.walking.clear();
        s.derives.clear();
        s.walkAt = s.baseClass ? 1 : 0;
    }
    if (s.walkAt) {
        const auto deadline = now + kWalkBudget;
        std::size_t i = s.walkAt - 1;
        const std::size_t count = ue.objectCount(); // of now: an object made during the walk is the next one's
        for (; i < count; ++i) {
            if (!whole && (i & 1023) == 0 && std::chrono::steady_clock::now() >= deadline)
                break;
            const std::uintptr_t object = ue.object(i);
            const std::uintptr_t type = object ? ue.classOf(object) : 0;
            if (!type)
                continue;
            auto [known, added] = s.derives.try_emplace(type, false);
            if (added) // a second class of that name too
                known->second = ue.firstOfChain(type, [&](std::uintptr_t c) { return c == s.baseClass || ue.nameOf(c) == g_line.setClass; }) != 0;
            // Not a template: an object named Default__, or a part of one (its outer a default object).
            if (known->second && characterOf(ue, object) != pawn && !objects::isDefault(ue, object) &&
                !objects::isDefault(ue, ue.outerOf(object)))
                s.walking.push_back(object);
        }
        if (i < count) {
            s.walkAt = i + 1;
        } else {
            s.walkAt = 0;
            s.setsRead = now;
            s.sets.swap(s.walking);
            // A set gone takes its health with it: a new one made at its address starts afresh.
            const std::unordered_set<std::uintptr_t> listed(s.sets.begin(), s.sets.end());
            std::erase_if(s.previous, [&listed](const auto& entry) { return !listed.contains(entry.first); });
            std::erase_if(s.dying, [&listed](const auto& entry) { return !listed.contains(entry.first); });
        }
    }
}

// `hits`: the hits seen since the last look kill (super damage); without, the sets are only listed (Kill nearby: what a
// character lost since a look long ago is not the player's doing).
void look(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool whole = false, bool hits = true)
{
    State& s = g_state;
    const auto now = std::chrono::steady_clock::now();
    // The switch turned on again: what characters lost while it was off is not its doing. (Not by the time between two
    // looks: a game whose object table takes a second to walk had every look forget the last, and no hit was seen.)
    if (g_superDamageOn.exchange(false)) {
        s.previous.clear();
        s.dying.clear();
    }
    // Another character (a load): the sets listed and their health belong to the world gone; an object made since at a
    // freed set's address must not be compared with what was there.
    if (std::exchange(s.pawn, pawn) != pawn) {
        s.previous.clear();
        s.dying.clear();
        s.sets.clear();
        s.walkAt = 0;
        s.setsRead = {};
    }
    listSets(ue, pawn, whole, now);
    if (!hits)
        return;
    std::erase_if(s.sets, [&ue](std::uintptr_t set) { return !ue.itemOf(set); }); // freed since the walk
    const auto healths = healthsOf(ue, s.sets);
    for (std::size_t i = 0; i < s.sets.size(); ++i) {
        const std::uintptr_t set = s.sets[i];
        const auto& health = healths[i];
        if (!health)
            continue;
        const float current = health->value();
        const auto last = s.previous.find(set);
        const float before = last != s.previous.end() ? last->second : current; // read before it is replaced
        s.previous[set] = current;
        if (const auto hit = s.dying.find(set); hit != s.dying.end()) {
            if (current <= 0 || now - hit->second.since > std::chrono::seconds(3)) {
                say(std::format("super damage: {} {}", ue.nameOf(characterOf(ue, set)), current <= 0 ? "dead" : "still alive after 3 s"));
                s.dying.erase(hit);
            } else if (now - hit->second.last >= std::chrono::milliseconds(300)) {
                hit->second.last = now;
                die(ue, set, *health, pawn);
            }
        } else if (xm::unreal::killedByHit(before, current) && die(ue, set, *health, pawn)) {
            s.dying[set] = {now, now};
            say(std::format("super damage: {} hit to death ({} health left)", ue.nameOf(characterOf(ue, set)), current));
        }
    }
}

// "Kill nearby enemies", on the holder's thread: the enemies within kKillRangeCm die. Enemies: those the game lists (the
// hostiles line), else those whose list of names holds the line's tag; neither: no one.
void killNearby(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    g_state.setsRead = {}; // the characters of now, the walk made whole, from its start
    g_state.walkAt = 0;
    look(ue, pawn, true, false);
    const auto here = objects::placeOf(ue, *g_host, pawn);
    const auto hostile = listed(ue, pawn);
    const auto isEnemy = [&](std::uintptr_t set) {
        if (g_hostiles && !g_hostiles->equals.empty())
            return askedHostile(ue, pawn, characterOf(ue, set));
        if (g_hostiles)
            return hostile.contains(objects::follow(ue, *g_host, characterOf(ue, set), std::string_view(g_hostiles->fromCharacter)));
        const std::uintptr_t names = g_line.tag.empty() ? 0 : objects::fieldAddress(ue, *g_host, set, g_line.tagPath);
        return names && objects::namesHold(ue, *g_host, names, g_line.tag);
    };
    int killed = 0;
    std::string names;
    for (const std::uintptr_t set : here ? g_state.sets : std::vector<std::uintptr_t>{}) {
        if (!ue.itemOf(set))
            continue;
        const auto health = healthOf(ue, set);
        const auto there = objects::placeOf(ue, *g_host, characterOf(ue, set));
        if (!health || !there || !isEnemy(set))
            continue;
        if (objects::within(*here, *there, kKillRangeCm) && health->value() > 0 && die(ue, set, *health, pawn)) {
            ++killed;
            names += " " + ue.nameOf(characterOf(ue, set));
        }
    }
    say(std::format("kill nearby enemies: {}{}", killed, names));
    g_host->notify(xm::trf("Characters killed nearby: {}", killed).c_str());
}

} // namespace

// The attribute set a character owns, kept once found: finding it walks the object table (seconds on a game of many
// objects, at each count of the summoned creatures). Checked at each use: still there, still that character's.
// One without a set is looked for again 10 s later only, not at each count.
std::uintptr_t setOwnedBy(const xm::unreal::Reader& ue, std::uintptr_t character)
{
    struct Known {
        std::uintptr_t set = 0;
        unsigned long long lookedAt = 0;
    };
    static std::unordered_map<std::uintptr_t, Known> known; // the holder's thread only
    if (g_line.setClass.empty() || !character)
        return 0;
    if (ue.isA(character, g_line.setClass)) // the line names the characters' own class: their health kept on them
        return character;
    const unsigned long long now = GetTickCount64();
    if (const auto found = known.find(character); found != known.end()) {
        if (found->second.set && ue.itemOf(found->second.set) && characterOf(ue, found->second.set) == character)
            return found->second.set;
        if (!found->second.set && now - found->second.lookedAt < kNoSetLookMs)
            return 0;
    }
    if (known.size() > kMostKnownCharacters) // characters come and go: what was kept for the gone ones is dropped now and then
        known.clear();
    return (known[character] = {ue.ownedBy(character, g_line.setClass), now}).set;
}

// A character's set and where its health is; none when either is missing.
std::optional<std::pair<std::uintptr_t, Health>> healthOfCharacter(const xm::unreal::Reader& ue, std::uintptr_t character)
{
    const std::uintptr_t set = setOwnedBy(ue, character);
    const auto health = set ? healthOf(ue, set) : std::nullopt;
    return health ? std::optional(std::pair{set, *health}) : std::nullopt;
}

bool kill(const xm::unreal::Reader& ue, std::uintptr_t character, std::uintptr_t pawn)
{
    const auto found = healthOfCharacter(ue, character);
    return found && die(ue, found->first, found->second, pawn);
}

bool knows(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!g_healthCall)
        return true;
    const auto health = healthOf(ue, pawn);
    return health && health->value() > 0;
}

std::optional<bool> dead(const xm::unreal::Reader& ue, std::uintptr_t character)
{
    const auto found = healthOfCharacter(ue, character);
    return found ? std::optional<bool>(found->second.value() <= 0) : std::nullopt;
}

std::function<bool(std::uintptr_t)> hostileTest(const xm::unreal::Reader& ue, std::uintptr_t pawn, double rangeCm)
{
    if (!g_hostiles)
        return [](std::uintptr_t) { return false; };
    if (!g_hostiles->equals.empty())
        return [&ue, pawn](std::uintptr_t character) { return askedHostile(ue, pawn, character); };
    auto found = hostileObjects(ue, pawn, rangeCm);
    if (!found)
        return nullptr;
    return [&ue, hostile = std::move(*found)](std::uintptr_t character) {
        return hostile.contains(objects::follow(ue, *g_host, character, std::string_view(g_hostiles->fromCharacter)));
    };
}

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEnemies& line, std::optional<xm::ManifestHostiles> hostiles,
           Calls calls, PwPage* page)
{
    g_line = line;
    g_healthCall = xm::libraryCall(line.health);
    g_hostiles = std::move(hostiles);
    g_calls = std::move(calls);
    static xm::unreal::Holder* s_holder = &holder;
    if (!line.listOnly) {
        host->toggle(page, "Super damage", &g_superDamage);
        host->describe(page, xm::modules::describedOr("Super damage", "Other characters die from the first hit."));
        // Within 40 m, on demand: every enemy still alive there (the game's own list of the player's enemies, or the
        // line's tag) dies through the game. Without either it would kill no one (townsfolk and quest characters stay
        // alive): not offered then.
        if (g_hostiles || !line.tag.empty()) {
            host->action(page, "Kill nearby enemies", [](void*) { s_holder->run(killNearby); }, nullptr);
            host->describe(page, xm::modules::describedOr("Kill nearby enemies", xm::modules::kKillNearbyLine));
        }
    }
    // One look waiting at most, ten times a second while a switch is on; the holder runs it with the character of now.
    std::thread([&holder] {
        static OneRequest request;
        for (bool wasOn = false;; Sleep(100)) {
            const bool on = std::atomic_ref(g_superDamage).load();
            if (on && !std::exchange(wasOn, true))
                g_superDamageOn = true;
            wasOn = on;
            if (!on || !request.ask())
                continue;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                static unsigned long long told = 0; // a slow look said once a minute at most
                const unsigned long long started = GetTickCount64();
                look(ue, pawn);
                if (const unsigned long long took = GetTickCount64() - started; took > 1000 && started - told > 60000) {
                    told = started;
                    say(std::format("super damage: a look took {} ms", took));
                }
                request.done();
            });
        }
    }).detach();
}

std::unordered_set<std::uintptr_t> listed(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!g_hostiles || !g_hostiles->equals.empty())
        return {};
    return hostileObjects(ue, pawn).value_or(std::unordered_set<std::uintptr_t>{});
}

} // namespace enemies
