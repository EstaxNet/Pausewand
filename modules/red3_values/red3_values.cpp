// "Game values" module for REDengine 3 games: the Player and World pages from a manifest whose lines are the game's own
// console commands (red3/console, red3/manifest). The counterpart of unreal_values and cry_values.

#include "core/build.hpp"
#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "pack/pack.hpp"
#include "red3/bindings.hpp"
#include "red3/console.hpp"
#include "red3/files.hpp"
#include "red3/manifest.hpp"
#include "red3/objects.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/factor_choice.hpp"
#include "../common/sections.hpp"
#include "../common/title_state.hpp"
#include "../common/free_camera.hpp"
#include "../common/manifest_search.hpp"
#include "../common/item_details.hpp"
#include "../common/overlay.hpp"
#include "../common/pictures.hpp"
#include "../common/positions.hpp"

#include <pausewand.h>
#include <windows.h>
#include <shlobj.h>
#include <timeapi.h>
#pragma comment(lib, "shell32.lib") // SHGetKnownFolderPath: the player's Documents folder
#pragma comment(lib, "ole32.lib")   // CoTaskMemFree
#pragma comment(lib, "winmm.lib")   // timeBeginPeriod

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <format>
#include <functional>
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

const PwHost* g_host = nullptr;
const xm::red3::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

// A call's or a switch's explanation when its manifest has none.
constexpr const char* kThroughConsole = "Through the game's own console command.";

const char* describedOr(const std::string& row, const char* fallback)
{
    const auto found = g_manifest->descriptions.find(row);
    return found != g_manifest->descriptions.end() ? found->second.c_str() : fallback;
}

// ---- Commands: run by the worker (red3::run waits for the engine's next tick), never from the menu's thread.

std::mutex g_workLock;
std::condition_variable g_workSignal;
std::deque<std::function<void()>> g_work;

void later(std::function<void()> work)
{
    {
        std::lock_guard lock(g_workLock);
        g_work.push_back(std::move(work));
    }
    g_workSignal.notify_one();
}

constexpr int kCommandWaitMs = 3000; // the engine ticks many times a second; paused for longer, the command is dropped

// A command run for an action; its outcome said on screen (and in the menu's activity): `done` (in the player's language)
// once it worked, else the console's refusal.
void runCommand(const std::string& command, const std::string& what, const std::string& done)
{
    later([command, what, done] {
        std::string out;
        if (!xm::red3::run(xm::red3::commands(command), out, kCommandWaitMs)) { // "a(); b()": one after the other, one frame
            say(std::format("{}: {} refused{}", what, command, out.empty() ? "" : ": " + out));
            g_host->notify(xm::trf("{}: the game refused it", xm::tr(what.c_str())).c_str());
            return;
        }
        g_host->notify(done.c_str());
    });
}

// ---- Choices given through a command (the speed line, factor lines): given to the game when the choice changes, and
// again after a load (the engine stalled for it, applyToggles). The game's own option is not given while nothing else
// was: what the game holds by itself (a slowed scene, its clock) is left alone.

constexpr int kGiveAgain = -1; // Giving::set: nothing given, or given again at the next pass
constexpr int kRefused = -2;   // Giving::set: the last try was refused, said once
constexpr auto kGivingRetry = std::chrono::seconds(5); // a refused option waits this long before it is tried again

struct Giving { // the worker's only
    int set = kGiveAgain;      // the option last given to the game
    bool away = false;         // an option other than the game's own is in the game: the own is then given back too
    std::chrono::steady_clock::time_point retry; // a refused option is tried again from then
};

// Gives option `chosen` through `command` when it is not the one last given; `own` is the game's own option.
void giveChoice(Giving& giving, int chosen, int own, const std::string& command, const std::string& label)
{
    if (chosen == giving.set)
        return;
    if (chosen == own && !giving.away) {
        giving.set = chosen;
        return;
    }
    // A refusal (the game paused, or in its own menu) waits a while: each try can hold the worker for kCommandWaitMs.
    const auto now = std::chrono::steady_clock::now();
    if (now < giving.retry)
        return;
    std::string out;
    if (xm::red3::run(xm::red3::commands(command), out, kCommandWaitMs)) {
        giving.set = chosen;
        giving.away = chosen != own; // the own given back once: what the game holds is its again
    } else {
        giving.retry = now + kGivingRetry;
        if (giving.set != kRefused) { // said once until it works
            giving.set = kRefused;
            say(std::format("{}: {} refused{}", label, command, out.empty() ? "" : ": " + out));
        }
    }
}

