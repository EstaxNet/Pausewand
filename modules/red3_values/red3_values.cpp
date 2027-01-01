// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for REDengine 3 games: the Player and World pages from a manifest whose lines are the game's own
// console commands (red3/console, red3/manifest). The counterpart of unreal_values and cry_values.

#include "first_person.hpp"
#include "world_map.hpp"
#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "core/path_text.hpp"
#include "core/read_number.hpp"
#include "pack/pack.hpp"
#include "red3/bindings.hpp"
#include "red3/console.hpp"
#include "red3/files.hpp"
#include "red3/manifest.hpp"
#include "red3/objects.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/auto_loot.hpp"
#include "../common/factor_choice.hpp"
#include "../common/sections.hpp"
#include "../common/start_patches.hpp"
#include "../common/title_state.hpp"
#include "../common/free_camera.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/item_details.hpp"
#include "../common/given_choice.hpp"
#include "../common/grid_refresh.hpp"
#include "../common/held_value.hpp"
#include "../common/module.hpp"
#include "../common/overlay.hpp"
#include "../common/pictures.hpp"
#include "../common/positions.hpp"
#include "../common/page_rows.hpp"

#include <pausewand.h>
#include <windows.h>
#include <shlobj.h>
#pragma comment(lib, "shell32.lib") // SHGetKnownFolderPath: the player's Documents folder
#pragma comment(lib, "ole32.lib")   // CoTaskMemFree

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using xm::modules::g_host;
using xm::modules::say;
using xm::modules::g_work;
using xm::modules::later;
using xm::modules::describedOr;
const xm::red3::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

// A call's or a switch's explanation when its manifest has none.
using xm::modules::kThroughConsole;

// ---- Commands: run by the worker (red3::run waits for the engine's next tick), never from the menu's thread.

constexpr int kCommandWaitMs = 3000; // the engine ticks many times a second; paused for longer, the command is dropped

// A command run for an action; its outcome said on screen (sayOutcome).
void runCommand(const std::string& command, const std::string& what, const std::string& done)
{
    later([command, what, done] {
        std::string out;
        const bool worked = xm::red3::run(xm::red3::commands(command), out, kCommandWaitMs); // "a(); b()": one after the other, one frame
        if (!worked)
            say(std::format("{}: {} refused{}", what, command, out.empty() ? "" : ": " + out));
        xm::modules::sayOutcome(g_host, what, done, worked);
    });
}

// ---- Choices given through a command (the speed line, factor lines), again after a load (the engine stalled for it,
// applyToggles).

using xm::modules::GivenChoice;

// `own`, the game's own option, is given back by the native call instead when there is one (the command if that fails: a
// game left slowed is worse).
void giveChoice(GivenChoice& given, float chosen, float own, const std::string& command, const std::string& label,
                const xm::red3::NativeCall& ownCall = {})
{
    std::string out;
    const bool taken = given.give(chosen, own, [&] {
        const bool native = chosen == own && !ownCall.method.empty() &&
                            xm::red3::objects::callNativeNamed(ownCall.method, ownCall.name, out);
        return native || xm::red3::run(xm::red3::commands(command), out, kCommandWaitMs);
    });
    if (!taken)
        say(std::format("{}: {} refused{}", label, command, out.empty() ? "" : ": " + out));
}

// ---- The game's speed (the manifest's speed line): the same choice, texts and values as other engines' World page.

float g_speed = xm::modules::kSpeedNormal; // the menu's (read through atomic_ref), kept between sessions
GivenChoice g_speedGiven;                  // the worker's

void applySpeed()
{
    const float speed = xm::modules::speedWanted(g_host, g_speed);
    if (g_manifest->speed.empty())
        return;
    giveChoice(g_speedGiven, speed, xm::modules::kSpeedNormal,
               xm::syntax::fill(g_manifest->speed, {{"speed", xm::modules::speedValue(speed)}}), "Game speed", g_manifest->speedOwn);
}

// ---- Factor lines: a choice of factors, each running the line's command with its value (the base times it).

struct FactorState {
    GivenChoice given;             // the worker's
    xm::modules::FactorChoice row; // the factor chosen, kept between sessions
};
std::unique_ptr<FactorState[]> g_factors; // one per factor line, made before the worker starts

void applyFactors()
{
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i) {
        const xm::red3::FactorLine& line = g_manifest->factorLines[i];
        FactorState& state = g_factors[i];
        const float factor = state.row.factor();
        giveChoice(state.given, factor, xm::modules::kOwnFactor, xm::red3::factorCommand(line, factor), line.label);
    }
}

// The rows of the factor lines of one page.
void addFactors(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i) {
        const xm::red3::FactorLine& line = g_manifest->factorLines[i];
        if (line.world != world)
            continue;
        g_factors[i].row.add(host, page, line.label, line.factors);
        host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

// After a load the game holds its own again: every choice away from it is given again at the next pass.
void giveChoicesAgain()
{
    g_speedGiven.again();
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i)
        g_factors[i].given.again();
}

// ---- Switches: the host flips each bool; the worker runs the line's command when one differs from what it last gave.

struct Toggle {
    const xm::red3::Line* line;
    PwPage* page;          // the page it is on: a game's own on/off command touches what its page's switches set
    bool shown = false;    // the menu's: written by the menu's thread (read through atomic_ref)
    std::optional<bool> given; // what the game was last given, none yet (worker only)
    bool failing = false;  // its last command failed: said once, tried again (worker only)
    // From then, the game's own state is read again (state=), or the switch's given again (+again) (worker only).
    std::chrono::steady_clock::time_point look;
};
std::vector<std::unique_ptr<Toggle>> g_toggles;

// The menu gives back each switch's state from the last session once the modules have started. A line that sets the
// game's state ({on}, or an on and an off command) is given it at once, off too: the game then holds what the menu shows.
// One of the game's own on/off commands flips what the save holds: run only when the player switches it, never to match
// the menu's memory (it would undo a save that has it already). So for a while after the start, such a switch only
// follows what the menu says.
constexpr auto kSettingsSettle = std::chrono::seconds(5);
const auto g_started = std::chrono::steady_clock::now();

bool pureToggle(const Toggle& toggle)
{
    return !xm::red3::setsState(toggle.line->command);
}

// After a load (the engine stalled for it), the save holds its own state. Once the game has run for a while again (the
// first ticks may still be the loading screen's, before the save's facts are back), the switches that set a state give
// it to the game again, on or off: the menu's switch is what the game holds (a stall is also a save or the game paused:
// given again then too, which changes nothing).
// Given at each of these after the stall: a loading screen that kept ticking a while is past by the second.
constexpr std::array<std::chrono::seconds, 2> kAfterStall{std::chrono::seconds(3), std::chrono::seconds(10)};

// Runs a switch's command for that state: its commands separated by "; " one after the other, in the same frame
// ("removefact('x'); addfact('x')": a fact set once, not added again at each giving). False, `out` saying why.
bool runToggle(const Toggle& toggle, bool on, std::string& command, std::string& out)
{
    command = xm::red3::toggleCommand(toggle.line->command, on);
    return xm::red3::run(xm::red3::commands(command), out, kCommandWaitMs);
}

// The switches that set the game's state (all, or a page's) give it again at the next pass; how many. Their failing is
// kept: a command still refused is not said again each time.
int giveAgain(const PwPage* page = nullptr)
{
    int given = 0;
    for (const auto& toggle : g_toggles)
        if (!pureToggle(*toggle) && (!page || toggle->page == page)) {
            toggle->given.reset();
            ++given;
        }
    return given;
}

// state=, +again: a load, or the game itself, changes what the switch set; a command may take a moment.
constexpr auto kStateEvery = std::chrono::seconds(5);

bool objectsReady();

// Whether the game already is in the state the menu shows for a state= switch: its on/off command, run then, would undo it.
// True too while it cannot be known, said when the player has just switched it: read again until it can.
bool stateHeld(const Toggle& toggle, bool on)
{
    const auto held = objectsReady() ? xm::red3::objects::value(toggle.line->state, g_manifest->items) : std::nullopt;
    if (!held && toggle.given != on) {
        say(std::format("{}: {} could not be read, nothing sent yet", toggle.line->label, toggle.line->state));
        xm::modules::sayRefused(g_host, toggle.line->label);
    }
    return !held || ((*held & toggle.line->mask) != 0) == on;
}

