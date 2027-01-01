// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for CryEngine games: infinite health, stamina..., money and the inventory, from a manifest whose
// lines are Lua the game's own script system runs (cry/script, cry/manifest). The counterpart of unreal_values.

#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"
#include "cry/manifest.hpp"
#include "overlay.hpp"
#include "third_person.hpp"
#include "world_map.hpp"
#include "cry/pak.hpp"
#include "../common/executable_path.hpp"
#include "cry/script.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/auto_loot.hpp"
#include "../common/clock.hpp"
#include "../common/factor_choice.hpp"
#include "../common/sections.hpp"
#include "../common/start_patches.hpp"
#include "../common/title_state.hpp"
#include "../common/fov.hpp"
#include "../common/free_camera.hpp"
#include "../common/item_details.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/given_choice.hpp"
#include "../common/grid_refresh.hpp"
#include "../common/module.hpp"
#include "../common/pictures.hpp"
#include "../common/positions.hpp"
#include "../common/page_rows.hpp"
#include "../common/view_row.hpp"

#include <pausewand.h>
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using xm::modules::g_host;
using xm::modules::say;
using xm::modules::sayChanged;
using xm::modules::g_work;
using xm::modules::later;
using xm::modules::describedOr;
const xm::cry::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

// ---- Lua, from the worker and the overlay's threads (run() queues it for the game's main thread), never from the render
// thread: its callbacks only queue work for the worker.

bool lua(const std::string& chunk, std::string& out)
{
    return xm::cry::run(chunk, out);
}

// The manifest's define line, run when the game's Lua state lacks it (the first time, or a new state): on its own, so
// that the other lines keep their own line numbers and are not parsed with it each time.
std::atomic<bool> g_defined = false; // the define line is in the game's Lua state, as last checked

void ensureDefined(const std::string& define)
{
    std::string out;
    if (define.empty()) {
        g_defined = true;
        return;
    }
    // Only on an answer saying it is missing: a check that timed out (a loading screen) is no reason to define it all
    // again, which would throw away what its helpers keep (a catalog read once).
    if (!lua("return __pausewand_defined == true", out))
        return;
    if (out == "true") {
        g_defined = true;
        return;
    }
    g_defined = false; // a new state: the overlay's lines wait for its helpers
    static std::string lastError; // tried again at each pass; kept on success, as before: a known error not said again
    if (lua(define + "\n__pausewand_defined = true", out))
        g_defined = true;
    else
        sayChanged(lastError, "define line: " + out);
}

std::atomic<bool> g_ready = false; // a save is loaded (the ready line said so)
xm::modules::TitleState g_title;   // the title screen (the title line) told to the menu, for its logo (worker only)
std::atomic<bool> g_playing = false; // and its loading is over (the playing line said so, or ready without one)
std::atomic<std::uint64_t> g_world = 1; // the number the playing line gave for true, if any

// Work for a button, run on the worker. Without a save, nothing to act on: refused now rather than run on whatever save
// loads next.
void onWorker(std::function<void()> work)
{
    if (!g_ready) {
        xm::modules::sayNoSave();
        return;
    }
    later(std::move(work));
}

constexpr int kActionWaitMs = 3000; // what a console command line waits for the game's script update, as lua() does

// A line run for an action, on the worker; its outcome said on screen (sayOutcome). With `devMode`, the engine's dev
// mode is on while it runs (a console command line).
void runAction(const std::string& chunk, const std::string& what, const std::string& done, bool devMode = false)
{
    onWorker([chunk, what, done, devMode] {
        std::string out;
        ensureDefined(g_manifest->define); // a save loaded since may have a Lua state of its own
        const bool worked = devMode ? xm::cry::run(chunk, out, kActionWaitMs, true) : lua(chunk, out);
        if (!worked)
            say(what + ": " + out);
        xm::modules::sayOutcome(g_host, what, done, worked);
    });
}

// The world the player is in (ChoiceAgain), as the playing line numbers it; none while a save loads.
std::uint64_t worldNow()
{
    return g_ready && g_playing ? g_world.load() : 0;
}

// ---- Player page

std::unique_ptr<bool[]> g_holding;              // one per hold line
xm::modules::ShownValues g_shown;

// The switch lines: each given to the game when it changes, and again after each load while on (by the worker). One
// never switched on is not given its "off": the game's own state is left alone.
std::unique_ptr<bool[]> g_switches; // one per switch line, the menu's
std::vector<int> g_switchesSet;     // what each was last given: 0 off, 1 on, -1 never given (worker only)
std::vector<bool> g_switchesAgain;  // given on, to give again (a load may have undone it) (worker only)

// The paramswitch lines: the engine's RPG parameters given the line's values while on, their own (read when first
// changed) given back when off. Parameters the game keeps for the session: given once, not after each load.
std::unique_ptr<bool[]> g_paramSwitches; // one per paramswitch line, the menu's
std::vector<int> g_paramSet;              // what each was last given: 0 off, 1 on, -1 never (worker only)
std::vector<std::vector<float>> g_paramOwn; // each line's parameters as the game had them (worker only)

// The parammultiplier lines: the engine's RPG parameters at their own values times the factor chosen (read when first
// changed), given back at the first factor, 1. Kept for the session by the game, as the paramswitch lines' values.
std::vector<float> g_multiplierSet;             // the factor each was last given, 1 (the game's own) at first (worker only)
std::vector<std::vector<float>> g_multiplierOwn; // each line's parameters as the game had them (worker only)
std::unique_ptr<xm::modules::FactorChoice[]> g_multiplierRows; // one per line, the factor chosen

// A line's search in the engine's library: its last failure, said once, and the wait before another try.
struct Attempt {
    static constexpr auto kRetryAfter = std::chrono::seconds(10); // a failed search reads the whole library: not at each pass
    std::string lastError;
    std::chrono::steady_clock::time_point nextTry;

    bool waits() const { return std::chrono::steady_clock::now() < nextTry; }
    void failed(const std::string& why)
    {
        sayChanged(lastError, why);
        nextTry = std::chrono::steady_clock::now() + kRetryAfter;
    }
};

// Where the engine keeps each RPG parameter of `keys` (key, anything pairs), all of them; none when one is not found,
// said once in the log for `label` and looked for again later (`attempt`).
template <class Keys>
std::vector<float*> rpgParams(const Keys& keys, const std::string& label, Attempt& attempt)
{
    for (const auto& pair : keys)
        xm::cry::rpgParam(pair.first); // each name's offset first: the structure may be found only through a later one
    std::vector<float*> where;
    for (const auto& pair : keys) {
        float* found = xm::cry::rpgParam(pair.first);
        if (!found) {
            attempt.failed(std::format("{}: parameter {} not found", label, pair.first));
            return {};
        }
        where.push_back(found);
    }
    sayChanged(attempt.lastError, "");
    return where;
}

void applyParamSwitches(const xm::cry::Manifest& manifest)
{
    static std::vector<Attempt> attempts(manifest.paramSwitches.size());
    for (std::size_t i = 0; i < manifest.paramSwitches.size(); ++i) {
        const int on = std::atomic_ref(g_paramSwitches[i]).load() ? 1 : 0;
        if ((!on && g_paramSet[i] < 0) || on == g_paramSet[i] || attempts[i].waits())
            continue;
        const xm::cry::ParamSwitch& line = manifest.paramSwitches[i];
        const std::vector<float*> where = rpgParams(line.values, line.label, attempts[i]);
        if (where.empty())
            continue; // tried again later: the switch shows what the player chose, not what the game has
        if (on) {
            if (g_paramOwn[i].empty())
                for (const float* found : where)
                    g_paramOwn[i].push_back(*found);
            for (std::size_t k = 0; k < where.size(); ++k)
                *where[k] = line.values[k].second;
        } else if (!g_paramOwn[i].empty()) {
            for (std::size_t k = 0; k < where.size(); ++k)
                *where[k] = g_paramOwn[i][k];
        }
        g_paramSet[i] = on;
    }
}

// ---- Timer holds (timerhold lines): native timed effects of the player kept from running out, once a second while on.

std::unique_ptr<bool[]> g_timerHolds; // one per timerhold line, the menu's

template <class T>
bool readNative(std::uintptr_t at, T& out)
{
    SIZE_T done = 0; // ReadProcessMemory: an address freed meanwhile fails rather than faults
    return at && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), &out, sizeof out, &done) && done == sizeof out;
}

// The line's effects of that owner held, on the game's thread (where none is freed under the walk); how many matched.
int holdTimers(const xm::cry::TimerHold& line, std::uint64_t owner)
{
    constexpr int kMostNodes = 200000; // a list longer than this is no list: a pointer misread
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleA(line.module.c_str()));
    std::uintptr_t manager = 0, head = 0, node = 0;
    if (!base || !readNative(base + line.offset, manager) || !readNative(manager + line.list, head) || !readNative(head, node))
        return -1;
    int matched = 0;
    for (int count = 0; node && node != head && count < kMostNodes; ++count) {
        std::uintptr_t object = 0, ownerObject = 0, kindObject = 0, next = 0;
        std::uint64_t id = 0;
        std::int32_t kind = 0;
        double duration = 0, elapsed = 0;
        if (!readNative(node, next))
            break;
        if (readNative(node + line.item, object) && readNative(object + line.ownerAt, ownerObject) &&
            readNative(ownerObject + line.ownerId, id) && id == owner && readNative(object + line.kindAt, kindObject) &&
            readNative(kindObject + line.kindField, kind) && kind == line.kind && readNative(object + line.duration, duration) &&
            readNative(object + line.elapsed, elapsed) && std::isfinite(duration) && duration > 0 && elapsed > 0 && elapsed < duration) {
            ++matched;
            const double zero = 0;
            SIZE_T done = 0;
            WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(object + line.elapsed), &zero, sizeof zero, &done);
        }
        node = next;
    }
    return matched;
}