// ---- The game's speed (the manifest's speed line): the same choice, texts and values as other engines' World page.

constexpr const char* kSpeedNames[] = {"x0.25", "x0.5", "x1", "x2", "x4"};
constexpr const char* kSpeedValues[] = {"0.25", "0.5", "1", "2", "4"};
constexpr int kSpeedNormal = 2;    // x1
int g_speed = kSpeedNormal;        // the menu's (read through atomic_ref), kept between sessions
Giving g_speedGiving;              // the worker's

void applySpeed()
{
    const int speed = std::atomic_ref(g_speed).load();
    if (g_manifest->speed.empty() || speed < 0 || speed >= static_cast<int>(std::size(kSpeedValues)))
        return;
    giveChoice(g_speedGiving, speed, kSpeedNormal, xm::red3::fill(g_manifest->speed, {{"speed", kSpeedValues[speed]}}),
               "Game speed");
}

// ---- Factor lines: a choice of factors, each running the line's command with its value (the base times it).

constexpr int kOwnFactor = 0; // syntax::factors: the first factor is 1, the base, the game's own

struct FactorState {
    int chosen = kOwnFactor;        // the menu's (read through atomic_ref), kept between sessions
    Giving giving;                  // the worker's
    xm::modules::FactorChoice row;  // the choice's options, kept for the host
};
std::unique_ptr<FactorState[]> g_factors; // one per factor line, made before the worker starts

void applyFactors()
{
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i) {
        const xm::red3::FactorLine& line = g_manifest->factorLines[i];
        FactorState& state = g_factors[i];
        // Kept from a session whose line had more factors: the last one.
        const int chosen = std::clamp(std::atomic_ref(state.chosen).load(), 0, static_cast<int>(line.factors.size()) - 1);
        giveChoice(state.giving, chosen, kOwnFactor, xm::red3::factorCommand(line, line.factors[chosen]), line.label);
    }
}