void applyToggles()
{
    const auto now = std::chrono::steady_clock::now();
    const bool settling = now - g_started < kSettingsSettle;
    static unsigned stalls = 0;
    static std::optional<std::chrono::steady_clock::time_point> stalledAt;
    static std::size_t givings = 0; // of kAfterStall, done since the last stall
    if (const unsigned count = xm::red3::stalls(); count != stalls) {
        stalls = count;
        stalledAt = now; // counted again from the last stall
        givings = 0;
    }
    if (stalledAt && givings < kAfterStall.size() && now - *stalledAt >= kAfterStall[givings]) {
        ++givings;
        giveChoicesAgain(); // the game's speed and the factor lines too: a load gives back the game's own
        if (const int given = giveAgain(); given && givings == 1) // said once per stall, in the log file only
            say(std::format("the engine stalled (a load, a save or a pause): the switches give the game their state again ({})", given));
    }
    for (const auto& toggle : g_toggles) {
        const bool on = std::atomic_ref<bool>(toggle->shown).load();
        // A game's own on/off command follows what the menu shows until the player switches it: never run to match it.
        if (pureToggle(*toggle) && (settling || !toggle->given))
            toggle->given = on;
        if (settling) // the menu's own state not given back yet: nothing is sent before it is
            continue;
        if (!toggle->line->state.empty()) {
            if (toggle->given == on && now < toggle->look)
                continue;
            toggle->look = now + kStateEvery;
            if (stateHeld(*toggle, on))
                toggle->given = on;
            else
                toggle->given.reset();
        }
        if (toggle->line->again && on && now >= toggle->look) {
            toggle->look = now + kStateEvery;
            toggle->given.reset();
        }
        if (toggle->given == on) { // matches what the game was last given: a later refusal is said again
            toggle->failing = false;
            continue;
        }
        std::string command, out;
        if (runToggle(*toggle, on, command, out)) {
            toggle->given = on;
            toggle->failing = false;
            // A game's own on/off command may also change what another switch of its page sets (its god mode takes the
            // infinite stamina away with it): those switches give the game their state again.
            if (pureToggle(*toggle))
                giveAgain(toggle->page);
        } else if (!toggle->failing) { // tried again at the next pass (the game paused, or loading), said once
            toggle->failing = true;
            say(std::format("{}: {} refused{}", toggle->line->label, command, out.empty() ? "" : ": " + out));
        }
    }
}

// ---- Shown values: the show lines, read from the game's objects by the worker once a second

constexpr auto kObjectsRetry = std::chrono::seconds(30);

// The game's objects found (objects::install): tried again 30 s after a failure, each try seconds of reading the
// executable, said once. The worker's, for the shown values, the Inventory page and the positions alike.
std::atomic<bool> g_objectsFound{false}; // objectsReady said so once: the overlay's threads may read them

bool objectsReady()
{
    static std::chrono::steady_clock::time_point nextTry;
    static bool said = false;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextTry)
        return false;
    if (const std::string missing = xm::red3::objects::install(g_manifest->root); !missing.empty()) {
        nextTry = now + kObjectsRetry;
        if (!std::exchange(said, true))
            say("the game's objects are not read: " + missing);
        return false;
    }
    g_objectsFound = true;
    return true;
}

xm::modules::ShownValues g_shown;

void readShown()
{
    const xm::red3::Manifest& manifest = *g_manifest;
    if (manifest.shows.empty() || !g_shown.due() || !objectsReady())
        return;
    g_shown.read(manifest.shows, [&](const xm::red3::Line& show) {
        const std::optional<long long> value = xm::red3::objects::value(show.command, manifest.items);
        return value ? std::to_string(*value) : std::string();
    });
}

void readCarried();     // the Inventory page's, below
bool g_freeCamera = false; // the menu's switch (read through atomic_ref)
void applyFreeCamera(); // the free camera's, below
void applyHeldFlags();  // the hold lines', below
void applyMultipliers(); // the multiplier lines', below
void applyHeldEaches();  // the holdeach lines', below
void applyCallEaches();  // the holdeach lines' with methods, below
bool g_saveIn = false; // the title line last said a save is in, or there is none to ask (the worker's)
xm::modules::TitleState g_title; // the title screen (the title line) told to the menu, for its logo (the worker's)

// A flag of the game's object: a native getter's ("IsActive()", the member it reads) or a bool property's path; nothing
// if it cannot be read. `seen` receives, for a class condition, the class there or why there is none (for the log).
std::optional<bool> flagOf(const std::string& line, std::string* seen = nullptr)
{
    if (const std::size_t equal = line.find('='); equal != std::string::npos) { // "Getter().Getter()=Class": that class there
        std::string why;
        const std::optional<std::string> found = xm::red3::objects::classThrough(line.substr(0, equal), seen ? &why : nullptr);
        if (seen)
            *seen = found && !found->empty() ? *found : why;
        std::string wanted = line.substr(equal + 1);
        const bool prefix = wanted.ends_with('*'); // "CR4CommonMainMenu*": the name's beginning
        if (prefix)
            wanted.pop_back();
        return found ? std::optional<bool>(prefix ? found->starts_with(wanted) : *found == wanted) : std::nullopt;
    }
    return line.ends_with("()") ? xm::red3::objects::nativeFlag(line.substr(0, line.size() - 2)) : xm::red3::objects::flag(line);
}

// Whether the game is at its title screen: every condition of the title line true ("!" negates one); nothing while one
// cannot be read.
std::optional<bool> atTitle()
{
    static std::string told; // the conditions' values last said in the log: said again when one changes
    std::string values;
    std::optional<bool> all = true;
    for (const std::string& condition : g_manifest->titleConditions) {
        const bool negated = condition.starts_with('!');
        const std::string bare = negated ? condition.substr(1) : condition;
        std::string seen; // a class condition's class there, or why none
        const std::optional<bool> value = flagOf(bare, &seen);
        values += std::format(" {}: {}", bare, value ? (*value ? "true" : "false") : "unread");
        if (bare.find('=') != std::string::npos) // what was there, when it was not
            values += " (" + seen + ")";
        if (!value)
            all = std::nullopt;
        else if (all)
            all = *all && *value != negated;
    }
    if (values != told)
        say("title:" + (told = values));
    return all;
}

constexpr auto kPass = std::chrono::milliseconds(250); // the worker's, without a job sooner

void work()
{
    for (;;) {
        g_work.runNext(kPass);
        applyToggles();
        applySpeed();
        applyFactors();
        readShown();
        readCarried();
        applyFreeCamera();
        applyHeldFlags();
        applyMultipliers();
        applyHeldEaches();
        applyCallEaches();
        if (g_manifest->eyes && g_objectsFound)
            firstperson::pass(std::atomic_ref(g_freeCamera).load());
        if (g_manifest->titleConditions.empty())
            g_saveIn = true;
        else if (const std::optional<bool> title = g_objectsFound || objectsReady() ? atTitle() : std::nullopt) {
            g_saveIn = !*title;
            g_title.tell(g_host, *title);
        }
        // The overlay, the held flags and the multipliers wait on them, whatever else reads them.
        if ((!g_manifest->marks.empty() || !g_manifest->heldFlags.empty() || !g_manifest->multipliers.empty() ||
             !g_manifest->heldEaches.empty() || !g_manifest->callEaches.empty() || g_manifest->eyes) &&
            !g_objectsFound)
            objectsReady();
    }
}

// ---- Held values (hold lines): a bool, int or float property kept at a value while the switch is on, written again
// at each of the worker's passes (a few times a second) where the game has another (a load remakes the object); the
// game's own given back once when switched off.

struct HeldState {
    bool on = false;                  // the menu's switch, on its label's first entry (read through atomic_ref)
    std::size_t switchAt = 0;         // that first entry (a line holding several properties gives one entry each)
    xm::modules::HeldValue<std::uint32_t> value; // the worker's
};
std::unique_ptr<HeldState[]> g_heldFlags;