void applyTimerHolds(const xm::cry::Manifest& manifest)
{
    static std::vector<std::uint64_t> owners(manifest.timerHolds.size()); // each line's owner id, asked again after a load
                                                                           // or while it matches nothing
    static std::vector<std::string> said(manifest.timerHolds.size());
    static auto next = std::chrono::steady_clock::now();
    static bool wasPlaying = false;
    const bool playing = g_playing.load();
    if (playing != std::exchange(wasPlaying, playing))
        std::ranges::fill(owners, 0); // a load: another character, maybe
    if (!playing || std::chrono::steady_clock::now() < next)
        return;
    next = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    for (std::size_t i = 0; i < manifest.timerHolds.size(); ++i) {
        if (!std::atomic_ref(g_timerHolds[i]).load())
            continue;
        const xm::cry::TimerHold& line = manifest.timerHolds[i];
        if (!owners[i]) {
            std::string out;
            if (lua(line.whose, out))
                owners[i] = xm::cry::lastHex(out);
            if (!owners[i]) {
                sayChanged(said[i], std::format("{}: no owner from its whose Lua ({})", line.label, out));
                continue;
            }
        }
        int matched = -1;
        xm::cry::runNative([&] { matched = holdTimers(line, owners[i]); });
        if (matched <= 0)
            owners[i] = 0; // nothing of that owner: asked again (a save loaded from another may have another character)
        sayChanged(said[i], matched < 0 ? std::format("{}: no list at {}+{:#x}", line.label, line.module, line.offset)
                                        : std::format("{}: holding the owner's effects ({} now)", line.label, matched > 0 ? "some" : "none"));
    }
}

// ---- Crosshairs (crosshair lines): a crosshair drawn by the overlay while the switch is on and the line's Lua true.

std::unique_ptr<bool[]> g_crosshairs;         // one per crosshair line, the menu's
std::atomic<bool> g_crosshairShown = false;   // one of them on and its Lua true, read by the overlay at each frame

// One crosshair line's switch on (the overlay registered then), any thread.
bool crosshairSwitchOn()
{
    for (std::size_t i = 0; i < g_manifest->crosshairs.size(); ++i)
        if (std::atomic_ref(g_crosshairs[i]).load())
            return true;
    return false;
}

void applyCrosshairs(const xm::cry::Manifest& manifest)
{
    constexpr auto kEvery = std::chrono::milliseconds(150); // a bow drawn shows its crosshair this soon
    static auto next = std::chrono::steady_clock::now();
    if (manifest.crosshairs.empty() || std::chrono::steady_clock::now() < next)
        return;
    next = std::chrono::steady_clock::now() + kEvery;
    bool shown = false;
    for (std::size_t i = 0; i < manifest.crosshairs.size() && !shown && g_playing.load(); ++i) {
        std::string out;
        shown = std::atomic_ref(g_crosshairs[i]).load() && lua(manifest.crosshairs[i].lua, out) && out == "true";
    }
    g_crosshairShown = shown;
}

// Each parammultiplier line given the factor chosen, once it changed: the parameters found as a paramswitch line's
// are, their own values read before the first change. A +lua line has no parameter: hold() runs it.
void applyParamMultipliers(const xm::cry::Manifest& manifest)
{
    static std::vector<Attempt> attempts(manifest.paramMultipliers.size());
    for (std::size_t i = 0; i < manifest.paramMultipliers.size(); ++i) {
        const xm::cry::ParamMultiplier& line = manifest.paramMultipliers[i];
        const float factor = g_multiplierRows[i].factor();
        if (!line.lua.empty() || factor == g_multiplierSet[i] || attempts[i].waits())
            continue;
        const std::vector<float*> where = rpgParams(line.keys, line.label, attempts[i]);
        if (where.empty())
            continue;
        std::vector<float>& own = g_multiplierOwn[i];
        if (own.empty())
            for (const float* found : where)
                own.push_back(*found);
        for (std::size_t k = 0; k < where.size(); ++k)
            *where[k] = line.keys[k].second ? own[k] / factor : own[k] * factor;
        g_multiplierSet[i] = factor;
    }
}

// A switch line's row, on its page.
void addSwitch(const PwHost* host, PwPage* page, std::size_t i)
{
    host->toggle(page, g_manifest->switches[i].label.c_str(), &g_switches[i]);
    host->describe(page, describedOr(g_manifest->switches[i].label, "Given to the game when switched, and again after each load."));
}

// A +place button: to where its Lua says, as to a saved position. No place now: said.
void goToPlace(const xm::cry::Line& line)
{
    onWorker([&line] {
        std::string out;
        ensureDefined(g_manifest->define);
        const auto place = lua(line.lua, out) ? xm::cry::parsePlace(out) : std::nullopt;
        if (!place) {
            say(std::format("{}: no place: {}", line.label, out));
            xm::modules::sayRefused(g_host, line.label);
            return;
        }
        xm::modules::positions::teleport({place->map, place->x, place->y, place->z}, line.label);
    });
}

// The call lines' buttons: each its Lua run when pressed.
void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::cry::Line>& calls)
{
    xm::modules::addActions(host, page, calls, worldNow,
                            [](const std::string& label) { return describedOr(label, xm::modules::kThroughFunction); },
                            [](const xm::cry::Line& line, bool again) {
        if (line.place)
            goToPlace(line);
        else
            runAction(line.lua, line.label, xm::modules::doneText(line.label, again));
    });
}

// ---- The levels page (the manifest's levels and level lines): a slider per level, the game's as last read. One the
// player moves is given to the game, then read back: a level the game refuses goes back to its own.
struct Level {
    float slider = 0;           // the menu's row (render thread); the worker writes it, as read, while the player leaves it
    std::optional<float> given; // what the worker last wrote in it: another value is the player's (worker only)
    bool known = false;         // the character has it: a row (under g_levelsLock)
    std::string title;          // the row's text: the line's answer, or its label (under g_levelsLock)
    std::string lastError;      // the line's, said when it changes (worker only)
};
std::mutex g_levelsLock;
std::unique_ptr<Level[]> g_levels; // one per level line

void fillLevels(PwPage* page, void*)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    g_host->decorate(page, "player", "");
    std::lock_guard lock(g_levelsLock);
    bool any = false;
    for (std::size_t i = 0; i < manifest.levels.size(); ++i) {
        Level& level = g_levels[i];
        if (!level.known)
            continue;
        any = true;
        g_host->slider(page, level.title.c_str(), &level.slider, 0, static_cast<float>(manifest.levelMost), 1);
        g_host->describe(page, describedOr(manifest.levels[i].label, "Right raises it; the game never lowers a level."));
    }
    if (!any)
        g_host->loading(page, g_ready ? "Reading the levels" : "Load a save first");
}

constexpr std::string_view kLevelError = "error: "; // a level line's answer when its Lua failed, its error after

// One chunk for every level line, its answers one per line: each line's Lua with {level} the slider's value when the
// player moved it (asked: what each slider holds now), nil to read; each in a pcall, one line's error leaving the
// others read.
std::string levelsChunk(const xm::cry::Manifest& manifest, const std::vector<float>& asked)
{
    std::string chunk = "local r = {}\n";
    for (std::size_t i = 0; i < manifest.levels.size(); ++i) {
        const bool moved = g_levels[i].given && asked[i] != *g_levels[i].given;
        const std::string value = moved ? std::to_string(static_cast<int>(std::lround(asked[i]))) : "nil";
        chunk += std::format("do local ok, v = pcall(function() {}\nend) r[{}] = ok and tostring(v) or \"{}\" .. tostring(v) end\n",
                             xm::syntax::fill(manifest.levels[i].lua, {{"level", value}}), i + 1, kLevelError);
    }
    return chunk + "return table.concat(r, \"\\n\")";
}

// Each level: the one the player moved given to the game, the others read, all in one chunk (one frame of the game's).
void readLevels(const xm::cry::Manifest& manifest)
{
    static std::string lastError; // said when it changes only
    if (manifest.levels.empty())
        return;
    std::vector<float> asked(manifest.levels.size());
    for (std::size_t i = 0; i < manifest.levels.size(); ++i)
        asked[i] = std::atomic_ref(g_levels[i].slider).load();
    const std::string chunk = levelsChunk(manifest, asked);
    std::string out;
    ensureDefined(manifest.define);
    if (!lua(chunk, out)) {
        sayChanged(lastError, "level lines: " + out);
        return;
    }
    std::istringstream answers(out);
    std::string answer;
    std::lock_guard lock(g_levelsLock);
    for (std::size_t i = 0; i < manifest.levels.size() && std::getline(answers, answer); ++i) {
        Level& level = g_levels[i];
        if (answer.starts_with(kLevelError))
            sayChanged(level.lastError, "level " + manifest.levels[i].label + ": " + answer.substr(kLevelError.size()));
        const auto read = xm::cry::parseLevel(answer);
        level.known = read.has_value();
        if (!read)
            continue;
        level.title = read->second.empty() ? manifest.levels[i].label : read->second;
        const auto now = static_cast<float>(read->first);
        // Written only if the player has not moved it meanwhile: that move is given at the next pass.
        if (float expected = asked[i]; std::atomic_ref(level.slider).compare_exchange_strong(expected, now))
            level.given = now;
    }
}