// The rows of the factor lines of one page.
void addFactors(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i) {
        const xm::red3::FactorLine& line = g_manifest->factorLines[i];
        if (line.world != world)
            continue;
        g_factors[i].row.add(host, page, line.label, &g_factors[i].chosen, line.factors);
        host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

// After a load the game holds its own again: every choice away from it is given again at the next pass.
void giveChoicesAgain()
{
    const auto again = [](Giving& giving) {
        if (giving.away)
            giving.set = kGiveAgain;
    };
    again(g_speedGiving);
    for (std::size_t i = 0; i < g_manifest->factorLines.size(); ++i)
        again(g_factors[i].giving);
}

// ---- Switches: the host flips each bool; the worker runs the line's command when one differs from what it last gave.

struct Toggle {
    const xm::red3::Line* line;
    PwPage* page;          // the page it is on: a game's own on/off command touches what its page's switches set
    bool shown = false;    // the menu's: written by the menu's thread (read through atomic_ref)
    std::optional<bool> given; // what the game was last given, none yet (worker only)
    bool failing = false;  // its last command failed: said once, tried again (worker only)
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
            g_host->log(g_host, std::format("the engine stalled (a load, a save or a pause): the switches give the game their state again ({})", given).c_str());
    }
    for (const auto& toggle : g_toggles) {
        const bool on = std::atomic_ref<bool>(toggle->shown).load();
        // A game's own on/off command follows what the menu shows until the player switches it: never run to match it.
        if (pureToggle(*toggle) && (settling || !toggle->given))
            toggle->given = on;
        if (settling) // the menu's own state not given back yet: nothing is sent before it is
            continue;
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
constexpr auto kShownEvery = std::chrono::seconds(1);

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

std::mutex g_shownLock;
std::vector<std::string> g_shown; // one per show line, as the Player page shows it: "" while unread
std::chrono::steady_clock::time_point g_nextRead;

void readShown()
{
    const xm::red3::Manifest& manifest = *g_manifest;
    const auto now = std::chrono::steady_clock::now();
    if (manifest.shows.empty() || now < g_nextRead)
        return;
    g_nextRead = now + kShownEvery;
    if (!objectsReady())
        return;
    std::vector<std::string> values;
    for (const xm::red3::Line& show : manifest.shows) {
        const std::optional<long long> value = xm::red3::objects::value(show.command, manifest.items);
        values.push_back(value ? std::to_string(*value) : "");
    }
    std::lock_guard lock(g_shownLock);
    g_shown = std::move(values);
}

void shownValue(void* user, char* buffer, std::size_t size)
{
    std::lock_guard lock(g_shownLock);
    const auto i = reinterpret_cast<std::size_t>(user);
    std::snprintf(buffer, size, "%s", i < g_shown.size() ? g_shown[i].c_str() : "");
}

void readCarried();     // the Inventory page's, below
void applyFreeCamera(); // the free camera's, below
void applyHeldFlags();  // the hold lines', below
void applyMultipliers(); // the multiplier lines', below
void applyHeldEaches();  // the holdeach lines', below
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

void work()
{
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(g_workLock);
            g_workSignal.wait_for(lock, std::chrono::milliseconds(250), [] { return !g_work.empty(); });
            if (!g_work.empty()) {
                job = std::move(g_work.front());
                g_work.pop_front();
            }
        }
        if (job)
            job();
        applyToggles();
        applySpeed();
        applyFactors();
        readShown();
        readCarried();
        applyFreeCamera();
        applyHeldFlags();
        applyMultipliers();
        applyHeldEaches();
        if (!g_manifest->titleConditions.empty())
            if (const std::optional<bool> title = g_objectsFound || objectsReady() ? atTitle() : std::nullopt)
                g_title.tell(g_host, *title);
        // The overlay, the held flags and the multipliers wait on them, whatever else reads them.
        if ((!g_manifest->marks.empty() || !g_manifest->heldFlags.empty() || !g_manifest->multipliers.empty() ||
             !g_manifest->heldEaches.empty()) &&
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
    std::optional<std::uint32_t> own; // the game's own value, read before the first write (the worker's)
    bool given = false;               // the line's value is in the game (the worker's)
};
std::unique_ptr<HeldState[]> g_heldFlags;

void applyHeldFlags()
{
    for (std::size_t i = 0; i < g_manifest->heldFlags.size() && g_objectsFound; ++i) {
        const xm::red3::HeldFlag& line = g_manifest->heldFlags[i];
        HeldState& held = g_heldFlags[i];
        const bool on = std::atomic_ref(g_heldFlags[held.switchAt].on).load();
        if (!on) {
            if (held.given && held.own) {
                const bool givenBack = xm::red3::objects::setValue(line.path, *held.own, line.size);
                if (!givenBack && xm::red3::objects::value(line.path, line.size))
                    continue; // the character there, the write failed: tried again at the next pass
            }
            held.given = false;
            held.own.reset(); // read again at the next switching on: an older one would undo the game's own since
            continue;
        }
        const std::optional<std::uint32_t> now = xm::red3::objects::value(line.path, line.size);
        if (!now)
            continue; // no character yet (a load): written once it is there
        if (!held.given && *now != line.value)
            held.own = now;
        if (*now != line.value)
            xm::red3::objects::setValue(line.path, line.value, line.size);
        held.given = true;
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
        host->describe(page, describedOr(label, "Kept while on, after each load too; the game's own given back when off."));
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
            g_host->log(g_host, std::format("{}: {} kept in {} of {} object(s)", line.label, line.field, matched->first,
                                            matched->second).c_str());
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
    int chosen = 0;                                // the menu's choice (read through atomic_ref)
    std::vector<std::optional<std::uint32_t>> own; // per path, the game's own value, read before the first write (the worker's)
    xm::modules::FactorChoice row;                 // the choice's options, kept for the host
};
std::unique_ptr<MultiplierState[]> g_multipliers;

void applyMultipliers()
{
    constexpr std::uint8_t kFloatSize = 4;
    for (std::size_t i = 0; i < g_manifest->multipliers.size() && g_objectsFound; ++i) {
        const xm::red3::MultiplierLine& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        const float factor = state.row.factor(std::atomic_ref(state.chosen).load());
        for (std::size_t k = 0; k < line.paths.size(); ++k) {
            const std::optional<std::uint32_t> now = xm::red3::objects::value(line.paths[k], kFloatSize);
            if (!now)
                continue; // no game object yet (a load): written once it is there
            std::optional<std::uint32_t>& own = state.own[k];
            if (factor == 1.0f) { // the game's own
                if (own && (*now == *own || xm::red3::objects::setValue(line.paths[k], *own, kFloatSize)))
                    own.reset(); // read again at the next choice: an older one would undo the game's own since
                continue;
            }
            if (!own)
                own = now;
            const float wanted = std::bit_cast<float>(*own) * factor;
            if (*now != std::bit_cast<std::uint32_t>(wanted))
                xm::red3::objects::setValue(line.paths[k], std::bit_cast<std::uint32_t>(wanted), kFloatSize);
        }
    }
}

void addMultipliers(const PwHost* host, PwPage* page)
{
    g_multipliers = std::make_unique<MultiplierState[]>(g_manifest->multipliers.size());
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::red3::MultiplierLine& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        state.own.resize(line.paths.size());
        state.row.add(host, page, line.label, &state.chosen, line.factors);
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
    return xm::red3::run(xm::red3::fill(g_manifest->teleport, xm::modules::positions::coordinates(place)), why, kCommandWaitMs);
}

// ---- Free camera (the freecamera line): the engine's own, turned on and off by the game's object's method on the worker;
// moved from its own thread about 60 times a second while the game is in front and the menu closed: the player's own
// movement keys (the bindings line: forward, back, left, right, jump up, sprint faster), else keys by position (ZQSD on
// AZERTY, WASD on QWERTY, E up, Shift faster); down by position (A on AZERTY, Q on QWERTY: the game has no crouch); the
// mouse or the arrows to turn. The game gets neither keyboard nor mouse meanwhile.

bool g_freeCamera = false;              // the menu's switch (read through atomic_ref)
bool g_cameraGiven = false;             // the engine's camera on, as last given (worker only)
std::atomic<bool> g_cameraActive{false}; // the camera driven: set by the worker once on, the view read
std::mutex g_viewLock;
xm::red3::objects::View g_view;         // where it is and looks (under g_viewLock)
namespace freecam = xm::modules::freecam; // the controls, shared with the other kits' free cameras
using freecam::kRadiansPerDegree;
freecam::Keys g_cameraKeys; // the player's keys, read before the camera is first driven (none: by position; then read only)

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
    if (own.found()) // the controls' keys; down always by position (the game has no crouch)
        g_cameraKeys = {own.forward, own.back, own.left, own.right, own.up, {}, own.fast};
    say(own.found() ? std::format("free camera: the player's keys ({} forward, {} up)", own.forward.size(), own.up.size())
                    : "free camera: no movement keys in " + file.string() + ", keys by position instead");
}

// The keyboard and mouse given back to the game, the camera no longer driven; the timer's precision given back too.
void releaseFreeCamera()
{
    if (!g_cameraActive.exchange(false))
        return;
    g_host->holdInput(false);
    timeEndPeriod(1);
}

// The switch turned off by the module itself, `why` in the log; the engine's camera turned off too if it is on.
void dropFreeCamera(const std::string& why, const char* said = "Free camera not available in this game")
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
        dropFreeCamera("the game turned it off", "Free camera turned off: the game took its view back");
        return;
    }
    const bool wanted = std::atomic_ref(g_freeCamera).load();
    if (wanted == g_cameraGiven || !objectsReady())
        return;
    static bool bindingsRead = false;
    if (!std::exchange(bindingsRead, true))
        readBindings();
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
    timeBeginPeriod(1); // the driver's 16 ms sleeps, not Windows' 15.6 ms ticks rounded up
    g_host->holdInput(true);
    g_cameraActive = true;
}