void applyHeldFlags()
{
    for (std::size_t i = 0; i < g_manifest->heldFlags.size() && g_objectsFound; ++i) {
        const xm::red3::HeldFlag& line = g_manifest->heldFlags[i];
        HeldState& held = g_heldFlags[i];
        held.value.pass(std::atomic_ref(g_heldFlags[held.switchAt].on).load(), line.value,
                        [&] { return xm::red3::objects::value(line.path, line.size); },
                        [&](std::uint32_t value) { return xm::red3::objects::setValue(line.path, value, line.size); });
    }
}

void addHeldFlags(const PwHost* host, PwPage* page)
{
    g_heldFlags = std::make_unique<HeldState[]>(g_manifest->heldFlags.size());
    for (std::size_t i = 0; i < g_manifest->heldFlags.size(); ++i) {
        const std::string& label = g_manifest->heldFlags[i].label;
        if (i > 0 && g_manifest->heldFlags[i].sameSwitch) {
            g_heldFlags[i].switchAt = g_heldFlags[i - 1].switchAt; // the same line's next property
            continue;
        }
        g_heldFlags[i].switchAt = i;
        host->toggle(page, label.c_str(), &g_heldFlags[i].on);
        host->describe(page, describedOr(label, xm::modules::kHeldLine));
    }
}

// ---- Held in each (holdeach lines): a float property of each object of an array kept at another of its own while on
// (an effect's time left at its duration), at each pass; nothing given back when off.

std::unique_ptr<bool[]> g_heldEachOn;     // each line's switch (read through atomic_ref)
std::unique_ptr<std::pair<int, int>[]> g_heldEachMatched; // each line's last pass: matched, of how many; said when it changes

void applyHeldEaches()
{
    for (std::size_t i = 0; i < g_manifest->heldEaches.size() && g_objectsFound; ++i) {
        if (!std::atomic_ref(g_heldEachOn[i]).load())
            continue;
        const xm::red3::HeldEach& line = g_manifest->heldEaches[i];
        const auto matched = xm::red3::objects::copyEach(line.array, line.when, line.field, line.from);
        if (matched && *matched != std::exchange(g_heldEachMatched[i], *matched))
            say(std::format("{}: {} kept in {} of {} object(s)", line.label, line.field, matched->first,
                                            matched->second));
    }
}

void addHeldEaches(const PwHost* host, PwPage* page)
{
    g_heldEachOn = std::make_unique<bool[]>(g_manifest->heldEaches.size());
    g_heldEachMatched = std::make_unique<std::pair<int, int>[]>(g_manifest->heldEaches.size());
    for (std::size_t i = 0; i < g_manifest->heldEaches.size(); ++i) {
        g_heldEachMatched[i] = {-1, -1};
        host->toggle(page, g_manifest->heldEaches[i].label.c_str(), &g_heldEachOn[i]);
        host->describe(page, describedOr(g_manifest->heldEaches[i].label, "Kept while on, after each load too."));
    }
}

// ---- Multipliers (multiplier lines): float properties at the game's own values times the factor chosen, written again
// at each of the worker's passes where the game has another (a load gives its own back); the first factor, 1, gives
// the game's own back once.

struct MultiplierState {
    struct Kept {
        std::optional<std::uint32_t> own;     // the game's own value (red3::ownValue)
        std::optional<std::uint32_t> written; // what was last written there
    };
    std::vector<Kept> kept;        // per path, the worker's
    xm::modules::FactorChoice row; // the factor chosen
};
std::unique_ptr<MultiplierState[]> g_multipliers;

void applyMultipliers()
{
    constexpr std::uint8_t kFloatSize = 4;
    for (std::size_t i = 0; i < g_manifest->multipliers.size() && g_objectsFound; ++i) {
        const xm::red3::MultiplierLine& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        const float factor = state.row.factor();
        for (std::size_t k = 0; k < line.paths.size(); ++k) {
            const std::optional<std::uint32_t> now = xm::red3::objects::value(line.paths[k], kFloatSize);
            if (!now)
                continue; // no game object yet (a load): written once it is there
            auto& [own, written] = state.kept[k];
            if (factor == xm::modules::kOwnFactor && !own)
                continue;
            own = xm::red3::ownValue(line.paths[k], own, written, *now);
            if (factor == xm::modules::kOwnFactor) {
                if (*now == *own || xm::red3::objects::setValue(line.paths[k], *own, kFloatSize)) {
                    own.reset(); // read again at the next choice: an older one would undo the game's own since
                    written.reset();
                }
                continue;
            }
            const auto wanted = std::bit_cast<std::uint32_t>(std::bit_cast<float>(*own) * factor);
            if (*now == wanted || xm::red3::objects::setValue(line.paths[k], wanted, kFloatSize))
                written = wanted;
        }
    }
}

void addMultipliers(const PwHost* host, PwPage* page)
{
    g_multipliers = std::make_unique<MultiplierState[]>(g_manifest->multipliers.size());
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::red3::MultiplierLine& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        state.kept.resize(line.paths.size());
        state.row.add(host, page, line.label, line.factors);
        host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

// ---- Saved positions (common/positions): the character's place read from the game's objects, set by its teleport line.
// Both the worker's.

std::optional<xm::modules::positions::Place> characterPlace()
{
    if (!objectsReady())
        return std::nullopt;
    const auto place = xm::red3::objects::place(g_manifest->position, g_manifest->world);
    if (!place)
        return std::nullopt;
    return xm::modules::positions::Place{place->world, place->x, place->y, place->z};
}

bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    return xm::red3::run(xm::syntax::fill(g_manifest->teleport, xm::modules::positions::coordinates(place)), why, kCommandWaitMs);
}

// ---- Free camera (the freecamera line): the engine's own, turned on and off by the game's object's method on the worker;
// moved from its own thread about 60 times a second while the game is in front and the menu closed: the player's own
// movement keys (the bindings line: forward, back, left, right, jump up, sprint faster), else keys by position (ZQSD on
// AZERTY, WASD on QWERTY, E up, Shift faster); down by position (A on AZERTY, Q on QWERTY: the game has no crouch); the
// mouse or the arrows to turn. The game gets neither keyboard nor mouse meanwhile.

bool g_cameraGiven = false;             // the engine's camera on, as last given (worker only)
std::atomic<bool> g_cameraActive{false}; // the camera driven: set by the worker once on, the view read
std::mutex g_viewLock;
xm::red3::objects::View g_view;         // where it is and looks (under g_viewLock)
namespace freecam = xm::modules::freecam; // the controls, shared with the other kits' free cameras
using freecam::kRadiansPerDegree;
freecam::Keys g_cameraKeys; // the player's keys, read as the camera is turned on (none: by position) (under g_viewLock)

// The player's keys, from the bindings line's file under their Documents folder; said once in the log.
void readBindings()
{
    PWSTR documents = nullptr;
    if (g_manifest->bindings.empty() || FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents)))
        return;
    const std::filesystem::path file = std::filesystem::path(documents) / std::filesystem::path(g_manifest->bindings);
    CoTaskMemFree(documents);
    std::ifstream in(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    const xm::red3::Bindings own = xm::red3::parseBindings(text);
    if (own.found()) { // the controls' keys; down always by position (the game has no crouch)
        const std::lock_guard lock(g_viewLock);
        g_cameraKeys = {own.forward, own.back, own.left, own.right, own.up, {}, own.fast};
    }
    say(own.found() ? std::format("free camera: the player's keys ({} forward, {} up)", own.forward.size(), own.up.size())
                    : "free camera: no movement keys in " + xm::utf8(file) + ", keys by position instead");
}

// The keyboard and mouse given back to the game, the camera no longer driven; the timer's precision given back too.
void releaseFreeCamera()
{
    if (!g_cameraActive.exchange(false))
        return;
    freecam::giveInputBack(*g_host);
}