void addPlayerPage(const PwHost* host)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    PwPage* page = xm::modules::playerPage(host, manifest.game, manifest.sections);
    g_shown.add(host, page, manifest.shows);
    addCalls(host, page, manifest.calls);
    // Money: an amount, 1,000 at first, added at each Enter.
    if (!manifest.gold.empty()) {
        static const std::string label = xm::syntax::goldLabel(manifest.currency);
        xm::modules::addAmountRow(host, page, label.c_str(), xm::modules::gameFile("gold", manifest.exe), xm::modules::kFirstAmount,
                                  xm::syntax::goldHelp(manifest.currency), [](int count) {
            runAction(xm::syntax::fill(g_manifest->gold, {{"count", std::to_string(count)}}), label,
                      xm::syntax::goldNotice(g_manifest->currency, count));
        });
    }
    if (!manifest.levels.empty()) {
        g_levels = std::make_unique<Level[]>(manifest.levels.size());
        host->dynamic(page, manifest.levelPage.c_str(), fillLevels, nullptr);
    }
    // The switches, after what is done once: what keeps the character going (held values), what changes how the world
    // takes them (switch lines), then the game's own parameters (paramswitch lines).
    g_holding = std::make_unique<bool[]>(manifest.holds.size());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i) {
        const xm::cry::Line& hold = manifest.holds[i];
        if (hold.loot) // the Auto loot page's
            continue;
        if (hold.view) {
            xm::modules::addViewRow(host, hold.label, xm::modules::View::FirstPerson);
            continue;
        }
        // In English: the menu translates the phrase when it knows it, and keeps the player's choice under this name.
        const std::string text = hold.whole ? hold.label : "Infinite " + hold.label;
        PwPage* const where = hold.pausewand ? xm::modules::menuPage(host) : page;
        host->toggle(where, text.c_str(), &g_holding[i]);
        host->describe(where, describedOr(text, hold.whole ? xm::modules::kGameKeepsLine
                                                           : xm::later("Keeps {} at its maximum.", hold.label).c_str()));
    }
    for (std::size_t i = 0; i < manifest.switches.size(); ++i)
        if (manifest.switches[i].onPlayerPage)
            addSwitch(host, page, i);
    const auto addSwitches = [&](const auto& lines, bool* switches, const char* fallback) {
        for (std::size_t i = 0; i < lines.size(); ++i) {
            host->toggle(page, lines[i].label.c_str(), &switches[i]);
            host->describe(page, describedOr(lines[i].label, fallback));
        }
    };
    addSwitches(manifest.paramSwitches, g_paramSwitches.get(), "The game's own parameters, as a mod of its tables sets them: given back when switched off.");
    addSwitches(manifest.crosshairs, g_crosshairs.get(), "A dot at the screen's centre while you aim.");
    addSwitches(manifest.timerHolds, g_timerHolds.get(), "Kept from running out while on, after each load too.");
    for (std::size_t i = 0; i < manifest.paramMultipliers.size(); ++i) {
        const xm::cry::ParamMultiplier& line = manifest.paramMultipliers[i];
        PwPage* const where = line.pausewand ? xm::modules::menuPage(host) : page;
        g_multiplierRows[i].add(host, where, line.label, line.factors);
        host->describe(where, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

// ---- World page: the game's speed, and positions saved and gone back to (the manifest's speed, position and teleport
// lines). The same rows, texts and file as an Unreal game's.

float g_speed = xm::modules::kSpeedNormal; // the menu keeps the player's choice
xm::modules::GivenChoice g_speedGiven;     // the worker's

void applySpeed(const xm::cry::Manifest& manifest)
{
    if (manifest.speed.empty())
        return;
    const float speed = xm::modules::speedWanted(g_host, g_speed);
    std::string out;
    if (!g_speedGiven.give(speed, xm::modules::kSpeedNormal,
                           [&] { return lua(xm::syntax::fill(manifest.speed, {{"speed", xm::modules::speedValue(speed)}}), out); }))
        say("speed line: " + out);
}

// A console command's Lua (a command line's, a +console switch's), as the game's own console runs it.
std::string consoleChunk(const std::string& command)
{
    std::string quoted;
    for (const char c : command) {
        if (c == '\\' || c == '"')
            quoted += '\\';
        quoted += c;
    }
    // The engine refuses a cheat-protected command silently: dev mode checked first, so that a flag not set (a game
    // updated since) is said as a refusal rather than a success.
    return "if not System.IsDevModeEnable() then error('the engine\\'s dev mode is off') end System.ExecuteCommand(\"" + quoted + "\")";
}

void applySwitches(const xm::cry::Manifest& manifest)
{
    static std::vector<Attempt> attempts(manifest.switches.size());
    for (std::size_t i = 0; i < manifest.switches.size(); ++i) {
        const int on = std::atomic_ref(g_switches[i]).load() ? 1 : 0;
        // Off and never given: the game's own state left alone. Given already and not to give again: nothing to do.
        if ((!on && g_switchesSet[i] < 0) || (on == g_switchesSet[i] && !g_switchesAgain[i]) || attempts[i].waits())
            continue;
        std::string out;
        const xm::cry::Line& line = manifest.switches[i];
        if (line.object)
            out = xm::cry::holdObject(line.object->name, line.object->offset, on ? std::optional(line.object->value) : std::nullopt);
        else if (line.flag)
            out = xm::cry::setFlag(line.flag->name, line.flag->ask, line.flag->set, line.lua, on);
        const bool searched = line.object || line.flag; // the engine's library searched: "" once done
        const bool given = searched       ? out.empty()
                           : line.console ? xm::cry::run(consoleChunk(on ? line.lua : line.off), out, kActionWaitMs, true)
                                          : lua(xm::syntax::fill(line.lua, {{"on", on ? "true" : "false"}}), out);
        if (given) {
            g_switchesSet[i] = on;
            g_switchesAgain[i] = false;
            sayChanged(attempts[i].lastError, "");
        } else if (searched) {
            attempts[i].failed(line.label + ": " + out);
        } else {
            sayChanged(attempts[i].lastError, line.label + ": " + out);
        }
    }
}

// After a load (or what may be one: no answer), what the game forgets is given again.
void giveAgain()
{
    g_speedGiven.again();
    for (std::size_t i = 0; i < g_switchesSet.size(); ++i)
        g_switchesAgain[i] = g_switchesSet[i] == 1;
}

// ---- Saved positions (common/positions): the character's place by the position line, set by the teleport line.
// On the worker; the place is read on the Map tab's thread too.

std::optional<xm::modules::positions::Place> characterPlace()
{
    std::string out;
    thread_local std::string lastError; // said when it changes: the map reads the place four times a second
    sayChanged(lastError, lua(g_manifest->position, out) ? std::string() : "position line: " + out);
    const auto place = xm::cry::parsePlace(out);
    if (!place)
        return std::nullopt;
    return xm::modules::positions::Place{place->map, place->x, place->y, place->z};
}

// Where Fly holds the character (driveFly's, and a teleport's: else Fly's next move takes it back), under g_flyLock.
std::mutex g_flyLock;
std::array<float, 3> g_flyPlace{};

bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    if (!lua(xm::syntax::fill(g_manifest->teleport, xm::modules::positions::coordinates(place)), why))
        return false;
    const std::lock_guard lock(g_flyLock);
    g_flyPlace = {static_cast<float>(place.x), static_cast<float>(place.y), static_cast<float>(place.z)};
    return true;
}

// A command line's button: its console command run with the engine's dev mode on.
void addCommands(const PwHost* host, PwPage* page, const std::vector<xm::cry::Line>& commands)
{
    xm::modules::addActions(host, page, commands, worldNow,
                            [](const std::string& label) { return describedOr(label, xm::modules::kThroughConsole); },
                            [](const xm::cry::Line& line, bool again) {
        runAction(consoleChunk(line.lua), line.label, xm::modules::doneText(line.label, again), true);
    });
}

// ---- Free camera (the freecamera line): the view put where the module drives it, from its own thread about 60 times a
// second while the game is in front and the menu closed. It starts where the camera line says the view is; the mouse or
// the arrows turn it, the player's own movement keys move it (jump up, crouch down, sprint faster). The game gets neither
// keyboard nor mouse meanwhile. A load takes the view back: the switch goes off.

namespace freecam = xm::modules::freecam; // the controls, shared with the other kits' free cameras

bool g_freeCamera = false; // the menu's switch (read through atomic_ref)
bool g_fly = false;        // the Fly switch (read through atomic_ref): the two exclude each other

// Where the free camera is and looks, in degrees as freecam counts them.
struct CameraView {
    float x = 0, y = 0, z = 0, yaw = 0, pitch = 0;
};

// A file's whole text, "" when it cannot be read.
std::string fileText(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The keyboard keys of each superaction as the game binds them: its defaults (the freecamera line's keys=, a file in a
// pak), then the player's own (saved=, a profile under Saved Games); none without them, or when the defaults cannot be
// read (said in the log).
std::optional<std::map<std::string, std::vector<std::string>>> gameBindings()
{
    const xm::cry::Manifest& manifest = *g_manifest;
    if (manifest.freeCameraKeys.empty())
        return std::nullopt;
    const std::size_t split = manifest.freeCameraKeys.find(".pak:") + 4; // the parser checked it is there
    xm::cry::Pak pak;
    std::string error;
    const auto defaults = pak.open(xm::modules::besideExecutable(manifest.freeCameraKeys.substr(0, split)), error)
                              ? pak.read(manifest.freeCameraKeys.substr(split + 1))
                              : std::nullopt;
    PWSTR saved = nullptr;
    std::string own;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &saved)))
        own = xm::cry::profileKeybinds(fileText(std::filesystem::path(saved) / std::filesystem::path(manifest.freeCameraSaved)));
    CoTaskMemFree(saved);
    if (!defaults) {
        say("free camera: the game's bindings not read (" + error + "), keys by position");
        return std::nullopt;
    }
    return xm::cry::keybinds(*defaults, own);
}