void driveFreeCamera()
{
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(freecam::kFrame);
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - last).count();
        last = now;
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const auto window = static_cast<HWND>(g_host->window());
        if (!g_cameraActive || g_host->menuOpen() || !xm::gameInFront(window))
            continue;
        const freecam::Motion motion = freecam::heldMotion(window, g_cameraKeys);
        if (!motion.any(dx, dy))
            continue;
        std::lock_guard lock(g_viewLock);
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

bool overlayPoints(std::size_t line, double range, int, std::vector<overlay::Point>& points, std::string& error)
{
    const xm::red3::MarkLine& mark = g_manifest->marks[line];
    const auto camera = xm::red3::objects::gameCamera(g_manifest->camera);
    if (!camera) {
        error = "the game's camera could not be read";
        return false;
    }
    const xm::red3::objects::Near around{camera->view.x, camera->view.y, camera->view.z, static_cast<float>(range)};
    const auto found = mark.classes.empty()
                           ? xm::red3::objects::spots(mark.array)
                           : xm::red3::objects::stored(g_manifest->storage, mark.classes, {mark.condition, mark.unless},
                                                       g_manifest->items, around);
    if (!found) {
        error = mark.classes.empty() ? mark.array + " could not be read" : "the game's storage could not be read";
        return false;
    }
    for (const xm::red3::objects::Spot& spot : *found) {
        if (std::hypot(spot.x - camera->view.x, spot.y - camera->view.y, spot.z - camera->view.z) > range)
            continue;
        overlay::Point point{spot.x, spot.y, spot.z};
        point.id = std::format("{:x}", spot.object);
        point.line = line;
        point.hostile = mark.hostile;
        if (point.hostile && !g_manifest->health.manager.empty()) { // its health bar; one at none is dead
            point.bar = xm::red3::objects::health(spot.object, g_manifest->health).value_or(-1.0f);
            if (point.bar == 0)
                continue;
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
        source.marks.push_back({mark.label, mark.icon, false});
    source.view = overlayView;
    source.points = overlayPoints;
    source.ready = [] { return g_objectsFound.load(); };
    if (!g_manifest->overlayHides.empty())
        source.hides = [] { // the game's photo mode, its dialogues and scenes: nothing over them
            return std::ranges::any_of(g_manifest->overlayHides, [](const std::string& line) { return flagOf(line) == true; });
        };
    source.say = say;
    overlay::start(host, std::move(source));
}

// ---- Pages

void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::red3::Line>& calls)
{
    for (const xm::red3::Line& call : calls) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::red3::Line*>(user);
            runCommand(line->command, line->label, xm::tr(line->label.c_str()));
        }, const_cast<xm::red3::Line*>(&call));
        host->describe(page, describedOr(call.label, kThroughConsole));
    }
}