// The switch turned off by the module itself, `why` in the log; the engine's camera turned off too if it is on.
void dropFreeCamera(const std::string& why, const char* said = freecam::kNotAvailable)
{
    releaseFreeCamera();
    std::atomic_ref(g_freeCamera).store(false);
    if (g_cameraGiven) {
        std::string out;
        xm::red3::objects::callNative(g_manifest->freeCamera, false, out);
        g_cameraGiven = false;
    }
    say("Free camera off: " + why);
    g_host->notify(xm::tr(said));
}

// The worker's: the engine's camera turned on or off as the switch says, the keyboard and mouse taken or given back. One
// the game turned off itself (a load, a death, a scene) turns the switch off; so does one that could not be turned on,
// rather than trying again at each pass (each try may wait for a tick that a paused game does not give).
void applyFreeCamera()
{
    if (g_manifest->freeCamera.empty())
        return;
    if (g_cameraActive && xm::red3::objects::nativeFlag(g_manifest->freeCameraState) != true) {
        g_cameraGiven = false; // the game's own doing: nothing to turn off
        dropFreeCamera("the game turned it off", freecam::kTakenBack);
        return;
    }
    // Not at the title screen: a switch saved on would take its keyboard and mouse.
    const bool wanted = g_saveIn && std::atomic_ref(g_freeCamera).load();
    if (wanted == g_cameraGiven || !objectsReady())
        return;
    if (wanted)
        readBindings(); // the player may have changed them since
    if (!wanted)
        releaseFreeCamera();
    std::string why;
    if (!xm::red3::objects::callNative(g_manifest->freeCamera, wanted, why)) {
        if (wanted)
            dropFreeCamera(why);
        else
            say("Free camera: " + why); // tried again at the next pass
        return;
    }
    g_cameraGiven = wanted;
    if (!wanted)
        return;
    const auto view = xm::red3::objects::freeCamera(g_manifest->freeCameraGetter);
    if (!view) {
        dropFreeCamera("its place could not be read");
        return;
    }
    {
        std::lock_guard lock(g_viewLock);
        g_view = *view;
    }
    freecam::takeInput(*g_host);
    g_cameraActive = true;
}

void driveFreeCamera()
{
    freecam::Frames frames;
    for (;;) {
        const float seconds = frames.next();
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const auto window = static_cast<HWND>(g_host->window());
        if (!g_cameraActive || g_host->menuOpen() || !xm::gameInFront(window))
            continue;
        std::lock_guard lock(g_viewLock);
        const freecam::Motion motion = freecam::heldMotion(window, g_cameraKeys);
        if (!motion.any(dx, dy))
            continue;
        freecam::moveView(g_view, motion, dx, dy, seconds);
        xm::red3::objects::placeFreeCamera(g_manifest->freeCameraGetter, g_view);
    }
}

// ---- Overlay (common/overlay): the camera line's view and the mark lines' things, read from the game's objects by the
// overlay's own threads. Its axes are right-handed with z up, as CryEngine's.

constexpr auto kViewEvery = std::chrono::milliseconds(8); // the view read again: about once a frame

std::optional<overlay::View> overlayView(std::string& error)
{
    // A plain memory read, not a call waiting for the game's tick as CryEngine's: paced here, else the view's thread spins.
    std::this_thread::sleep_for(kViewEvery);
    const auto camera = xm::red3::objects::gameCamera(g_manifest->camera);
    if (!camera) {
        error = "camera line: the game's camera could not be read";
        return std::nullopt;
    }
    const freecam::Axes axes = freecam::axesOf(camera->view.yaw, camera->view.pitch);
    return overlay::View{{camera->view.x, camera->view.y, camera->view.z},
                         {axes.ahead[0], axes.ahead[1], axes.ahead[2]},
                         {axes.up[0], axes.up[1], axes.up[2]},
                         camera->fov * kRadiansPerDegree};
}

// The pins the player placed, at the camera's height (the map gives none); the line after the marks'.
bool placedPoints(const xm::red3::objects::View& view, std::vector<overlay::Point>& points, std::string& error)
{
    const xm::red3::MapPins& pins = *g_manifest->mapPins;
    error = "the game's map could not be read";
    const auto placed = xm::red3::objects::placedPins(pins.system, pins.placed[0], pins.placed[1], error);
    if (!placed)
        return false;
    for (const xm::red3::objects::PlacedPin& pin : *placed)
        points.push_back(overlay::mapMarkerPoint(pin.x, pin.y, view.z, g_manifest->marks.size()));
    return true;
}

std::vector<std::string> definitionFiles(const xm::red3::Manifest& manifest); // below

// The items having that tag, from the item definitions files, read once on the worker; null while they are read.
std::shared_ptr<const std::unordered_set<std::string>> taggedItems(const std::string& tag)
{
    static std::mutex lock;
    static std::map<std::string, std::shared_ptr<const std::unordered_set<std::string>>> known;
    std::lock_guard guard(lock);
    const auto [entry, asked] = known.try_emplace(tag);
    if (asked)
        later([tag] {
            std::unordered_set<std::string> names;
            try {
                for (const std::string& xml : definitionFiles(*g_manifest))
                    for (const xm::red3::ItemDefinition& item : xm::red3::itemDefinitions(xml))
                        if (std::ranges::contains(item.tags, tag))
                            names.insert(item.name);
            } catch (const std::exception& error) {
                say(std::format("items tagged {}: not read ({})", tag, error.what()));
            }
            say(std::format("items tagged {}: {}", tag, names.size()));
            std::lock_guard guard(lock);
            known[tag] = std::make_shared<const std::unordered_set<std::string>>(std::move(names));
        });
    return entry->second;
}

// The things a mark or a holdeach line names, an array's or the stored entities of classes, within `around`. Nothing, `error`
// saying why, while they cannot be read.
std::optional<std::vector<xm::red3::objects::Spot>> thingsOf(const xm::red3::MarkLine& line, const xm::red3::objects::Near& around, std::string& error)
{
    const auto tagged = line.tag.empty() ? nullptr : taggedItems(line.tag);
    if (!tagged && !line.tag.empty()) {
        error = "the item definitions are being read"; // an "unless" line would take every container meanwhile
        return std::nullopt;
    }
    auto found = line.classes.empty()
                     ? xm::red3::objects::spots(line.array)
                     : xm::red3::objects::stored(g_manifest->storage, line.classes, {line.condition, line.holds, line.unless, tagged, line.values},
                                                 g_manifest->items, around);
    if (!found)
        error = line.classes.empty() ? line.array + " could not be read" : "the game's storage could not be read";
    else if (line.classes.empty()) // stored() keeps to the range itself
        std::erase_if(*found, [&](const auto& spot) { return std::hypot(spot.x - around.x, spot.y - around.y, spot.z - around.z) > around.range; });
    return found;
}

// ---- Calls on each (holdeach lines with methods): while on, the methods called once on each thing newly there; one that
// left (emptied, too far, no longer hostile) is new again when it is back.

struct CallEachState {
    bool on = false;          // the menu's switch, on its label's first line (read through atomic_ref)
    std::size_t switchAt = 0; // that first line
    std::unordered_set<std::uintptr_t> there; // the last look's things, called already (the worker's)
    bool failing = false;     // the last calls failed: said once (the worker's)
};
std::unique_ptr<CallEachState[]> g_callEaches;

// Where a line looks: around the character, or everywhere without near=. Nothing while there is no character.
std::optional<xm::red3::objects::Near> lookedAt(const xm::red3::CallEach& line)
{
    if (line.within <= 0)
        return xm::red3::objects::Near{.range = std::numeric_limits<float>::infinity()};
    const auto place = xm::red3::objects::place(g_manifest->position, g_manifest->world);
    if (!place)
        return std::nullopt;
    return xm::red3::objects::Near{place->x, place->y, place->z, line.within};
}