// The player's movement keys (gameBindings) placed on the game window's layout: CryEngine names a key by its place, the
// same key on QWERTY and AZERTY. Keys by position without the bindings. Said in the log.
freecam::Keys movementKeys(HWND window)
{
    const auto bindings = gameBindings();
    if (!bindings)
        return {};
    const auto& bound = *bindings;
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window, nullptr));
    const auto keysOf = [&](const char* superaction) {
        std::vector<int> keys;
        const auto found = bound.find(superaction);
        for (const std::string& name : found == bound.end() ? std::vector<std::string>{} : found->second)
            if (const unsigned scan = xm::cry::keyScanCode(name))
                keys.push_back(static_cast<int>(MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout)));
        return keys;
    };
    freecam::Keys keys{keysOf("up"), keysOf("down"), keysOf("left"), keysOf("right"), keysOf("jump"), keysOf("toggle_crouch"), keysOf("sprint")};
    say(std::format("free camera: the player's keys ({} forward, {} up, {} down, {} faster{})", keys.forward.size(), keys.up.size(),
                    keys.down.size(), keys.fast.size(), keys.directions() ? "" : "; some direction unbound: keys by position"));
    return keys;
}

// The view where the camera line says the game's camera is; none when it gives none.
std::optional<CameraView> cameraNow()
{
    std::string out;
    const auto view = lua(g_manifest->camera, out) ? xm::cry::parseView(out) : std::nullopt;
    if (!view)
        return std::nullopt;
    const double* ahead = view->ahead; // freecam's view looks along +y at yaw 0, turning left as it grows, z up
    return CameraView{static_cast<float>(view->place[0]), static_cast<float>(view->place[1]), static_cast<float>(view->place[2]),
                      static_cast<float>(std::atan2(-ahead[0], ahead[1]) / freecam::kRadiansPerDegree),
                      static_cast<float>(std::asin(std::clamp(ahead[2], -1.0, 1.0)) / freecam::kRadiansPerDegree)};
}

// A line's part before " / " (`second` false) or after it: the freecamera line's (puts the view somewhere / gives it
// back) or the fly line's (takes off / lands).
std::string partOf(const std::string& line, bool second)
{
    const std::size_t split = line.find(" / "); // the parser checked it is there
    return second ? line.substr(split + 3) : line.substr(0, split);
}

// The view put at `view`, unless the game stalled since `stalls`; its error said once in the log.
void placeCamera(const CameraView& view, unsigned stalls, std::string& lastError)
{
    const freecam::Axes axes = freecam::axesOf(view.yaw, view.pitch);
    const auto number = [](float value) { return std::format("{}", value); };
    std::string out;
    const bool placed = xm::cry::runBefore(stalls, xm::syntax::fill(partOf(g_manifest->freeCamera, false), {{"x", number(view.x)}, {"y", number(view.y)}, {"z", number(view.z)},
                                                                    {"dx", number(axes.ahead[0])}, {"dy", number(axes.ahead[1])},
                                                                    {"dz", number(axes.ahead[2])}}),
                            out);
    if (placed || xm::cry::stalls() == stalls) // else its driver gives the view back at its next frame
        sayChanged(lastError, placed ? "" : "freecamera line: " + out);
}

// The switch off by the module itself, the player told why.
void dropFreeCamera(const std::string& why, const char* said)
{
    std::atomic_ref(g_freeCamera).store(false);
    say("Free camera off: " + why);
    g_host->notify(xm::tr(said));
}

// The Fly switch off by the module itself, `why` in the log.
void dropFly(const std::string& why)
{
    std::atomic_ref(g_fly).store(false);
    say("Fly off: " + why);
}

void driveFreeCamera()
{
    bool driven = false; // the view the module's, the keyboard and mouse held
    unsigned stalls = 0; // the game's stalls when it was taken
    CameraView view;
    freecam::Keys keys;
    std::string lastError;
    const auto giveBack = [&] {
        std::string out;
        if (!lua(partOf(g_manifest->freeCamera, true), out))
            say("freecamera line: " + out);
        freecam::giveInputBack(*g_host);
        driven = false;
    };
    freecam::Frames frames;
    for (;;) {
        const float seconds = frames.next();
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const auto window = static_cast<HWND>(g_host->window());
        const bool wanted = std::atomic_ref(g_freeCamera).load();
        if (driven && (!g_playing.load() || xm::cry::stalls() != stalls)) { // a load: the game's own view comes back
            giveBack();
            dropFreeCamera("a load", freecam::kTakenBack);
            continue;
        }
        if (wanted && !driven && g_playing.load()) {
            stalls = xm::cry::stalls(); // before the view is read: a load meanwhile makes it an old one
            const auto start = cameraNow();
            if (!start) {
                dropFreeCamera("the camera line gave no view", freecam::kNotAvailable);
                continue;
            }
            if (std::atomic_ref(g_fly).exchange(false)) // the flight lands at its driver's next frame
                g_host->notify(xm::tr(freecam::kFlyOff));
            view = *start;
            keys = movementKeys(window);
            freecam::takeInput(*g_host);
            driven = true;
            placeCamera(view, stalls, lastError);
            continue;
        }
        if (!wanted && driven)
            giveBack();
        if (!driven || g_host->menuOpen() || !xm::gameInFront(window))
            continue;
        const freecam::Motion motion = freecam::heldMotion(window, keys);
        if (!motion.any(dx, dy))
            continue;
        freecam::moveView(view, motion, dx, dy, seconds);
        placeCamera(view, stalls, lastError);
    }
}

// ---- Fly (the fly line, with the position, teleport and camera lines): the character held in the air and moved from its
// own thread about 60 times a second where the player's keys take it, along the view across the ground, jump up, crouch
// down, sprint faster. The mouse stays the game's. A load lands it; the free camera and flying exclude each other.

void driveFly()
{
    bool flying = false;
    unsigned stalls = 0; // the game's stalls when it took off
    freecam::Keys keys;
    std::string lastError;
    const auto run = [&](const std::string& chunk) {
        std::string out;
        const bool done = lua(chunk, out);
        sayChanged(lastError, done ? "" : "fly line: " + out);
        return done;
    };
    const auto land = [&] {
        run(partOf(g_manifest->fly, true));
        flying = false;
    };
    freecam::Frames frames;
    for (;;) {
        const float seconds = frames.next();
        const auto window = static_cast<HWND>(g_host->window());
        const bool wanted = std::atomic_ref(g_fly).load();
        if (flying && !g_playing.load()) { // a load: on the ground again
            land();
            dropFly("a load");
            continue;
        }
        if (flying && xm::cry::stalls() != stalls) { // maybe a load within the region, maybe a long hitch: off again from where it is now
            land();
            if (!g_playing.load()) {
                dropFly("a load");
                continue;
            }
        }
        if (wanted && !flying && g_playing.load()) {
            if (std::atomic_ref(g_freeCamera).exchange(false)) // its driver gives the view back at its next frame
                g_host->notify(xm::tr(freecam::kOffToFly));
            stalls = xm::cry::stalls();
            std::string out;
            const auto at = lua(g_manifest->position, out) ? xm::cry::parsePlace(out) : std::nullopt;
            if (!at || !run(partOf(g_manifest->fly, false))) {
                dropFly("its place could not be read, or it could not take off");
                continue;
            }
            {
                const std::lock_guard lock(g_flyLock);
                g_flyPlace = {static_cast<float>(at->x), static_cast<float>(at->y), static_cast<float>(at->z)};
            }
            keys = movementKeys(window);
            flying = true;
            continue;
        }
        if (!wanted && flying)
            land();
        if (!flying || g_host->menuOpen() || !xm::gameInFront(window))
            continue;
        const freecam::Motion motion = freecam::heldMotion(window, keys);
        if (!motion.forward && !motion.side && !motion.up)
            continue; // held where it is: the game lets it float
        const auto view = cameraNow();
        if (!view)
            continue;
        const freecam::Axes ground = freecam::axesOf(view->yaw, 0); // along the view across the ground, and its right
        std::array<float, 3> place;
        {
            const std::lock_guard lock(g_flyLock);
            freecam::flyBy(g_flyPlace, motion, ground.ahead, ground.right, seconds);
            place = g_flyPlace;
        }
        std::string out;
        const bool moved = xm::cry::runBefore(stalls, xm::syntax::fill(g_manifest->teleport, {{"x", std::format("{}", place[0])},
                                                                                             {"y", std::format("{}", place[1])},
                                                                                             {"z", std::format("{}", place[2])}}), out);
        if (moved || xm::cry::stalls() == stalls) // else it lands at the next frame
            sayChanged(lastError, moved ? "" : "fly line: " + out);
    }
}

void addWorldPage(const PwHost* host)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    if (manifest.speed.empty() && manifest.position.empty() && manifest.worldCalls.empty() && manifest.commands.empty() &&
        manifest.freeCamera.empty() && manifest.fly.empty() && std::ranges::all_of(manifest.switches, &xm::cry::Line::onPlayerPage))
        return;
    PwPage* world = xm::modules::worldPage(host, manifest.sections);
    if (!manifest.speed.empty())
        xm::modules::addSpeedRow(host, world, &g_speed);
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, xm::modules::gameFile("teleport", manifest.exe),
                                    {characterPlace, moveCharacter, onWorker});
    }
    if (!manifest.freeCamera.empty()) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, describedOr("Free camera", freecam::kLine));
    }
    if (!manifest.fly.empty()) {
        host->toggle(world, "Fly", &g_fly);
        host->describe(world, describedOr("Fly", freecam::kFlyLine));
    }
    // What is done once, then the switches.
    addCalls(host, world, manifest.worldCalls);
    addCommands(host, world, manifest.commands);
    for (std::size_t i = 0; i < manifest.switches.size(); ++i)
        if (!manifest.switches[i].onPlayerPage)
            addSwitch(host, world, i);
}