void addToggles(const PwHost* host, PwPage* page, const std::vector<xm::red3::Line>& lines)
{
    for (const xm::red3::Line& line : lines) {
        g_toggles.push_back(std::make_unique<Toggle>(Toggle{&line, page}));
        host->toggle(page, line.label.c_str(), &g_toggles.back()->shown);
        host->describe(page, describedOr(line.label, kThroughConsole));
    }
}

// An amount typed on the Player page, run with {count} at each Enter, the one typed kept for the next times.
struct Amount {
    const xm::red3::Line* line;
    std::string file;
    char text[16] = {};
};
std::vector<std::unique_ptr<Amount>> g_amounts;

void addAmount(const PwHost* host, PwPage* page, const xm::red3::Line& line, const char* fallback)
{
    auto amount = std::make_unique<Amount>();
    amount->line = &line;
    // The label as a file name: what a name cannot hold replaced.
    std::string name = line.label;
    for (char& c : name)
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32)
            c = '_';
    amount->file = std::format("amounts/{}/{}.txt", std::filesystem::path(g_manifest->exe).stem().string(), name);
    std::snprintf(amount->text, sizeof(amount->text), "%s", line.amount.c_str());
    char kept[sizeof(amount->text)] = {};
    if (const std::size_t size = g_host->fileRead(amount->file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
        std::memcpy(amount->text, kept, sizeof(kept));
    host->text(page, line.label.c_str(), amount->text, sizeof(amount->text), [](void* user) {
        auto* amount = static_cast<Amount*>(user);
        if (const int count = std::atoi(amount->text))
            runCommand(xm::red3::fill(amount->line->command, {{"count", std::to_string(count)}}), amount->line->label,
                       std::format("{} {}", xm::tr(amount->line->label.c_str()), count));
        g_host->fileWrite(amount->file.c_str(), amount->text, std::strlen(amount->text));
    }, amount.get());
    host->describe(page, describedOr(line.label, fallback));
    g_amounts.push_back(std::move(amount));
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

std::filesystem::path besideGame(const std::string& relative)
{
    return xm::modules::runningExecutable().parent_path() / std::filesystem::path(relative);
}

std::unordered_map<std::uint32_t, std::string> textsIn(const std::string& language)
{
    const auto named = g_manifest->textLanguages.find(language);
    return xm::red3::readTexts(besideGame(xm::red3::fill(g_manifest->texts, {{"language", named != g_manifest->textLanguages.end() ? named->second : language}})));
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
        const std::filesystem::path cache = besideGame(g_manifest->iconCache);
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
            for (auto& [name, xml] : xm::red3::bundleFiles(besideGame(bundle), part, ".xml"))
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
            const auto group = manifest.groups.find(item.category);
            items.push_back({item.name, std::move(title), group != manifest.groups.end() ? group->second : "Miscellaneous",
                             described(item, weights, text(item.descriptionKey)), iconKey(item.icon)});
        }
    std::ranges::sort(items, [](const Item& a, const Item& b) { return std::tie(a.group, a.title) < std::tie(b.group, b.title); });
    return items;
}

// On the worker. Whatever the game's files hold, it ends: a damaged file (an allocation it asks for, a read that fails)
// leaves the page empty rather than ending the game, and the page asks again only when the language changes.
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
            g_host->decorate(page, "add", "");
            g_host->loading(page, "Reading the catalog");
            return;
        }
        g_catalogShown = g_catalog; // shared, not copied
    }
    g_host->decorate(page, "add", xm::later("Items in the catalog: {}", g_catalogShown->size()).c_str());
    for (const Item& item : *g_catalogShown) {
        g_host->tile(page, item.title.c_str(), xm::tr(item.group.c_str()), "", "", false);
        if (!item.description.empty())
            g_host->describe(page, item.description.c_str());
        g_pictures.show(g_host, page, item.icon);
    }
    g_pictures.loading(g_host, page);
}