// One look of a line that is on: `act` on the things newly there, true once they need not be looked at again.
template <typename Act>
void lookEach(const xm::red3::CallEach& line, CallEachState& state, const std::optional<xm::red3::objects::Near>& around, Act act)
{
    std::string why;
    const auto found = around ? thingsOf(line.things, *around, why) : std::nullopt;
    if (!found) { // no character yet (a load): the next world's things may lie at the same addresses
        state.there.clear();
        return;
    }
    std::unordered_set<std::uintptr_t> there;
    std::vector<std::uintptr_t> fresh;
    for (const xm::red3::objects::Spot& spot : *found) {
        there.insert(spot.object);
        if (!state.there.contains(spot.object))
            fresh.push_back(spot.object);
    }
    if (fresh.empty() || act(fresh, why))
        state.there = std::move(there);
    if (fresh.empty())
        return;
    if (!std::exchange(state.failing, !why.empty()) && state.failing)
        say(std::format("{}: {}", line.things.label, why));
}

// The group Add items and auto loot file a category under.
std::string_view groupOf(const xm::red3::Manifest& manifest, const std::string& category)
{
    const auto group = manifest.groups.find(category);
    return group == manifest.groups.end() ? std::string_view(xm::loot::kOtherItems) : group->second;
}

// ---- Auto loot (the holdeach lines with loot=): what the player's choices let through, item by item.

xm::modules::AutoLootPage g_autoLoot;
std::atomic<bool> g_lootAround{false}; // "Loot around me" pressed: one look, auto loot off too

// Each item's price, from the item definitions files, read once on the worker; null while they are read.
std::shared_ptr<const std::unordered_map<std::string, float>> itemPrices()
{
    static std::shared_ptr<const std::unordered_map<std::string, float>> prices; // the worker's, as this function
    static bool asked = false;
    if (!std::exchange(asked, true))
        later([] {
            std::unordered_map<std::string, float> read;
            try {
                for (const std::string& xml : definitionFiles(*g_manifest))
                    for (const xm::red3::ItemDefinition& item : xm::red3::itemDefinitions(xml))
                        if (float price = 0; xm::readNumber(item.price, price))
                            read.try_emplace(item.name, price); // defined again: the first kept, as Add items does
            } catch (const std::exception& error) {
                say(std::format("auto loot: the items' prices were not read ({})", error.what()));
            }
            prices = std::make_shared<const std::unordered_map<std::string, float>>(std::move(read));
        });
    return prices;
}

// Whether that switch is on; the worker's.
bool toggleOn(const std::string& label)
{
    return std::ranges::any_of(g_toggles, [&](const auto& toggle) { return toggle->line->label == label && std::atomic_ref(toggle->shown).load(); });
}

// What the character carries, by name, read when the most of each item asks for it; none while it cannot be.
std::optional<xm::loot::Bag<std::string>> bagNow(const xm::loot::Rules& rules)
{
    xm::loot::Bag<std::string> bag;
    if (rules.mostEach == 0)
        return bag;
    const auto carried = xm::red3::objects::carried(g_manifest->inventory, g_manifest->items);
    if (!carried)
        return std::nullopt;
    for (const auto& [name, count] : *carried)
        bag.counts.emplace(name, static_cast<int>(count));
    return bag;
}

// One look of an auto loot line at what `rules` let through; how many lots were taken, added to `bag`.
int lootEach(const xm::red3::CallEach& line, CallEachState& state, const xm::loot::Rules& rules, xm::loot::Bag<std::string>& bag,
             const std::shared_ptr<const std::unordered_map<std::string, float>>& prices)
{
    const xm::red3::LootCalls& calls = *g_manifest->loot;
    const bool unlimited = toggleOn(calls.unlimited);
    bool held = false; // something left only for what is carried: that changes, the player's choices staying the same
    // Called on the game's thread too: nothing here waits on a lock.
    xm::red3::objects::Looter looter;
    looter.takes = [&](const xm::red3::objects::LootItem& found) {
        const auto tagged = [&](const std::vector<std::string>& tags) {
            return std::ranges::any_of(tags, [&](const std::string& tag) { return std::ranges::contains(found.tags, tag); });
        };
        if (tagged(calls.left))
            return false;
        xm::loot::Item item{.type = groupOf(*g_manifest, found.category), .weight = found.weight, .count = found.count};
        const bool graded = std::ranges::contains(calls.graded, item.type);
        if (graded)
            item.grade = found.quality;
        // Asked first without the quality: the value waits for it, a quality always taken may make it pass.
        const bool waits = graded && rules.alwaysGrade > 0 && !found.quality;
        if (const auto price = prices->find(found.name); price != prices->end() && !waits)
            item.value = price->second;
        item.quest = tagged(calls.quest);
        const bool lets = bag.lets(rules, item, found.name);
        held = held || (!lets && rules.takes(item));
        return lets;
    };
    looter.spare = [&](std::optional<float> room) { bag.room = unlimited ? std::nullopt : room; };
    looter.took = [&](const xm::red3::objects::LootItem& found) { bag.took({.weight = found.weight, .count = found.count}, found.name); };
    int taken = 0;
    const auto place = xm::red3::objects::place(g_manifest->position, g_manifest->world);
    lookEach(line, state, place ? std::optional(xm::red3::objects::Near{place->x, place->y, place->z, rules.distance}) : std::nullopt,
             [&](std::vector<std::uintptr_t> things, std::string& why) {
                 std::erase_if(things, [&](std::uintptr_t thing) {
                     return xm::red3::objects::anyFlag(thing, line.skipped) || (!rules.theft && xm::red3::objects::anyFlag(thing, line.owned));
                 });
                 const auto looted = xm::red3::objects::loot(things, line, calls, g_manifest->inventory, g_manifest->items, !rules.whenFull, looter, why);
                 taken = looted ? looted->items : 0;
                 return looted && !looted->full && !held; // looked at again, for when there is room
             });
    return taken;
}

void applyAutoLoot()
{
    static xm::loot::Rules last; // the worker's
    if (!g_manifest->loot)
        return;
    const xm::loot::Rules chosen = g_autoLoot.rules();
    const bool asked = g_lootAround.exchange(false);
    const bool changed = std::exchange(last, chosen) != chosen;
    const xm::loot::Rules rules = asked ? chosen.around() : chosen;
    const auto prices = rules.on ? itemPrices() : nullptr;
    if (asked && !prices)
        g_lootAround = true; // once they are read
    const std::string& combat = g_manifest->loot->combat;
    const bool paused = rules.on && !rules.inCombat && !combat.empty() && flagOf(combat) == true;
    auto bag = prices && !paused ? bagNow(rules) : std::nullopt; // not counted: nothing taken, rather than past the most of each
    int taken = 0;
    for (std::size_t i = 0; i < g_manifest->callEaches.size(); ++i) {
        const xm::red3::CallEach& line = g_manifest->callEaches[i];
        if (!line.source)
            continue;
        const bool looks = bag && rules.sources[*line.source];
        if (changed || asked || !looks)
            g_callEaches[i].there.clear(); // what was left may be taken now
        if (looks)
            taken += lootEach(line, g_callEaches[i], rules, *bag, prices);
    }
    if (!asked)
        g_autoLoot.tell(taken);
    else if (prices)
        g_autoLoot.answer(taken);
}

void addAutoLoot(const PwHost* host)
{
    xm::modules::LootOffer offer;
    for (const xm::red3::CallEach& line : g_manifest->callEaches)
        if (line.source)
            offer.line(*line.source, !line.owned.empty(), !g_manifest->loot->quest.empty(), line.within);
    offer.typesOf(g_manifest->groups);
    offer.grades = g_manifest->loot->grades;
    offer.value = true;
    offer.weight = !g_manifest->loot->weight.empty();
    offer.combat = !g_manifest->loot->combat.empty();
    offer.full = !g_manifest->loot->full.of.empty();
    offer.room = !g_manifest->loot->limit.of.empty();
    offer.carried = true;
    g_autoLoot.add(host, std::move(offer), [] { g_lootAround = true; });
}