// ---- The Pausewand page's Field of view (the manifest's fov and setfov lines, common/fov): degrees added to the game's
// own view.


// The fov line's answer, a view in degrees; nullopt for anything else (nil while the camera is not made yet).
std::optional<double> viewDegrees(const std::string& text)
{
    double degrees = 0;
    namespace fov = xm::modules::fov;
    if (!xm::readNumber(text, degrees) || !std::isfinite(degrees) || degrees <= fov::kLeast ||
        degrees >= fov::kMost)
        return std::nullopt;
    return degrees;
}

// On the worker, at each pass. Nothing is written while the choice is +0° and nothing was added before.
void holdFieldOfView(const xm::cry::Manifest& manifest)
{
    static xm::modules::fov::Holder holder;
    static std::string lastError;
    if (manifest.fov.empty())
        return;
    const std::string error = holder.hold(
        xm::modules::fov::chosen(),
        [&](std::string& why) -> std::optional<double> {
            std::string out;
            if (!lua(manifest.fov, out)) {
                why = "fov line: " + out;
                return std::nullopt;
            }
            const auto degrees = viewDegrees(out);
            if (!degrees)
                why = "fov line: not a view in degrees: " + out;
            return degrees;
        },
        [&](double degrees, std::string& why) {
            std::string out;
            const bool done = lua(xm::syntax::fill(manifest.setFov, {{"degrees", std::format("{:.4f}", degrees)}}), out);
            if (!done)
                why = "setfov line: " + out;
            return done;
        });
    sayChanged(lastError, error);
}

// ---- Inventory

struct Item {
    std::string key, title, group, description, icon, weight, price;
    int count = 0;
};

// The Auto loot page (the hold lines with loot=), and the catalog's items as its rules see them, by key (worker only).
xm::modules::AutoLootPage g_autoLoot;
std::atomic<bool> g_lootAround = false; // its button pressed, for the worker
struct LootKind {
    std::string type;
    std::optional<float> value, weight;
};
std::unordered_map<std::string, LootKind> g_lootKinds;

std::mutex g_itemsLock;
std::vector<Item> g_carried, g_catalog;   // as last read, for the grids
std::vector<Item> g_carriedShown, g_catalogShown; // what each grid's tiles were filled from (render thread)
bool g_catalogRead = false, g_carriedRead = false;
xm::modules::GridRefresh g_carriedRefresh; // the items carried, read again while a grid wants them

using xm::modules::nowMs;

// The lines the manifest's carried and catalog Lua return: key, title, group, quantity, description, icon, weight,
// price, split by tabs; "\n" in a description is a line break.
std::vector<Item> parseItems(const std::string& text)
{
    std::vector<Item> items;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::vector<std::string> fields;
        std::size_t at = 0;
        for (std::size_t tab; (tab = line.find('\t', at)) != std::string::npos; at = tab + 1)
            fields.push_back(line.substr(at, tab - at));
        fields.push_back(line.substr(at));
        if (fields.size() < 3 || fields[0].empty())
            continue;
        fields.resize(8);
        Item item{fields[0], fields[1], fields[2], fields[4], fields[5], fields[6], fields[7]};
        item.count = std::atoi(fields[3].c_str());
        for (std::size_t n; (n = item.description.find("\\n")) != std::string::npos;)
            item.description.replace(n, 2, "\n");
        items.push_back(std::move(item));
    }
    return items;
}

// The items' and summons' pictures, from the game's pak (the manifest's pictures line), decoded on the worker, by their
// icon names or picture paths.
xm::modules::pictures::Store g_pictures;

// Every picture the items name, read and decoded once: the catalog's (which holds what is carried).
void loadPicturesFrom(const std::vector<Item>& items);

// On a thread of its own: whatever happens there (a damaged pak), the game goes on without pictures.
void loadPictures(const std::vector<Item>& items)
{
    try {
        loadPicturesFrom(items);
    } catch (const std::exception& error) {
        say(std::string("pictures not read: ") + error.what());
    }
}

// The pictures line's pak, opened: false (and said) when it cannot be.
bool openIcons(xm::cry::Pak& pak)
{
    std::string error;
    if (!pak.open(xm::modules::besideExecutable(g_manifest->icons->pak), error)) {
        say("pictures: " + error);
        return false;
    }
    return true;
}

// The picture at `path` in the pak, decoded; empty with `error` when not (missing, not read).
std::vector<std::uint8_t> readPicture(xm::cry::Pak& pak, const std::string& path, int& width, int& height, std::string& error)
{
    if (const auto file = pak.read(path))
        return xm::cry::decodeDds(*file, width, height, error);
    error = "not in the pak";
    return {};
}

void loadPicturesFrom(const std::vector<Item>& items)
{
    const xm::cry::Icons& icons = *g_manifest->icons;
    xm::cry::Pak pak;
    std::string error;
    if (!openIcons(pak))
        return;
    std::vector<std::string> names;
    {
        std::unordered_set<std::string> seen;
        for (const Item& item : items)
            if (!item.icon.empty() && seen.insert(item.icon).second)
                names.push_back(item.icon);
    }
    g_pictures.expect(names.size());
    for (const std::string& name : names) {
        int width = 0, height = 0;
        error.clear();
        std::vector<std::uint8_t> rgba = readPicture(pak, icons.prefix + name + icons.suffix, width, height, error);
        g_pictures.add(name, std::move(rgba), width, height, error);
    }
    say("pictures: " + g_pictures.tally());
}

// Items sharing a title (an armor's variants) told apart: "Title (2)", numbered in the order of their keys, the same in
// both grids and from one session to the next. The grid keeps what is checked by title: without this, checking one
// checked them all. Made with the catalog, on the worker.
std::unordered_map<std::string, std::string> g_labels; // key -> label, for the items whose title is shared

std::unordered_map<std::string, std::string> labelsOf(const std::vector<Item>& catalog)
{
    std::unordered_map<std::string, std::vector<const Item*>> byTitle;
    for (const Item& item : catalog)
        byTitle[item.title].push_back(&item);
    std::unordered_map<std::string, std::string> labels;
    for (auto& [title, items] : byTitle) {
        if (items.size() < 2)
            continue;
        std::ranges::sort(items, {}, &Item::key);
        for (std::size_t i = 0; i < items.size(); ++i)
            labels[items[i]->key] = std::format("{} ({})", title, i + 1);
    }
    return labels;
}

// The items with their labels for titles: what a grid shows. Under g_itemsLock.
std::vector<Item> labelled(std::vector<Item> items)
{
    for (Item& item : items)
        if (const auto found = g_labels.find(item.key); found != g_labels.end())
            item.title = found->second;
    return items;
}

// The text beside a tile: weight and value, then the game's description.
std::string described(const Item& item)
{
    return xm::modules::itemDetails(item.weight, item.price, item.description);
}

void fillCarried(PwPage* page, void*)
{
    g_carriedRefresh.ask();
    {
        std::lock_guard lock(g_itemsLock);
        if (!g_carriedRead) {
            xm::modules::showReading(g_host, page, "inventory", g_ready ? "Reading the items carried" : "Load a save first");
            return;
        }
        g_carriedShown = labelled(g_carried);
    }
    xm::modules::showItems(g_host, page, g_pictures, "inventory", xm::later("Items carried: {}", g_carriedShown.size()), g_carriedShown,
                           [](const Item& item) {
                               return xm::modules::ItemTile{item.title, item.group, xm::modules::tileCount(item.count), described(item), item.icon};
                           });
}

void fillCatalog(PwPage* page, void*)
{
    std::unordered_map<std::string, int> carried;
    {
        std::lock_guard lock(g_itemsLock);
        if (!g_catalogRead) {
            xm::modules::showReading(g_host, page, "add", g_ready ? "Reading the catalog" : "Load a save first");
            return;
        }
        if (g_catalogShown.size() != g_catalog.size())
            g_catalogShown = labelled(g_catalog);
        for (const Item& item : g_carried)
            carried[item.key] += item.count;
    }
    g_carriedRefresh.ask(); // the quantities carried, beside the catalog's tiles
    xm::modules::showItems(g_host, page, g_pictures, "add", xm::later("Items in the catalog: {}", g_catalogShown.size()), g_catalogShown,
                           [&](const Item& item) {
                               const auto found = carried.find(item.key);
                               return xm::modules::ItemTile{item.title, item.group, xm::modules::tileCount(found == carried.end() ? 0 : found->second),
                                                            described(item), item.icon};
                           });
}

// The give or remove line, on the items picked; the carried list read again right after. `done` says one done ("Added
// {}", its title and quantity in place).
void act(const std::vector<Item>& shown, const std::string& line, const char* what, const char* done, const size_t* tiles, size_t count,
         int quantity)
{
    if (!g_ready) { // said once, not once per tile
        xm::modules::sayNoSave();
        return;
    }
    // One chunk per item: one the game refuses leaves the others done.
    const int n = std::max(quantity, 1);
    xm::modules::eachPicked(tiles, count, shown, [&](const Item& item) {
        runAction(xm::syntax::fill(line, {{"key", item.key}, {"count", std::to_string(n)}}), what, xm::trf(done, xm::modules::counted(item.title, n)));
    });
    g_carriedRefresh.ask();
}