// n of an item, through the give line; said on screen once the game has them.
void give(const Item& item, int n)
{
    runCommand(xm::red3::fill(g_manifest->give, {{"key", item.key}, {"count", std::to_string(n)}}), "Add",
               xm::trf("Added {}", n > 1 ? std::format("{} x{}", item.title, n) : item.title));
}

void giveItems(const size_t* tiles, size_t count, int quantity)
{
    const int n = std::max(quantity, 1);
    for (size_t i = 0; i < count; ++i)
        if (g_catalogShown && tiles[i] < g_catalogShown->size())
            give((*g_catalogShown)[tiles[i]], n);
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
std::atomic<long long> g_carriedWanted{-1}; // when the page last asked (ms since start): read while it is open
constexpr long long kCarriedOpenMs = 2000, kCarriedEveryMs = 1000;

long long sinceStartMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_started).count();
}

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
    static long long nextRead = 0;
    const long long now = sinceStartMs();
    const long long wanted = g_carriedWanted.load();
    if (g_manifest->inventory.empty() || wanted < 0 || now - wanted > kCarriedOpenMs || now < nextRead)
        return;
    nextRead = now + kCarriedEveryMs;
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
    g_carriedWanted = sinceStartMs();
    {
        std::lock_guard lock(g_itemsLock);
        textsReady(); // the names come from the catalog
        if (!g_carriedRead) {
            g_host->decorate(page, "inventory", "");
            g_host->loading(page, "Reading the items carried");
            return;
        }
        g_carriedShown = g_carried;
    }
    g_host->decorate(page, "inventory", xm::later("Items carried: {}", g_carriedShown.size()).c_str());
    for (const Held& held : g_carriedShown) {
        g_host->tile(page, held.item.title.c_str(), xm::tr(held.item.group.c_str()), std::format("x {}", held.count).c_str(), "", false);
        if (!held.item.description.empty())
            g_host->describe(page, held.item.description.c_str());
        g_pictures.show(g_host, page, held.item.icon);
    }
    g_pictures.loading(g_host, page);
}

void giveCarried(const size_t* tiles, size_t count, int quantity)
{
    const int n = std::max(quantity, 1);
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < g_carriedShown.size())
            give(g_carriedShown[tiles[i]].item, n);
}