void applyCallEaches()
{
    constexpr auto kLookEvery = std::chrono::milliseconds(500); // each look walks the game's stored entities
    static std::chrono::steady_clock::time_point look;
    const auto now = std::chrono::steady_clock::now();
    if (g_manifest->callEaches.empty() || !g_objectsFound || now < look)
        return;
    look = now + kLookEvery;
    applyAutoLoot();
    for (std::size_t i = 0; i < g_manifest->callEaches.size(); ++i) {
        const xm::red3::CallEach& line = g_manifest->callEaches[i];
        CallEachState& state = g_callEaches[i];
        if (line.source)
            continue; // applyAutoLoot's
        if (std::atomic_ref(g_callEaches[state.switchAt].on).load())
            lookEach(line, state, lookedAt(line), [&](const std::vector<std::uintptr_t>& things, std::string& why) {
                return xm::red3::objects::callEach(things, line.calls, why);
            });
        else
            state.there.clear();
    }
}

void addCallEaches(const PwHost* host, PwPage* page)
{
    g_callEaches = std::make_unique<CallEachState[]>(g_manifest->callEaches.size());
    for (std::size_t i = 0; i < g_manifest->callEaches.size(); ++i) {
        const std::string& label = g_manifest->callEaches[i].things.label;
        const auto same = std::ranges::find(g_manifest->callEaches, label, [](const xm::red3::CallEach& each) { return each.things.label; });
        g_callEaches[i].switchAt = static_cast<std::size_t>(same - g_manifest->callEaches.begin());
        if (g_callEaches[i].switchAt != i || g_manifest->callEaches[i].source) // auto loot has its own page
            continue;
        host->toggle(page, label.c_str(), &g_callEaches[i].on);
        host->describe(page, describedOr(label, xm::modules::kHeldLine));
    }
}

bool overlayPoints(std::size_t line, double range, int, std::vector<overlay::Point>& points, std::string& error)
{
    const auto camera = xm::red3::objects::gameCamera(g_manifest->camera);
    if (!camera) {
        error = "the game's camera could not be read";
        return false;
    }
    if (line == g_manifest->marks.size())
        return placedPoints(camera->view, points, error);
    const xm::red3::MarkLine& mark = g_manifest->marks[line];
    const auto found = thingsOf(mark, {camera->view.x, camera->view.y, camera->view.z, static_cast<float>(range)}, error);
    if (!found)
        return false;
    for (const xm::red3::objects::Spot& spot : *found) {
        overlay::Point point{spot.x, spot.y, spot.z};
        point.id = std::format("{:x}", spot.object);
        point.line = line;
        point.placeAt = spot.placeAt;
        point.hostile = mark.hostile;
        if (mark.any() && !g_manifest->health.manager.empty()) {
            const float health = xm::red3::objects::health(spot.object, g_manifest->health).value_or(-1.0f);
            if (health == 0)
                continue; // dead
            if (mark.hostile) { // the bars are an enemy's alone
                point.bar = health;
                point.posture = xm::red3::objects::posture(spot.object, g_manifest->health).value_or(-1.0f);
            }
        }
        point.treasure = mark.treasure;
        points.push_back(std::move(point));
    }
    return true;
}

void addOverlay(const PwHost* host)
{
    overlay::Source source;
    for (const xm::red3::MarkLine& mark : g_manifest->marks)
        source.marks.push_back(overlay::markOfLine(mark));
    if (g_manifest->mapPins && !g_manifest->mapPins->placed.empty())
        source.marks.push_back(overlay::mapMarkerMark());
    source.view = overlayView;
    source.points = overlayPoints;
    source.placeNow = [](std::uintptr_t placeAt) -> std::optional<overlay::Place> {
        const auto at = xm::red3::objects::placeKept(placeAt);
        return at ? std::optional(overlay::Place{(*at)[0], (*at)[1], (*at)[2]}) : std::nullopt;
    };
    source.ready = [] { return g_objectsFound.load(); };
    if (!g_manifest->overlayHides.empty())
        source.hides = [] { // the game's photo mode, its dialogues and scenes: nothing over them
            return std::ranges::any_of(g_manifest->overlayHides, [](const std::string& line) { return flagOf(line) == true; });
        };
    source.minimap = !g_manifest->worldMaps.empty();
    overlay::start(host, std::move(source));
}

// ---- Pages

void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::red3::Line>& calls)
{
    // The world the player is in: another after each stall of the engine (a load), none before the first save's.
    xm::modules::addActions(host, page, calls, xm::red3::stalls, [](const std::string& label) { return describedOr(label, kThroughConsole); },
                            [](const xm::red3::Line& line, bool again) {
        runCommand(line.command, line.label, xm::modules::doneText(line.label, again));
    });
}

void addToggles(const PwHost* host, PwPage* page, const std::vector<xm::red3::Line>& lines)
{
    for (const xm::red3::Line& line : lines) {
        g_toggles.push_back(std::make_unique<Toggle>(Toggle{&line, page}));
        host->toggle(page, line.label.c_str(), &g_toggles.back()->shown);
        host->describe(page, describedOr(line.label, kThroughConsole));
    }
}

// An amount typed on the Player page, run with {count} at each Enter.
void addAmount(const PwHost* host, PwPage* page, const xm::red3::Line& line, const char* fallback)
{
    xm::modules::addAmount(host, page, line.label, line.amount, fallback, [&line](int count) {
        runCommand(xm::syntax::fill(line.command, {{"count", std::to_string(count)}}), line.label,
                   std::format("{} {}", xm::tr(line.label.c_str()), count));
    });
}

// ---- Add items: the game's own item definitions and texts, read from its files (red3/files) on the worker, in the
// menu's language, and given through the give line.

struct Item {
    std::string key, title, group, description;
    std::string icon; // its picture in the texture cache, as the pictures line indexes it ("icons\inventory\...png")
};
std::mutex g_itemsLock;
using Catalog = std::shared_ptr<const std::vector<Item>>; // shared, never changed once made: a page takes it whole
Catalog g_catalog;                // sorted by group then title (under g_itemsLock)
std::string g_catalogLanguage;    // the language its texts were read in, "" before (under g_itemsLock)
bool g_catalogQueued = false;     // a reading waits on the worker (under g_itemsLock)
Catalog g_catalogShown;           // what the page shows, in tile order (the render thread, as the grid's fill and run)
// The Summon page's creatures, named from the same texts: an Item whose key is the creature's alias.
Catalog g_creatures;              // in the manifest's order (under g_itemsLock)
Catalog g_creaturesShown;         // what the page shows (the render thread)

std::unordered_map<std::uint32_t, std::string> textsIn(const std::string& language)
{
    const auto named = g_manifest->textLanguages.find(language);
    return xm::red3::readTexts(xm::modules::besideExecutable(xm::syntax::fill(g_manifest->texts, {{"language", named != g_manifest->textLanguages.end() ? named->second : language}})));
}

// Whether the page offers an item: none of its tags hidden, and a name the give line can quote (two items of the game
// have a quote in theirs).
bool offered(const xm::red3::Manifest& manifest, const xm::red3::ItemDefinition& item)
{
    const bool hidden = std::ranges::any_of(item.tags, [&](const std::string& tag) {
        return std::ranges::find(manifest.hiddenTags, tag) != manifest.hiddenTags.end();
    });
    return !hidden && item.name.find_first_of("'\"") == std::string::npos;
}

// The text beside a tile: weight (its first base ability's that has one), value (a price of 0 is none), then the game's
// description.
std::string described(const xm::red3::ItemDefinition& item, const std::unordered_map<std::string, std::string>& weights,
                      const std::string& description)
{
    const auto weighed =
        std::ranges::find_if(item.abilities, [&](const std::string& ability) { return weights.contains(ability); });
    return xm::modules::itemDetails(weighed == item.abilities.end() ? "" : weights.at(*weighed),
                                    item.price == "0" ? "" : item.price, description);
}

// An item's icon path as the texture cache names it: lowercase, with backslashes.
std::string iconKey(std::string path)
{
    for (char& c : path)
        c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return path;
}

// The items' pictures (the pictures line), read once from the texture cache, on a thread of their own: a long read that
// the worker's other work does not wait on; whatever happens there, the game goes on without pictures.
xm::modules::pictures::Store g_pictures;
std::atomic<bool> g_picturesStarted{false};