// ---- Summon page (the manifest's creature lines): creatures made where the player looks, as the engine's own spawners
// make theirs, so that their AI runs; the same grid as an Unreal game's.

std::mutex g_summonLock;
std::vector<std::vector<std::string>> g_summoned; // per creature line: the names of the creatures made (under g_summonLock)
std::unordered_map<std::string, std::uintptr_t> g_classes; // entity class name -> its class (worker only)
constexpr float kSummonAhead = 8;   // metres ahead of the player
constexpr int kTurnTries = 10;              // the creatures made looked for this many times, kTurnWait apart, to face the player
constexpr auto kTurnWait = std::chrono::milliseconds(100); // the engine makes them at its next frames
std::vector<std::string> g_strayProbes;  // class probes whose removal got no answer, removed again later (worker only)

// A class probe removed by its name; false when the game did not answer (a loading screen).
bool removeProbe(const std::string& probe)
{
    std::string out;
    return lua(std::format("local e = System.GetEntityByName('{}') if e then System.RemoveEntity(e.id) end", probe), out);
}

void sayCannotSummon(const xm::cry::Summon& what)
{
    g_host->notify(xm::trf("{} cannot be summoned", xm::tr(what.title.c_str())).c_str());
}

// The engine's class named `name`, read from an entity of it made for the purpose, kept until read (a game's own may go
// meanwhile), then removed by its id.
std::uintptr_t entityClass(const std::string& name)
{
    if (const auto found = g_classes.find(name); found != g_classes.end())
        return found->second;
    static int probes = 0;
    const std::string probe = std::format("PausewandClassProbe_{}", ++probes);
    std::string out;
    const std::string chunk = std::format(
        "local p = player:GetWorldPos()\n"
        "local e = System.SpawnEntity({{class = '{0}', name = '{1}', position = {{x = p.x, y = p.y, z = p.z - 500}}}})\n"
        "return e and tostring(e.__this) or ''", name, probe);
    std::uintptr_t found = 0;
    if (lua(chunk, out))
        found = xm::cry::entityClassOf(xm::cry::lastHex(out));
    if (!removeProbe(probe))
        g_strayProbes.push_back(probe);
    if (found)
        g_classes[name] = found;
    return found;
}

// The creatures just made turned toward the player, each once the engine has made it: made facing the way the player
// looks, they had their back to him and did not see him (a bandit stood there, 2026-12-12). Those not there after the
// tries are left as made.
void faceThePlayer(std::vector<std::string> names)
{
    std::string out;
    for (int tries = 0; tries < kTurnTries && !names.empty(); ++tries) {
        std::vector<std::string> later; // not made yet: tried again after kTurnWait
        for (const std::string& name : names) {
            // Its angles set (yaw only: upright), not a direction vector: one that long left the creature's body broken.
            if (!lua(std::format("local e = System.GetEntityByName('{}') if not e then return 'later' end local p, q = player:GetWorldPos(), "
                                 "e:GetWorldPos() e:SetWorldAngles({{x = 0, y = 0, z = math.atan2(q.x - p.x, p.y - q.y)}}) return 'turned'", name),
                     out))
                return; // no answer (a loading screen): each further try would wait its timeout
            if (out != "turned")
                later.push_back(name);
        }
        names = std::move(later);
        if (!names.empty())
            std::this_thread::sleep_for(kTurnWait);
    }
}

// `count` creatures of a creature line, side by side where the player looks, on the ground, facing the player.
void summon(std::size_t line, int count)
{
    const xm::cry::Summon& what = g_manifest->summons[line];
    const bool spawns = xm::cry::spawnFound(); // checked first: no probe made for nothing
    const std::uintptr_t klass = spawns ? entityClass(what.entityClass) : 0;
    if (!klass) {
        say(std::format("summon {}: {}", what.title, spawns ? "no class " + what.entityClass : "the engine's spawn request was not found"));
        sayCannotSummon(what);
        return;
    }
    std::string out;
    const std::string places = std::format(
        "local p, d = player:GetWorldPos(), player:GetWorldDir() local o = {{}}\n"
        "for k = 0, {0} - 1 do local side = (k - ({0} - 1) / 2) * {2}\n"
        "  local x, y = p.x + {1} * d.x - side * d.y, p.y + {1} * d.y + side * d.x\n"
        "  o[#o + 1] = string.format('%f %f %f', x, y, System.GetTerrainElevation({{x = x, y = y, z = 0}}) + 0.2) end\n"
        "return table.concat(o, ';')", count, kSummonAhead, xm::modules::kSummonSpacing);
    if (!lua(places, out)) {
        say("summon: " + out);
        sayCannotSummon(what);
        return;
    }
    // This session's mark in the names: a save may keep creatures named by an earlier one.
    static const auto session = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    static int number = 0;
    int made = 0;
    std::vector<std::string> names; // this press's, to be turned
    std::istringstream list(out);
    for (std::string place; std::getline(list, place, ';');) {
        float x = 0, y = 0, z = 0;
        if (std::istringstream numbers(place); !(numbers >> x >> y >> z))
            continue;
        const std::string name = std::format("PausewandSummoned_{}_{}_{}", session, line, ++number);
        if (const std::string error = xm::cry::spawnLikeSpawners(klass, what.soul, x, y, z, name); !error.empty()) {
            say(std::format("summon {}: {}", what.title, error));
            continue;
        }
        // Kept once the engine took it: a name gone by Remove's time is skipped there.
        std::lock_guard lock(g_summonLock);
        g_summoned[line].push_back(name);
        names.push_back(name);
        ++made;
    }
    faceThePlayer(std::move(names));
    if (made == 0) {
        sayCannotSummon(what);
        return;
    }
    const std::string title = xm::tr(what.title.c_str());
    g_host->notify(xm::trf("Summoned: {}", xm::modules::counted(title, made)).c_str());
}

// The last `count` creatures of a creature line made, removed, newest first (those the game removed already, skipped).
void unsummon(std::size_t line, int count)
{
    std::vector<std::string> names;
    {
        std::lock_guard lock(g_summonLock);
        auto& made = g_summoned[line];
        const auto from = made.end() - std::min<std::ptrdiff_t>(count, std::ssize(made));
        names.assign(std::make_reverse_iterator(made.end()), std::make_reverse_iterator(from));
        made.erase(from, made.end());
    }
    int removed = 0;
    std::vector<std::string> unanswered; // kept for the next Remove: the game did not answer (a loading screen)
    std::string out;
    for (const std::string& name : names) {
        if (!lua(std::format("local e = System.GetEntityByName('{}') if not e then return 'gone' end System.RemoveEntity(e.id) return 'removed'", name), out))
            unanswered.push_back(name);
        else if (out == "removed")
            ++removed;
    }
    if (!unanswered.empty()) {
        std::lock_guard lock(g_summonLock);
        g_summoned[line].insert(g_summoned[line].end(), unanswered.begin(), unanswered.end());
    }
    if (removed == 0)
        return;
    const std::string title = xm::tr(g_manifest->summons[line].title.c_str());
    g_host->notify(xm::trf("Removed {}", xm::modules::counted(title, removed)).c_str());
}

// The creatures still in the world, from what the page counts: those despawned or gone with a load, dropped (a body
// stays counted, for Remove to take away).
void pruneSummoned()
{
    std::erase_if(g_strayProbes, removeProbe);
    std::vector<std::string> names;
    {
        std::lock_guard lock(g_summonLock);
        for (const auto& line : g_summoned)
            names.insert(names.end(), line.begin(), line.end());
    }
    if (names.empty())
        return;
    std::string chunk = "local alive = {}\n";
    for (const std::string& name : names)
        chunk += std::format("do local e = System.GetEntityByName('{0}') if e then alive[#alive + 1] = '{0}' end end\n", name);
    chunk += "return table.concat(alive, ';')";
    std::string out;
    if (!lua(chunk, out))
        return; // no answer: kept as they are
    std::unordered_set<std::string> alive;
    std::istringstream list(out);
    for (std::string name; std::getline(list, name, ';');)
        alive.insert(name);
    std::lock_guard lock(g_summonLock);
    for (auto& line : g_summoned)
        std::erase_if(line, [&](const std::string& name) { return !alive.contains(name) && std::ranges::find(names, name) != names.end(); });
}

void fillSummons(PwPage* page, void*)
{
    std::lock_guard lock(g_summonLock);
    std::size_t alive = 0;
    for (std::size_t i = 0; i < g_manifest->summons.size(); ++i) {
        const xm::cry::Summon& what = g_manifest->summons[i];
        const std::size_t made = g_summoned[i].size();
        alive += made;
        g_host->tile(page, xm::tr(what.title.c_str()), xm::tr(what.group.c_str()), xm::modules::tileCount(static_cast<long long>(made)).c_str(), "", false);
        g_pictures.show(g_host, page, what.picture);
        g_host->describe(page, xm::tr(describedOr(what.title, "Comes where you look, made as the game's own creatures are: their own behavior.")));
    }
    g_host->decorate(page, "summon", xm::later("Creatures summoned: {}", alive).c_str());
}

// The summons' pictures, read on a thread of their own: the tiles show them once there.
void loadSummonPictures()
{
    try {
        xm::cry::Pak pak;
        if (!openIcons(pak))
            return;
        for (const xm::cry::Summon& what : g_manifest->summons) {
            if (what.picture.empty())
                continue;
            int width = 0, height = 0;
            std::string error;
            std::vector<std::uint8_t> rgba = readPicture(pak, what.picture, width, height, error);
            if (!g_pictures.keep(what.picture, std::move(rgba), width, height, error))
                say(std::format("summon {}: picture {}: {}", what.title, what.picture, error));
        }
    } catch (const std::exception& error) {
        say(std::string("summon pictures not read: ") + error.what());
    }
}