// The remove line on the items picked, never more than is carried: once with {count}, else once per item, in one frame.
void removeCarried(const size_t* tiles, size_t count, int quantity)
{
    const std::string& line = g_manifest->remove;
    for (size_t i = 0; i < count; ++i) {
        if (tiles[i] >= g_carriedShown.size())
            continue;
        const Held& held = g_carriedShown[tiles[i]];
        if (held.count < 1) // none to take: std::clamp's bounds would be reversed
            continue;
        const long long n = std::clamp<long long>(quantity, 1, held.count);
        const std::map<std::string, std::string> values{{"key", held.item.key}, {"count", std::to_string(n)}};
        const bool counted = line.find("{count}") != std::string::npos;
        // The line's own commands ("a(); b()"), repeated n times when it has no {count}.
        const std::vector<std::string> once = xm::red3::commands(xm::red3::fill(line, values));
        std::vector<std::string> commands;
        for (std::size_t time = 0; time < (counted ? 1 : static_cast<std::size_t>(n)); ++time)
            commands.insert(commands.end(), once.begin(), once.end());
        const std::string done = xm::trf("Removed {}", n > 1 ? std::format("{} x{}", held.item.title, n) : held.item.title);
        later([commands, done] {
            std::string out;
            if (!xm::red3::run(commands, out, kCommandWaitMs)) {
                say(std::format("Remove: {} refused{}", commands.front(), out.empty() ? "" : ": " + out));
                g_host->notify(xm::trf("{}: the game refused it", xm::tr("Remove")).c_str());
                return;
            }
            g_host->notify(done.c_str());
        });
    }
}

void addInventory(const PwHost* host)
{
    PwPage* page = host->grid(host->root, "Inventory", "Add", fillCarried,
                              [](void*, const size_t* tiles, size_t count, int quantity) { giveCarried(tiles, count, quantity); }, nullptr);
    if (!g_manifest->remove.empty())
        host->alternate(page, "Remove",
                        [](void*, const size_t* tiles, size_t count, int quantity) { removeCarried(tiles, count, quantity); },
                        nullptr);
    host->decorate(page, "inventory", "");
}

// ---- Summon: the creatures of the manifest's creature lines, named in the menu's language, brought by its summon
// line (where the player looks, hostile: Kill nearby enemies takes them away, the game having no command for it).

constexpr int kMostSummonedAtOnce = 10; // a quantity of 999 would bring 999 creatures

void fillCreatures(PwPage* page, void*)
{
    {
        std::lock_guard lock(g_itemsLock);
        if (!textsReady()) {
            g_host->decorate(page, "summon", "");
            g_host->loading(page, "Reading the catalog");
            return;
        }
        g_creaturesShown = g_creatures; // shared, not copied
    }
    g_host->decorate(page, "summon", "");
    for (const Item& creature : *g_creaturesShown) {
        g_host->tile(page, creature.title.c_str(), xm::tr(creature.group.c_str()), "", "", false);
        g_pictures.show(g_host, page, creature.icon);
        g_host->describe(page, xm::tr(describedOr("Summon", "Comes where you look, hostile. Kill nearby enemies takes it away.")));
    }
    g_pictures.loading(g_host, page);
}

void summonCreatures(const size_t* tiles, size_t count, int quantity)
{
    const int n = std::clamp(quantity, 1, kMostSummonedAtOnce);
    for (size_t i = 0; i < count; ++i)
        if (g_creaturesShown && tiles[i] < g_creaturesShown->size()) {
            const Item& creature = (*g_creaturesShown)[tiles[i]];
            runCommand(xm::red3::fill(g_manifest->summon, {{"alias", creature.key}, {"count", std::to_string(n)}}), "Summon",
                       xm::trf("Summoned: {}", n > 1 ? std::format("{} x{}", creature.title, n) : creature.title));
        }
}

void addSummons(const PwHost* host)
{
    PwPage* page = host->grid(host->root, "Summon", "Summon", fillCreatures,
                              [](void*, const size_t* tiles, size_t count, int quantity) { summonCreatures(tiles, count, quantity); },
                              nullptr);
    host->decorate(page, "summon", "");
}