void loadPictures(std::vector<std::string> icons)
{
    try {
        const std::filesystem::path cache = xm::modules::besideExecutable(g_manifest->iconCache);
        g_pictures.expect(icons.size()); // said loading while the index is read too
        const auto textures = xm::red3::textureIndex(cache, g_manifest->iconPart);
        for (const std::string& icon : icons) {
            const auto found = textures.find(icon);
            if (found == textures.end()) {
                g_pictures.add(icon, {}, 0, 0, "not in the texture cache");
                continue;
            }
            std::string error;
            std::vector<std::uint8_t> rgba = xm::red3::texturePixels(cache, found->second, error);
            g_pictures.add(icon, std::move(rgba), found->second.width, found->second.height, error);
        }
        say(std::format("pictures: {}, {} textures indexed", g_pictures.tally(), textures.size()));
    } catch (const std::exception& error) {
        say(std::string("pictures not read: ") + error.what());
    }
}

// Every picture the catalog and the creatures name, read once whatever the language.
void startPictures(const std::vector<Item>& items, const std::vector<Item>& creatures)
{
    if (g_manifest->iconCache.empty() || g_picturesStarted)
        return;
    std::vector<std::string> icons;
    std::unordered_set<std::string> seen;
    for (const std::vector<Item>* list : {&items, &creatures})
        for (const Item& item : *list)
            if (!item.icon.empty() && seen.insert(item.icon).second)
                icons.push_back(item.icon);
    if (icons.empty() || g_picturesStarted.exchange(true)) // none yet (the texts not read): asked again at the next reading
        return;
    std::thread(loadPictures, std::move(icons)).detach();
}

// The item definitions files' texts, in the order of the itemfiles lines, then of the bundles.
std::vector<std::string> definitionFiles(const xm::red3::Manifest& manifest)
{
    std::vector<std::string> files;
    for (const std::string& part : manifest.itemFiles)
        for (const std::string& bundle : manifest.itemBundles)
            for (auto& [name, xml] : xm::red3::bundleFiles(xm::modules::besideExecutable(bundle), part, ".xml"))
                files.push_back(std::move(xml));
    return files;
}

std::vector<Item> catalogIn(const std::unordered_map<std::uint32_t, std::string>& texts)
{
    const xm::red3::Manifest& manifest = *g_manifest;
    const auto text = [&](const std::string& key) {
        const auto found = key.empty() ? texts.end() : texts.find(xm::red3::keyHash(key));
        return found == texts.end() ? std::string() : found->second;
    };
    const std::vector<std::string> files = definitionFiles(manifest); // read once: an item's weight may be in another's
    std::unordered_map<std::string, std::string> weights;
    for (const std::string& xml : files)
        weights.merge(xm::red3::abilityWeights(xml)); // an ability defined again: the first kept
    std::vector<Item> items;
    std::unordered_set<std::string> seen; // an item defined again: the definition of the first itemfiles line kept
    for (const std::string& xml : files)
        for (const xm::red3::ItemDefinition& item : xm::red3::itemDefinitions(xml)) {
            std::string title = text(item.titleKey);
            if (title.empty() || !offered(manifest, item) || !seen.insert(item.name).second)
                continue;
            items.push_back({item.name, std::move(title), std::string(groupOf(manifest, item.category)),
                             described(item, weights, text(item.descriptionKey)), iconKey(item.icon)});
        }
    std::ranges::sort(items, [](const Item& a, const Item& b) { return std::tie(a.group, a.title) < std::tie(b.group, b.title); });
    return items;
}

// The creatures the manifest offers, by their names in the texts (one the texts lack is left out, said).
std::vector<Item> creaturesIn(const std::unordered_map<std::uint32_t, std::string>& texts)
{
    std::vector<Item> creatures;
    for (const xm::red3::Creature& creature : g_manifest->creatures)
        if (const auto name = texts.find(xm::red3::keyHash(creature.nameKey)); name != texts.end())
            creatures.push_back({creature.alias, name->second, creature.group, "", iconKey(creature.picture)});
        else
            say(std::format("summon: no text {} for {}", creature.nameKey, creature.alias));
    return creatures;
}

// On the worker. Whatever the game's files hold, it ends: a damaged file (an allocation it asks for, a read that fails)
// leaves the page empty rather than ending the game, and the page asks again only when the language changes.
void readCatalog(const std::string& language)
{
    std::vector<Item> items, creatures;
    try {
        auto texts = textsIn(language);
        if (texts.empty() && language != "en") {
            say(std::format("catalog: no texts in {}, the English ones instead", language));
            texts = textsIn("en");
        }
        if (g_manifest->catalog()) {
            items = catalogIn(texts);
            say(std::format("catalog: {} items, in {}", items.size(), language));
        }
        creatures = creaturesIn(texts);
        startPictures(items, creatures);
    } catch (const std::exception& error) {
        say(std::format("catalog: not read ({})", error.what()));
    }
    std::lock_guard lock(g_itemsLock);
    g_catalog = std::make_shared<const std::vector<Item>>(std::move(items));
    g_creatures = std::make_shared<const std::vector<Item>>(std::move(creatures));
    g_catalogLanguage = language;
    g_catalogQueued = false;
}

// The texts read in the menu's language, asked for when they are not (under g_itemsLock); false while they are read.
bool textsReady()
{
    const std::string language = g_host->language();
    if (g_catalogLanguage != language && !g_catalogQueued) { // read again in a language changed meanwhile
        g_catalogQueued = true;
        later([language] { readCatalog(language); });
    }
    return !g_catalogLanguage.empty();
}

void fillCatalog(PwPage* page, void*)
{
    {
        std::lock_guard lock(g_itemsLock);
        if (!textsReady()) {
            xm::modules::showReading(g_host, page, "add", "Reading the catalog");
            return;
        }
        g_catalogShown = g_catalog; // shared, not copied
    }
    xm::modules::showItems(g_host, page, g_pictures, "add", xm::later("Items in the catalog: {}", g_catalogShown->size()), *g_catalogShown,
                           [](const Item& item) { return xm::modules::ItemTile{item.title, item.group, "", item.description, item.icon}; });
}

// n of an item, through the give line; said on screen once the game has them.
void give(const Item& item, int n)
{
    runCommand(xm::syntax::fill(g_manifest->give, {{"key", item.key}, {"count", std::to_string(n)}}), "Add",
               xm::trf("Added {}", xm::modules::counted(item.title, n)));
}

void giveItems(void*, const size_t* tiles, size_t count, int quantity)
{
    if (g_catalogShown)
        xm::modules::eachPicked(tiles, count, *g_catalogShown, [&](const Item& item) { give(item, std::max(quantity, 1)); });
}

// ---- Inventory: what the character carries (the inventory line), read from the game's objects by the worker while the
// page is open, named from the catalog (an item it has not, quest items and the game's own, left out), more of each
// given through the give line.

struct Held {
    Item item;
    long long count = 0;
};
std::vector<Held> g_carried;            // as last read, in the catalog's order (under g_itemsLock)
bool g_carriedRead = false;             // read once at least (under g_itemsLock)
std::vector<Held> g_carriedShown;       // what the page shows, in tile order (the render thread)
xm::modules::GridRefresh g_carriedRefresh; // read again while the page is open

// The items carried that the catalog names, in its order (the page's); those it does not (quest items, the game's
// own) said once in the log, for the manifest's maker.
std::vector<Held> inCatalog(const std::vector<xm::red3::objects::Carried>& carried, const std::vector<Item>& catalog)
{
    std::unordered_map<std::string_view, long long> counts;
    for (const xm::red3::objects::Carried& item : carried)
        counts[item.name] = item.count;
    std::vector<Held> held;
    for (const Item& item : catalog)
        if (const auto found = counts.find(item.key); found != counts.end()) {
            held.push_back({item, found->second});
            counts.erase(found);
        }
    static bool said = false;
    if (!counts.empty() && !std::exchange(said, true)) {
        std::string names;
        for (const auto& [name, count] : counts)
            names += std::format(" {}", name);
        say(std::format("inventory: {} items not in the catalog, left out:{}", counts.size(), names));
    }
    return held;
}