void addSummons(const PwHost* host)
{
    g_summoned.resize(g_manifest->summons.size());
    if (g_manifest->icons && PW_HAS(host, pixels))
        std::thread(loadSummonPictures).detach();
    xm::modules::addGrid(host, "Summon", "Summon", "summon", fillSummons, [](void*, const size_t* tiles, size_t count, int quantity) {
        for (size_t i = 0; i < count; ++i)
            if (tiles[i] < g_manifest->summons.size())
                onWorker([line = tiles[i], quantity] { summon(line, std::clamp(quantity, 1, xm::modules::kMostSummonedAtOnce)); });
    }, [](void*, const size_t* tiles, size_t count, int quantity) {
        for (size_t i = 0; i < count; ++i)
            if (tiles[i] < g_manifest->summons.size())
                onWorker([line = tiles[i], quantity] { unsummon(line, std::max(quantity, 1)); });
    });
}

void addInventory(const PwHost* host)
{
    xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->give, "Add", "Added {}", tiles, count, quantity);
    }, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->remove, "Remove", "Removed {}", tiles, count, quantity);
    });
    xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_catalogShown, g_manifest->give, "Add", "Added {}", tiles, count, quantity);
    });
}

// ---- The worker: the script system hooked, then the held values, the values shown, the inventory and the actions.

using namespace std::chrono_literals;
constexpr auto kPass = 250ms;                // the worker's pace: a held value is set again four times a second
constexpr long long kShownEveryMs = 1000;    // the values shown, read again
constexpr long long kCatalogRetryMs = 10000; // a catalog line the game refused (after an update), tried again

// The holddrawing line: nothing of the menu drawn until a save is loaded and its playing line true (said to the host
// when it changes).
void holdUntilPlaying(const xm::cry::Manifest& manifest)
{
    static int told = -1; // what the host was last told: 1 held, 0 not, -1 nothing yet (start, then the worker only)
    if (manifest.holdDrawing.empty() || !PW_HAS(g_host, holdDrawing))
        return;
    const int held = g_ready && g_playing ? 0 : 1;
    if (held != told)
        g_host->holdDrawing((told = held) != 0);
}

// Whether the save's loading is over, by the playing line (ready alone without one). No answer: as it was.
void checkPlaying(const xm::cry::Manifest& manifest)
{
    static std::string lastError;
    std::string out;
    if (manifest.playing.empty())
        g_playing = true;
    else if (!lua(manifest.playing, out))
        sayChanged(lastError, "playing line: " + out);
    else {
        lastError.clear();
        std::uint64_t world = out == "true" ? 1 : 0;
        std::from_chars(out.data(), out.data() + out.size(), world);
        if (world)
            g_world = world;
        g_playing = world != 0;
    }
}

// Whether a save is loaded, by the ready line; nullopt when the game gave no answer (a long frame, a loading screen):
// things stay as they were, but the speed is given again. A save leaving takes its items, the actions asked for it and
// the playing state.
std::optional<bool> checkReady(const xm::cry::Manifest& manifest)
{
    constexpr long long kAnswerMs = 5000; // longer than a long frame: a load
    static unsigned stalls = 0;           // as last seen: one more is maybe a load within a region, ready all along
    static long long answered = nowMs();
    const auto dropJobs = [] { // asked for the save that went: not run on the next one, and said so
        if (!g_work.take().empty())
            xm::modules::sayNoSave();
    };
    std::string out;
    static std::string lastError; // a line the game refuses since an update, or no answer in time
    const bool answers = manifest.ready.empty() || lua(manifest.ready, out);
    sayChanged(lastError, answers ? "" : "ready line: " + out);
    if (!answers) {
        giveAgain(); // a loading screen maybe, one save loaded from another without ready going false
        if (nowMs() - answered > kAnswerMs)
            dropJobs();
        return std::nullopt;
    }
    answered = nowMs();
    const unsigned seen = xm::cry::stalls();
    const bool stalled = std::exchange(stalls, seen) != seen;
    const bool ready = manifest.ready.empty() || out == "true";
    if (stalled || ready != g_ready) {
        giveAgain();
        if (stalled || !ready) { // the next save's items, not this one's
            std::lock_guard lock(g_itemsLock);
            g_carriedRead = false;
            g_carried.clear();
            const std::lock_guard levels(g_levelsLock);
            for (std::size_t i = 0; i < manifest.levels.size(); ++i) // read again first: a slider moved meanwhile is not given to it
                g_levels[i].known = false, g_levels[i].given.reset();
        }
    }
    if (ready != g_ready) {
        g_ready = ready;
        say(ready ? "a save is loaded" : "no save loaded");
    }
    if (!ready) {
        g_playing = false;
        static std::string lastAnswer; // an answer that is no yes or no
        sayChanged(lastAnswer, out.empty() || out == "false" ? "" : "ready line: " + out);
        dropJobs();
    }
    return ready;
}

// The weight still to spare, by the line's limit= and load=; none when the character may be overloaded, or when the game
// does not tell (`why`).
std::optional<float> roomOf(const xm::cry::Line& line, const xm::loot::Rules& rules, std::string& why)
{
    const xm::cry::Loot& loot = *line.loot;
    std::string out;
    float room = 0;
    if (rules.whenFull || loot.limit.empty())
        return std::nullopt;
    if (lua(std::format("return ({}) - ({})", loot.limit, loot.load), out) && xm::readNumber(out, room))
        return room;
    why = line.label + ": limit= less load=: " + out;
    return std::nullopt;
}

// A row of the line's list, as the rules take it.
xm::loot::Item itemOf(const xm::cry::LootRow& row, const xm::cry::Loot& loot)
{
    xm::loot::Item item{.type = xm::loot::kOtherItems, .grade = row.quality, .quest = row.quest, .count = row.count};
    if (const auto known = g_lootKinds.find(row.key); known != g_lootKinds.end())
        item.type = known->second.type, item.value = known->second.value, item.weight = known->second.weight;
    else if (std::ranges::contains(loot.types, row.key))
        item.type = row.key;
    return item;
}

// What a loot= line lists around the player and their choices let through, taken; how many items were.
int lootLine(const xm::cry::Line& line, const xm::loot::Rules& rules, std::string& lastError)
{
    const xm::cry::Loot& loot = *line.loot;
    std::string chunk, out;
    for (const auto& [allowed, stops] : {std::pair{rules.inCombat, &loot.combat}, std::pair{rules.whenFull, &loot.full}})
        if (!allowed && !stops->empty())
            chunk += std::format("if {} then return '' end\n", *stops);
    chunk += xm::syntax::fill(line.lua, {{"range", std::format("{}", rules.distance)}});
    if (!lua(chunk, out)) {
        sayChanged(lastError, line.label + ": " + out);
        return 0;
    }
    const std::vector<xm::cry::LootRow> rows = xm::cry::lootRows(out);
    xm::loot::Bag<std::string> bag;
    std::string unweighed; // why the room is not known: the rest is taken all the same
    if (!rows.empty())
        bag.room = roomOf(line, rules, unweighed);
    std::string ids;
    for (const xm::cry::LootRow& row : rows) {
        bag.counts.try_emplace(row.key, row.carried);
        const xm::loot::Item item = itemOf(row, loot);
        if ((row.theft && !rules.theft) || !bag.lets(rules, item, row.key))
            continue;
        bag.took(item, row.key);
        ids += std::format("{}\"{}\"", ids.empty() ? "" : ", ", row.id);
    }
    int taken = 0;
    const bool worked = ids.empty() || lua(xm::syntax::fill(loot.take, {{"items", ids}}), out);
    if (!ids.empty() && worked)
        xm::readNumber(out, taken);
    if (!worked)
        sayChanged(lastError, line.label + ": " + out);
    else if (!rows.empty()) // nothing there: the weights not asked, what they answered last kept
        sayChanged(lastError, unweighed);
    return taken;
}

void applyAutoLoot(const xm::cry::Manifest& manifest)
{
    static std::vector<std::string> lastErrors(manifest.holds.size());
    static int passes = 0;
    constexpr int kPassesALook = 2; // twice a second, as the other kits
    if (g_lootKinds.empty()) // the catalog is not read yet
        return;
    const bool asked = g_lootAround.exchange(false);
    if (!asked && ++passes % kPassesALook)
        return;
    const xm::loot::Rules chosen = g_autoLoot.rules(), rules = asked ? chosen.around() : chosen;
    int taken = 0;
    for (std::size_t i = 0; i < manifest.holds.size(); ++i)
        if (const auto& loot = manifest.holds[i].loot; loot && rules.on && rules.sources[loot->source])
            taken += lootLine(manifest.holds[i], rules, lastErrors[i]);
    if (asked)
        g_autoLoot.answer(taken);
    else
        g_autoLoot.tell(taken);
    if (taken > 0)
        g_carriedRefresh.readAtOnce();
}

void addAutoLoot(const PwHost* host)
{
    xm::modules::LootOffer offer;
    for (const xm::cry::Line& line : g_manifest->holds) {
        if (!line.loot)
            continue;
        const xm::cry::Loot& loot = *line.loot;
        offer.line(loot.source, loot.owned, loot.quest, loot.within);
        offer.combat = offer.combat || !loot.combat.empty();
        offer.full = offer.full || !loot.full.empty();
        offer.room = offer.room || !loot.limit.empty();
        for (const std::string& type : loot.types)
            offer.addType(type);
        if (!loot.grades.empty())
            offer.grades = loot.grades;
    }
    if (!offer.any())
        return;
    offer.addType(xm::loot::kOtherItems);
    offer.sortTypes();
    offer.value = offer.weight = true; // the catalog's own fields
    offer.carried = true;
    g_autoLoot.add(host, std::move(offer), [] { onWorker([] { g_lootAround = true; }); });
}