void addCatalog(const PwHost* host)
{
    PwPage* page = host->grid(host->root, "Add items", "Add", fillCatalog,
                              [](void*, const size_t* tiles, size_t count, int quantity) { giveItems(tiles, count, quantity); }, nullptr);
    host->decorate(page, "add", "");
}

void addPages(const PwHost* host)
{
    const xm::red3::Manifest& manifest = *g_manifest;
    PwPage* player = host->page(host->root, "Player");
    host->decorate(player, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    xm::modules::giveSections(host, player, manifest.sections);
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(player, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    // What is done once above the switches, as in the other engines' pages.
    addCalls(host, player, manifest.calls);
    static xm::red3::Line gold;
    if (!manifest.gold.empty()) {
        gold = {"Gold to add", manifest.gold, "1000"};
        addAmount(host, player, gold, "Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes gold away).");
    }
    for (const xm::red3::Line& amount : manifest.amounts)
        addAmount(host, player, amount, "Enter, then Enter again, gives this amount; another one typed is kept.");
    addToggles(host, player, manifest.toggles);
    addHeldFlags(host, player);
    addHeldEaches(host, player);
    addMultipliers(host, player);
    g_factors = std::make_unique<FactorState[]>(manifest.factorLines.size());
    addFactors(host, player, false);
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty() && manifest.speed.empty() && manifest.position.empty() &&
        manifest.freeCamera.empty() && std::ranges::none_of(manifest.factorLines, &xm::red3::FactorLine::world))
        return;
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    xm::modules::giveSections(host, world, manifest.sections);
    if (!manifest.speed.empty()) {
        host->choice(world, "Game speed", &g_speed, kSpeedNames, static_cast<int>(std::size(kSpeedNames)));
        host->describe(world, "Slows the whole game down or speeds it up. Set again after each load.");
    }
    addFactors(host, world, true);
    if (!manifest.freeCamera.empty()) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, describedOr("Free camera", "The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, sprint faster)."));
    }
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt",
                                    {characterPlace, moveCharacter, [](std::function<void()> job) { later(std::move(job)); }});
    }
    addCalls(host, world, manifest.worldCalls);
    addToggles(host, world, manifest.worldToggles);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR || !PW_HAS(host, info))
        return false;
    g_host = host;
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto manifest = xm::modules::findManifest(
        host, xm::red3::parseManifest, [](std::string_view text) { return text.find("engine redengine3") != std::string_view::npos; },
        sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no REDengine 3 manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::red3::Manifest(std::move(*manifest));
    if (!sealedTheme.empty() || !g_manifest->theme.empty()) {
        const std::string text = xm::modules::packFile(host, sealedTheme, g_manifest->theme).value_or("");
        if (text.empty())
            say("theme " + g_manifest->theme + " not found in modules/");
        else if (!host->theme(text.c_str(), "modules"))
            say("theme " + g_manifest->theme + " refused (see the line above)");
    }
    if (!sealedTranslations.empty() || !g_manifest->translations.empty()) {
        if (const auto file = xm::modules::packFile(host, sealedTranslations, g_manifest->translations); file && !file->empty()) {
            xm::addTranslations(*file);
            if (PW_HAS(host, addTranslations))
                host->addTranslations(file->c_str());
        } else {
            say("translations " + g_manifest->translations + " not found in modules/");
        }
    }
    if (!g_manifest->build.empty()) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (const std::string build = xm::exeBuild(path); build != g_manifest->build) {
            say(std::format("game updated since its manifest: made on build {}, running {}", g_manifest->build, build));
            host->notify(xm::tr("This game was updated since its menu was made: some of it may no longer work"));
        }
    }
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    if (const std::string error = xm::red3::install(); !error.empty())
        say("console: " + error);
    addPages(host);
    if (g_manifest->catalog() && !g_manifest->inventory.empty())
        addInventory(host);
    if (g_manifest->catalog())
        addCatalog(host);
    if (!g_manifest->summon.empty() && !g_manifest->creatures.empty() && !g_manifest->texts.empty())
        addSummons(host);
    if (!g_manifest->marks.empty())
        addOverlay(host);
    std::thread(work).detach();
    if (!g_manifest->freeCamera.empty())
        std::thread(driveFreeCamera).detach();
    return true;
}