void readCarried()
{
    if (g_manifest->inventory.empty() || !g_carriedRefresh.due())
        return;
    g_carriedRefresh.read();
    if (!objectsReady())
        return;
    const auto carried = xm::red3::objects::carried(g_manifest->inventory, g_manifest->items);
    Catalog catalog;
    {
        std::lock_guard lock(g_itemsLock);
        catalog = g_catalog;
    }
    std::vector<Held> held = carried && catalog ? inCatalog(*carried, *catalog) : std::vector<Held>{};
    std::lock_guard lock(g_itemsLock);
    g_carried = std::move(held);
    g_carriedRead = carried.has_value() && catalog;
}

void fillCarried(PwPage* page, void*)
{
    g_carriedRefresh.ask();
    {
        std::lock_guard lock(g_itemsLock);
        textsReady(); // the names come from the catalog
        if (!g_carriedRead) {
            xm::modules::showReading(g_host, page, "inventory", "Reading the items carried");
            return;
        }
        g_carriedShown = g_carried;
    }
    xm::modules::showItems(g_host, page, g_pictures, "inventory", xm::later("Items carried: {}", g_carriedShown.size()), g_carriedShown,
                           [](const Held& held) {
                               return xm::modules::ItemTile{held.item.title, held.item.group, xm::modules::tileCount(held.count), held.item.description,
                                                            held.item.icon};
                           });
}

void giveCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    xm::modules::eachPicked(tiles, count, g_carriedShown, [&](const Held& held) { give(held.item, std::max(quantity, 1)); });
}

// The remove line on the items picked, never more than is carried: once with {count}, else once per item, in one frame.
void removeCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    const std::string& line = g_manifest->remove;
    xm::modules::eachPicked(tiles, count, g_carriedShown, [&](const Held& held) {
        if (held.count < 1) // none to take: std::clamp's bounds would be reversed
            return;
        const long long n = std::clamp<long long>(quantity, 1, held.count);
        const std::map<std::string, std::string> values{{"key", held.item.key}, {"count", std::to_string(n)}};
        const bool counted = line.find("{count}") != std::string::npos;
        // The line's own commands ("a(); b()"), repeated n times when it has no {count}.
        const std::vector<std::string> once = xm::red3::commands(xm::syntax::fill(line, values));
        std::vector<std::string> commands;
        for (std::size_t time = 0; time < (counted ? 1 : static_cast<std::size_t>(n)); ++time)
            commands.insert(commands.end(), once.begin(), once.end());
        const std::string done = xm::trf("Removed {}", xm::modules::counted(held.item.title, n));
        later([commands, done] {
            std::string out;
            if (!xm::red3::run(commands, out, kCommandWaitMs)) {
                say(std::format("Remove: {} refused{}", commands.front(), out.empty() ? "" : ": " + out));
                xm::modules::sayRefused(g_host, "Remove");
                return;
            }
            g_host->notify(done.c_str());
        });
    });
}

void addInventory(const PwHost* host)
{
    xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, giveCarried, g_manifest->remove.empty() ? nullptr : removeCarried);
}

// ---- Summon: the creatures of the manifest's creature lines, named in the menu's language, brought by its summon
// line (where the player looks, hostile: Kill nearby enemies takes them away, the game having no command for it).


void fillCreatures(PwPage* page, void*)
{
    {
        std::lock_guard lock(g_itemsLock);
        if (!textsReady()) {
            xm::modules::showReading(g_host, page, "summon", "Reading the catalog");
            return;
        }
        g_creaturesShown = g_creatures; // shared, not copied
    }
    const std::string line = xm::tr(describedOr("Summon", "Comes where you look, hostile. Kill nearby enemies takes it away."));
    xm::modules::showItems(g_host, page, g_pictures, "summon", "", *g_creaturesShown, [&](const Item& creature) {
        return xm::modules::ItemTile{creature.title, creature.group, "", line, creature.icon};
    });
}

void summonCreatures(void*, const size_t* tiles, size_t count, int quantity)
{
    if (!g_creaturesShown)
        return;
    const int n = std::clamp(quantity, 1, xm::modules::kMostSummonedAtOnce);
    xm::modules::eachPicked(tiles, count, *g_creaturesShown, [&](const Item& creature) {
        runCommand(xm::syntax::fill(g_manifest->summon, {{"alias", creature.key}, {"count", std::to_string(n)}}), "Summon",
                   xm::trf("Summoned: {}", xm::modules::counted(creature.title, n)));
    });
}

void addPages(const PwHost* host)
{
    const xm::red3::Manifest& manifest = *g_manifest;
    PwPage* player = xm::modules::playerPage(host, manifest.game, manifest.sections);
    g_shown.add(host, player, manifest.shows);
    // What is done once above the switches, as in the other engines' pages.
    addCalls(host, player, manifest.calls);
    static xm::red3::Line gold;
    if (!manifest.gold.empty()) {
        gold = {"Gold to add", manifest.gold, xm::modules::kFirstAmount};
        addAmount(host, player, gold, xm::syntax::goldHelp(""));
    }
    for (const xm::red3::Line& amount : manifest.amounts)
        addAmount(host, player, amount, xm::modules::kGivesAmount);
    addToggles(host, player, manifest.toggles);
    addHeldFlags(host, player);
    addHeldEaches(host, player);
    addCallEaches(host, player);
    addMultipliers(host, player);
    g_factors = std::make_unique<FactorState[]>(manifest.factorLines.size());
    addFactors(host, player, false);
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty() && manifest.speed.empty() && manifest.position.empty() &&
        manifest.freeCamera.empty() && std::ranges::none_of(manifest.factorLines, &xm::red3::FactorLine::world))
        return;
    PwPage* world = xm::modules::worldPage(host, manifest.sections);
    if (!manifest.speed.empty())
        xm::modules::addSpeedRow(host, world, &g_speed);
    addFactors(host, world, true);
    if (!manifest.freeCamera.empty()) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, describedOr("Free camera", "The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, sprint faster)."));
    }
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, xm::modules::gameFile("teleport", manifest.exe),
                                    {characterPlace, moveCharacter, later});
    }
    addCalls(host, world, manifest.worldCalls);
    addToggles(host, world, manifest.worldToggles);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    g_manifest = xm::modules::startModule(host, "REDengine 3 ", xm::red3::parseManifest, xm::modules::engineIs("engine redengine3"));
    if (!g_manifest)
        return false;
    xm::modules::sayIfUpdated(host, xm::modules::executablePath(), g_manifest->build);
    if (const std::string error = xm::red3::install(); !error.empty())
        say("console: " + error);
    addPages(host);
    if (g_manifest->eyes)
        firstperson::add(host, *g_manifest, [](const std::string& flag) { return flagOf(flag); });
    xm::modules::addStartPatches(host, g_manifest->startPatches);
    if (g_manifest->catalog() && !g_manifest->inventory.empty())
        addInventory(host);
    if (g_manifest->loot)
        addAutoLoot(host);
    if (g_manifest->catalog())
        xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, giveItems);
    if (!g_manifest->summon.empty() && !g_manifest->creatures.empty() && !g_manifest->texts.empty())
        xm::modules::addGrid(host, "Summon", "Summon", "summon", fillCreatures, summonCreatures);
    if (!g_manifest->marks.empty())
        addOverlay(host);
    if (!g_manifest->position.empty()) // a tab of its own, below the Overlay's
        worldmap::add(host, host->root,
                      {[]() -> std::optional<worldmap::Where> {
                           const auto place = characterPlace();
                           return place ? std::optional(worldmap::Where{place->map, place->x, place->y, place->z}) : std::nullopt;
                       },
                       later,
                       [] {
                           auto texts = textsIn(g_host->language());
                           return texts.empty() ? textsIn("en") : texts;
                       },
                       [](const worldmap::Where& where, std::string& why) {
                           return xm::modules::positions::moveOnMap({where.world, where.x, where.y, where.z}, why);
                       }},
                      g_manifest->worldMaps, g_manifest->mapPins ? &*g_manifest->mapPins : nullptr);
    std::thread(work).detach();
    if (!g_manifest->freeCamera.empty())
        std::thread(driveFreeCamera).detach();
    return true;
}