// Each hold line on, and each choice +lua away from 1, on its own: one failing (after a game update) leaves the others
// held. Its error is said when it changes only: four times a second otherwise.
void hold(const xm::cry::Manifest& manifest)
{
    const auto run = [](const std::string& line, const std::string& script, std::string& lastError) {
        std::string out;
        sayChanged(lastError, lua(script, out) ? "" : line + ": " + out);
    };
    static std::vector<std::string> holdErrors(manifest.holds.size()), choiceErrors(manifest.paramMultipliers.size());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i)
        if (!manifest.holds[i].view && std::atomic_ref(g_holding[i]).load()) // a view's Lua: third_person's
            run("hold " + manifest.holds[i].label, manifest.holds[i].lua, holdErrors[i]);
    for (std::size_t i = 0; i < manifest.paramMultipliers.size(); ++i) {
        const xm::cry::ParamMultiplier& line = manifest.paramMultipliers[i];
        if (const float factor = g_multiplierRows[i].factor(); !line.lua.empty() && factor != xm::modules::kOwnFactor)
            run("choice " + line.label, xm::syntax::fill(line.lua, {{"factor", std::format("{}", factor)}}), choiceErrors[i]);
    }
}

void readShown(const xm::cry::Manifest& manifest)
{
    std::string out;
    g_shown.read(manifest.shows, [&](const xm::cry::Line& show) { return lua(show.lua, out) ? out : std::string("?"); });
}

// The catalog, once: its pictures then read on a thread of their own, the held values going on meanwhile.
void readCatalog(const xm::cry::Manifest& manifest)
{
    static std::string lastError; // said when it changes only
    std::string out;
    ensureDefined(manifest.define);
    if (!lua(manifest.catalog, out)) {
        sayChanged(lastError, "catalog line: " + out);
        return;
    }
    auto items = parseItems(out);
    say(std::format("catalog: {} items", items.size()));
    auto labels = labelsOf(items);
    const auto figure = [](const std::string& text) {
        float number = 0;
        return xm::readNumber(text, number) ? std::optional(number) : std::nullopt;
    };
    for (const Item& item : items)
        g_lootKinds[item.key] = {item.group, figure(item.price), figure(item.weight)};
    {
        std::lock_guard lock(g_itemsLock);
        g_labels = std::move(labels);
        g_catalog = items;
        g_catalogRead = true;
    }
    if (manifest.icons && PW_HAS(g_host, pixels))
        std::thread(loadPictures, std::move(items)).detach();
}

void readCarried(const xm::cry::Manifest& manifest)
{
    static std::string lastError; // said when it changes only
    std::string out;
    ensureDefined(manifest.define);
    if (!lua(manifest.carried, out)) {
        sayChanged(lastError, "carried line: " + out);
        return;
    }
    lastError.clear();
    auto items = parseItems(out);
    std::lock_guard lock(g_itemsLock);
    g_carried = std::move(items);
    g_carriedRead = true;
}

void work()
{
    const xm::cry::Manifest& manifest = *g_manifest;
    for (int attempt = 0;; ++attempt) {
        const std::string error = xm::cry::install(manifest.script.c_str());
        if (error.empty())
            break;
        if (attempt == 0 || attempt == 30)
            say("script system not found yet: " + error);
        std::this_thread::sleep_for(1s);
    }
    say("script system hooked");
    if (!manifest.commands.empty())
        say(xm::cry::devModeFound() ? "the engine's dev mode found: the command lines can run"
                                    : "the engine's dev mode not found: the command lines will be refused");
    long long lastShown = 0, catalogTried = -kCatalogRetryMs;
    for (;; std::this_thread::sleep_for(kPass)) {
        ensureDefined(manifest.define);
        if (std::string title; !manifest.title.empty() && lua(manifest.title, title)) // no answer (a long frame): as it was
            g_title.tell(g_host, title == "true");
        holdUntilPlaying(manifest);
        if (checkReady(manifest) != true) {
            g_crosshairShown = false; // a load: its Lua unanswered, the last answer no longer holds
            continue;
        }
        checkPlaying(manifest);
        hold(manifest);
        applySpeed(manifest);
        applySwitches(manifest);
        applyParamSwitches(manifest);
        applyParamMultipliers(manifest);
        applyTimerHolds(manifest);
        applyCrosshairs(manifest);
        holdFieldOfView(manifest);
        while (g_work.runAll()) // those they gave too
            g_carriedRefresh.readAtOnce(); // what an action changed, read at once
        applyAutoLoot(manifest);
        const long long now = nowMs();
        if (now - lastShown >= kShownEveryMs) {
            lastShown = now;
            readShown(manifest);
            readLevels(manifest);
            pruneSummoned();
        }
        if (!manifest.inventory())
            continue;
        bool catalogRead = false;
        {
            std::lock_guard lock(g_itemsLock);
            catalogRead = g_catalogRead;
        }
        if (!catalogRead && now - catalogTried >= kCatalogRetryMs) {
            catalogTried = now;
            readCatalog(manifest);
        }
        if (g_carriedRefresh.due()) {
            g_carriedRefresh.read();
            readCarried(manifest);
        }
    }
}

// What each line's row is bound to and what the worker last gave the game, before the pages that show them.
void makeStates(const xm::cry::Manifest& manifest)
{
    g_paramSwitches = std::make_unique<bool[]>(manifest.paramSwitches.size());
    g_timerHolds = std::make_unique<bool[]>(manifest.timerHolds.size());
    g_crosshairs = std::make_unique<bool[]>(manifest.crosshairs.size());
    g_paramSet.assign(manifest.paramSwitches.size(), -1);
    g_paramOwn.assign(manifest.paramSwitches.size(), {});
    g_multiplierSet.assign(manifest.paramMultipliers.size(), 1.0f);
    g_multiplierOwn.assign(manifest.paramMultipliers.size(), {});
    g_multiplierRows = std::make_unique<xm::modules::FactorChoice[]>(manifest.paramMultipliers.size());
    g_switches = std::make_unique<bool[]>(manifest.switches.size()); // shown on the Player and World pages
    g_switchesSet.assign(manifest.switches.size(), -1);
    g_switchesAgain.assign(manifest.switches.size(), false);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    g_manifest = xm::modules::startModule(host, "CryEngine ", xm::cry::parseManifest, xm::modules::anyManifest);
    if (!g_manifest)
        return false;
    // The game's code is in the script DLL: its build tells an update, not the small launcher executable.
    if (!g_manifest->build.empty()) {
        const HMODULE script = g_manifest->script.empty() ? nullptr : GetModuleHandleA(g_manifest->script.c_str());
        if (!g_manifest->script.empty() && !script)
            say(g_manifest->script + " not loaded yet: the game's build not checked");
        else
            xm::modules::sayIfUpdated(host, xm::modules::modulePath(script), g_manifest->build);
    }
    holdUntilPlaying(*g_manifest); // held from the start: the menu then offers no title screen's logo (worker not started)
    makeStates(*g_manifest);
    addPlayerPage(host);
    addWorldPage(host);
    if (!g_manifest->fov.empty())
        xm::modules::fov::addRow(host);
    if (const auto view = std::ranges::find_if(g_manifest->holds, [](const xm::cry::Line& hold) { return hold.view.has_value(); });
        view != g_manifest->holds.end()) // from the save's first moments: nothing is drawn; the free camera has the view to itself
        thirdperson::start(*g_manifest, *view,
                           {lua, [] { return g_ready.load() && g_defined.load() && !std::atomic_ref(g_freeCamera).load(); }});
    // The overlay waits for the loading's end: a first drawing before it leaves the menu invisible in one game.
    cryoverlay::start(host, *g_manifest, {lua, [] { return g_playing.load() && g_defined.load(); }, worldmap::pointsLeft,
                                          g_manifest->crosshairs.empty() ? std::function<bool()>() : [] { return g_crosshairShown.load(); },
                                          g_manifest->crosshairs.empty() ? std::function<bool()>() : crosshairSwitchOn});
    if (!g_manifest->position.empty()) // a tab of its own, below the Overlay's
        worldmap::add(host, host->root,
                      {[]() -> std::optional<worldmap::Where> {
                           if (!g_ready.load() || !g_defined.load()) // on the map's thread; not g_playing: a quest may hold the world's time
                               return std::nullopt;
                           const auto place = characterPlace();
                           return place ? std::optional(worldmap::Where{place->map, place->x, place->y, place->z}) : std::nullopt;
                       },
                       [](const worldmap::Where& where, std::string& why) {
                           return xm::modules::positions::moveOnMap({where.level, where.x, where.y, where.z}, why);
                       },
                       [](std::function<void()> job) {
                           if (g_ready) // a move asked while no save is in is dropped, unsaid
                               later(std::move(job));
                       },
                       lua},
                      g_manifest->worldMaps, g_manifest->mapPins ? &*g_manifest->mapPins : nullptr, g_manifest->mapThings);
    if (g_manifest->inventory())
        addInventory(host);
    addAutoLoot(host);
    if (!g_manifest->summons.empty())
        addSummons(host);
    xm::modules::addStartPatches(host, g_manifest->startPatches, g_manifest->script);
    std::thread(work).detach();
    if (!g_manifest->freeCamera.empty())
        std::thread(driveFreeCamera).detach();
    if (!g_manifest->fly.empty())
        std::thread(driveFly).detach();
    return true;
}
