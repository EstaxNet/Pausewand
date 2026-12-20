// "Game values" module for CryEngine games: infinite health, stamina..., money and the inventory, from a manifest whose
// lines are Lua the game's own script system runs (cry/script, cry/manifest). The counterpart of unreal_values.

#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "core/manifest_syntax.hpp"
#include "cry/manifest.hpp"
#include "overlay.hpp"
#include "world_map.hpp"
#include "cry/pak.hpp"
#include "../common/executable_path.hpp"
#include "cry/script.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/clock.hpp"
#include "../common/factor_choice.hpp"
#include "../common/sections.hpp"
#include "../common/title_state.hpp"
#include "../common/fov.hpp"
#include "../common/free_camera.hpp"
#include "../common/item_details.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/pictures.hpp"
#include "../common/positions.hpp"

#include <pausewand.h>
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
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

const PwHost* g_host = nullptr;
const xm::cry::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

// ---- Lua, from the worker and the overlay's threads (run() queues it for the game's main thread), never from the render
// thread: its callbacks only queue work for the worker.

bool lua(const std::string& chunk, std::string& out)
{
    return xm::cry::run(chunk, out);
}

// A line's error said when it changes, not at each pass; an empty text (the line worked) lets the next error be said.
void sayChanged(std::string& last, const std::string& text)
{
    if (text != last && !text.empty())
        say(text);
    last = text;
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

std::mutex g_workLock;
std::deque<std::function<void()>> g_work;

void later(std::function<void()> work)
{
    std::lock_guard lock(g_workLock);
    g_work.push_back(std::move(work));
}

std::atomic<bool> g_ready = false; // a save is loaded (the ready line said so)
xm::modules::TitleState g_title;   // the title screen (the title line) told to the menu, for its logo (worker only)
std::atomic<bool> g_playing = false; // and its loading is over (the playing line said so, or ready without one)

// Work for a button, run on the worker. Without a save, nothing to act on: refused now rather than run on whatever save
// loads next.
void onWorker(std::function<void()> work)
{
    if (!g_ready) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    later(std::move(work));
}

constexpr int kActionWaitMs = 3000; // what a console command line waits for the game's script update, as lua() does

// What a banner names: "Apple", or "Apple x3" for more than one.
std::string counted(const std::string& title, int count)
{
    return count > 1 ? std::format("{} x{}", title, count) : title;
}

// A line run for an action, on the worker; its outcome said on screen (and in the menu's activity): `done` (in the
// player's language) once it worked, else the game's refusal. With `devMode`, the engine's dev mode is on while it runs
// (a console command line).
void runAction(const std::string& chunk, const std::string& what, const std::string& done, bool devMode = false)
{
    onWorker([chunk, what, done, devMode] {
        std::string out;
        ensureDefined(g_manifest->define); // a save loaded since may have a Lua state of its own
        if (!(devMode ? xm::cry::run(chunk, out, kActionWaitMs, true) : lua(chunk, out))) {
            say(what + ": " + out);
            g_host->notify(xm::trf("{}: the game refused it", xm::tr(what.c_str())).c_str());
            return;
        }
        g_host->notify(done.c_str());
    });
}

// ---- Player page

std::unique_ptr<bool[]> g_holding;              // one per hold line
std::mutex g_shownLock;
std::vector<std::string> g_shown;               // each show line's value, as last read

void shownValue(void* user, char* buffer, std::size_t size)
{
    std::lock_guard lock(g_shownLock);
    const auto i = reinterpret_cast<std::size_t>(user);
    std::snprintf(buffer, size, "%s", i < g_shown.size() ? g_shown[i].c_str() : "");
}

const char* describedOr(const std::string& row, const char* fallback)
{
    return xm::modules::describedOr(g_manifest->descriptions, row, fallback);
}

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
std::unique_ptr<int[]> g_multiplierChosen;      // one per line, the menu's choice
std::vector<float> g_multiplierSet;             // the factor each was last given, 1 (the game's own) at first (worker only)
std::vector<std::vector<float>> g_multiplierOwn; // each line's parameters as the game had them (worker only)
std::unique_ptr<xm::modules::FactorChoice[]> g_multiplierRows; // each line's choice, its options kept for the host

constexpr auto kParamRetryAfter = std::chrono::seconds(10); // a failed search reads the whole library: not at each pass

// Where the engine keeps each RPG parameter of `keys` (key, anything pairs), all of them; none when one is not found,
// said once in the log for `label` and looked for again kParamRetryAfter later (until `nextTry`).
template <class Keys>
std::vector<float*> rpgParams(const Keys& keys, const std::string& label, std::string& lastError,
                              std::chrono::steady_clock::time_point& nextTry)
{
    for (const auto& pair : keys)
        xm::cry::rpgParam(pair.first); // each name's offset first: the structure may be found only through a later one
    std::vector<float*> where;
    for (const auto& pair : keys) {
        float* found = xm::cry::rpgParam(pair.first);
        if (!found) {
            sayChanged(lastError, std::format("{}: parameter {} not found", label, pair.first));
            nextTry = std::chrono::steady_clock::now() + kParamRetryAfter;
            return {};
        }
        where.push_back(found);
    }
    sayChanged(lastError, "");
    return where;
}

void applyParamSwitches(const xm::cry::Manifest& manifest)
{
    static std::vector<std::string> lastError(manifest.paramSwitches.size());
    static std::vector<std::chrono::steady_clock::time_point> nextTry(manifest.paramSwitches.size());
    for (std::size_t i = 0; i < manifest.paramSwitches.size(); ++i) {
        const int on = std::atomic_ref(g_paramSwitches[i]).load() ? 1 : 0;
        if ((!on && g_paramSet[i] < 0) || on == g_paramSet[i] || std::chrono::steady_clock::now() < nextTry[i])
            continue;
        const xm::cry::ParamSwitch& line = manifest.paramSwitches[i];
        const std::vector<float*> where = rpgParams(line.values, line.label, lastError[i], nextTry[i]);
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

// Each parammultiplier line given the factor chosen, once it changed: the parameters found as a paramswitch line's
// are, their own values read before the first change.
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

// The last hexadecimal number of a text ("userdata: 05000000000005FE"), 0 when none.
std::uint64_t lastHex(const std::string& text)
{
    constexpr const char* kDigits = "0123456789abcdefABCDEF";
    const std::size_t end = text.find_last_of(kDigits);
    if (end == std::string::npos)
        return 0;
    const std::size_t before = text.find_last_not_of(kDigits, end);
    const std::size_t start = before == std::string::npos ? 0 : before + 1;
    std::uint64_t value = 0;
    std::from_chars(text.data() + start, text.data() + end + 1, value, 16);
    return value;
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
                owners[i] = lastHex(out);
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

void applyParamMultipliers(const xm::cry::Manifest& manifest)
{
    static std::vector<std::string> lastError(manifest.paramMultipliers.size());
    static std::vector<std::chrono::steady_clock::time_point> nextTry(manifest.paramMultipliers.size());
    for (std::size_t i = 0; i < manifest.paramMultipliers.size(); ++i) {
        const xm::cry::ParamMultiplier& line = manifest.paramMultipliers[i];
        const float factor = g_multiplierRows[i].factor(std::atomic_ref(g_multiplierChosen[i]).load());
        if (factor == g_multiplierSet[i] || std::chrono::steady_clock::now() < nextTry[i])
            continue;
        const std::vector<float*> where = rpgParams(line.keys, line.label, lastError[i], nextTry[i]);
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

// A call line's button: its Lua run when pressed.
void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::cry::Line>& calls)
{
    const auto run = [](const xm::cry::Line& line) { runAction(line.lua, line.label, xm::tr(line.label.c_str())); };
    xm::modules::addWithPicks(host, page, calls, [](const xm::cry::Line& line) { return line.pick; }, [host, page](const xm::cry::Line& call) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::cry::Line*>(user);
            runAction(line->lua, line->label, xm::tr(line->label.c_str()));
        }, const_cast<xm::cry::Line*>(&call));
        host->describe(page, describedOr(call.label, "Through the game's own function: its interface and saves follow."));
    }, run);
}

// ---- The levels page (the manifest's levels and level lines): a slider per level, the game's as last read. One the
// player moves is given to the game, then read back: a level the game refuses goes back to its own.
struct Level {
    float slider = 0;           // the menu's row (render thread); the worker writes it, as read, while the player leaves it
    std::optional<float> given; // what the worker last wrote in it: another value is the player's (worker only)
    bool known = false;         // the character has it: a row (under g_levelsLock)
    std::string title;          // the row's text: the line's answer, or its label (under g_levelsLock)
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
                             xm::cry::fill(manifest.levels[i].lua, {{"level", value}}), i + 1, kLevelError);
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
            sayChanged(lastError, "level " + manifest.levels[i].label + ": " + answer.substr(kLevelError.size()));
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
    PwPage* page = host->page(host->root, "Player");
    host->decorate(page, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    xm::modules::giveSections(host, page, manifest.sections);
    g_shown.resize(manifest.shows.size());
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(page, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    addCalls(host, page, manifest.calls);
    // Money: an amount, 1,000 at first, added at each Enter; one typed instead is kept for the next times.
    if (!manifest.gold.empty()) {
        static char amount[16] = "1000";
        static const std::string file = "gold/" + std::filesystem::path(manifest.exe).stem().string() + ".txt";
        char kept[sizeof(amount)] = {};
        if (const std::size_t size = g_host->fileRead(file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
            std::memcpy(amount, kept, sizeof(kept));
        static const std::string label = xm::syntax::goldLabel(manifest.currency);
        host->text(page, label.c_str(), amount, sizeof(amount), [](void*) {
            if (const int count = std::atoi(amount))
                runAction(xm::cry::fill(g_manifest->gold, {{"count", std::to_string(count)}}), label.c_str(),
                          xm::syntax::goldNotice(g_manifest->currency, count));
            g_host->fileWrite(file.c_str(), amount, std::strlen(amount));
        }, nullptr);
        host->describe(page, xm::syntax::goldHelp(manifest.currency));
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
        // In English: the menu translates the phrase when it knows it, and keeps the player's choice under this name.
        const std::string text = hold.whole ? hold.label : "Infinite " + hold.label;
        host->toggle(page, text.c_str(), &g_holding[i]);
        host->describe(page, describedOr(text, hold.whole ? "The game keeps this while it is on."
                                                          : xm::later("Keeps {} at its maximum.", hold.label).c_str()));
    }
    for (std::size_t i = 0; i < manifest.switches.size(); ++i)
        if (manifest.switches[i].onPlayerPage)
            addSwitch(host, page, i);
    for (std::size_t i = 0; i < manifest.paramSwitches.size(); ++i) {
        const std::string& label = manifest.paramSwitches[i].label;
        host->toggle(page, label.c_str(), &g_paramSwitches[i]);
        host->describe(page, describedOr(label, "The game's own parameters, as a mod of its tables sets them: given back when switched off."));
    }
    for (std::size_t i = 0; i < manifest.crosshairs.size(); ++i) {
        const std::string& label = manifest.crosshairs[i].label;
        host->toggle(page, label.c_str(), &g_crosshairs[i]);
        host->describe(page, describedOr(label, "A dot at the screen's centre while you aim."));
    }
    for (std::size_t i = 0; i < manifest.timerHolds.size(); ++i) {
        const std::string& label = manifest.timerHolds[i].label;
        host->toggle(page, label.c_str(), &g_timerHolds[i]);
        host->describe(page, describedOr(label, "Kept from running out while on, after each load too."));
    }
    for (std::size_t i = 0; i < manifest.paramMultipliers.size(); ++i) {
        const xm::cry::ParamMultiplier& line = manifest.paramMultipliers[i];
        g_multiplierRows[i].add(host, page, line.label, &g_multiplierChosen[i], line.factors);
        host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

// ---- World page: the game's speed, and positions saved and gone back to (the manifest's speed, position and teleport
// lines). The same rows, texts and file as an Unreal game's.

constexpr const char* kSpeedNames[] = {"x0.25", "x0.5", "x1", "x2", "x4"};
constexpr const char* kSpeedValues[] = {"0.25", "0.5", "1", "2", "4"};
constexpr int kSpeedNormal = 2;    // x1
int g_speed = kSpeedNormal;        // the menu keeps the player's choice
std::atomic<int> g_speedSet = -1;  // the choice last given to the game; -1: give it again (a save loaded)
bool g_speedGiven = false;         // a speed was given once: x1 is then given back too (worker only)

// Given to the game when it changes, and again after each load: by the worker. x1 is not given while nothing else was:
// the game's own time scale (a slowed scene) is left alone.
void applySpeed(const xm::cry::Manifest& manifest)
{
    static std::string lastError;
    const int speed = std::atomic_ref(g_speed).load();
    if (manifest.speed.empty() || speed == g_speedSet || speed < 0 || speed >= static_cast<int>(std::size(kSpeedValues)))
        return;
    if (speed == kSpeedNormal && !g_speedGiven) {
        g_speedSet = speed;
        return;
    }
    std::string out;
    if (lua(xm::cry::fill(manifest.speed, {{"speed", kSpeedValues[speed]}}), out)) {
        g_speedSet = speed;
        g_speedGiven = true;
        sayChanged(lastError, "");
    } else {
        sayChanged(lastError, "speed line: " + out);
    }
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
    static std::vector<std::string> lastError(manifest.switches.size());
    static std::vector<std::chrono::steady_clock::time_point> nextTry(manifest.switches.size()); // +object lines' only
    for (std::size_t i = 0; i < manifest.switches.size(); ++i) {
        const int on = std::atomic_ref(g_switches[i]).load() ? 1 : 0;
        // Off and never given: the game's own state left alone. Given already and not to give again: nothing to do.
        if ((!on && g_switchesSet[i] < 0) || (on == g_switchesSet[i] && !g_switchesAgain[i]) || std::chrono::steady_clock::now() < nextTry[i])
            continue;
        std::string out;
        const xm::cry::Line& line = manifest.switches[i];
        if (line.object)
            out = xm::cry::holdObject(line.object->name, line.object->offset, on ? std::optional(line.object->value) : std::nullopt);
        const bool given = line.object    ? out.empty()
                           : line.console ? xm::cry::run(consoleChunk(on ? line.lua : line.off), out, kActionWaitMs, true)
                                          : lua(xm::cry::fill(line.lua, {{"on", on ? "true" : "false"}}), out);
        if (given) {
            g_switchesSet[i] = on;
            g_switchesAgain[i] = false;
            sayChanged(lastError[i], "");
        } else {
            sayChanged(lastError[i], line.label + ": " + out);
            if (line.object)
                nextTry[i] = std::chrono::steady_clock::now() + kParamRetryAfter;
        }
    }
}

// After a load (or what may be one: no answer), what the game forgets is given again.
void giveAgain()
{
    g_speedSet = -1;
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
    if (!lua(xm::cry::fill(g_manifest->teleport, xm::modules::positions::coordinates(place)), why))
        return false;
    const std::lock_guard lock(g_flyLock);
    g_flyPlace = {static_cast<float>(place.x), static_cast<float>(place.y), static_cast<float>(place.z)};
    return true;
}

// A command line's button: its console command run with the engine's dev mode on.
void addCommands(const PwHost* host, PwPage* page, const std::vector<xm::cry::Line>& commands)
{
    const auto run = [](const xm::cry::Line& line) { runAction(consoleChunk(line.lua), line.label, xm::tr(line.label.c_str()), true); };
    xm::modules::addWithPicks(host, page, commands, [](const xm::cry::Line& line) { return line.pick; }, [host, page](const xm::cry::Line& command) {
        host->action(page, command.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::cry::Line*>(user);
            runAction(consoleChunk(line->lua), line->label, xm::tr(line->label.c_str()), true);
        }, const_cast<xm::cry::Line*>(&command));
        host->describe(page, describedOr(command.label, "Through the game's own console command."));
    }, run);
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

// The view put at `view`; its error said once in the log.
void placeCamera(const CameraView& view, std::string& lastError)
{
    const freecam::Axes axes = freecam::axesOf(view.yaw, view.pitch);
    const auto number = [](float value) { return std::format("{}", value); };
    std::string out;
    const bool placed = lua(xm::cry::fill(partOf(g_manifest->freeCamera, false), {{"x", number(view.x)}, {"y", number(view.y)}, {"z", number(view.z)},
                                                                    {"dx", number(axes.ahead[0])}, {"dy", number(axes.ahead[1])},
                                                                    {"dz", number(axes.ahead[2])}}),
                            out);
    sayChanged(lastError, placed ? "" : "freecamera line: " + out);
}

constexpr float kLongestCameraStep = 0.1f; // seconds: a frame longer than this moves the camera this much at most

// The seconds since `last`, which becomes now, `most` at most (a long wait: no leap): a driver's frame.
float frameSeconds(std::chrono::steady_clock::time_point& last, float most)
{
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - last).count();
    last = now;
    return std::min(seconds, most);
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
    CameraView view;
    freecam::Keys keys;
    std::string lastError;
    const auto giveBack = [&] {
        std::string out;
        if (!lua(partOf(g_manifest->freeCamera, true), out))
            say("freecamera line: " + out);
        g_host->holdInput(false);
        timeEndPeriod(1);
        driven = false;
    };
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(freecam::kFrame);
        const float seconds = frameSeconds(last, kLongestCameraStep);
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const auto window = static_cast<HWND>(g_host->window());
        const bool wanted = std::atomic_ref(g_freeCamera).load();
        if (driven && !g_playing.load()) { // a load: the game's own view comes back
            giveBack();
            dropFreeCamera("a load", "Free camera turned off: the game took its view back");
            continue;
        }
        if (wanted && !driven && g_playing.load()) {
            const auto start = cameraNow();
            if (!start) {
                dropFreeCamera("the camera line gave no view", "Free camera not available in this game");
                continue;
            }
            if (std::atomic_ref(g_fly).exchange(false)) // the flight lands at its driver's next frame
                g_host->notify(xm::tr("Fly turned off: the free camera is on"));
            view = *start;
            keys = movementKeys(window);
            timeBeginPeriod(1); // the 16 ms sleeps, not Windows' 15.6 ms ticks rounded up
            g_host->holdInput(true);
            driven = true;
            placeCamera(view, lastError);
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
        placeCamera(view, lastError);
    }
}


// ---- Fly (the fly line, with the position, teleport and camera lines): the character held in the air and moved from its
// own thread about 60 times a second where the player's keys take it, along the view across the ground, jump up, crouch
// down, sprint faster. The mouse stays the game's. A load lands it; the free camera and flying exclude each other.

constexpr float kLongestFlyStep = 0.1f;     // seconds: a frame longer than this moves the character this much at most

void driveFly()
{
    bool flying = false;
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
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(freecam::kFrame);
        const float seconds = frameSeconds(last, kLongestFlyStep);
        const auto window = static_cast<HWND>(g_host->window());
        const bool wanted = std::atomic_ref(g_fly).load();
        if (flying && !g_playing.load()) { // a load: on the ground again
            land();
            dropFly("a load");
            continue;
        }
        if (wanted && !flying && g_playing.load()) {
            if (std::atomic_ref(g_freeCamera).exchange(false)) // its driver gives the view back at its next frame
                g_host->notify(xm::tr("Free camera turned off: flying is on"));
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
        const float step = (motion.fast ? freecam::kFastSpeed : freecam::kSpeed) * seconds;
        std::array<float, 3> place;
        {
            const std::lock_guard lock(g_flyLock);
            g_flyPlace[0] += (motion.forward * ground.ahead[0] + motion.side * ground.right[0]) * step;
            g_flyPlace[1] += (motion.forward * ground.ahead[1] + motion.side * ground.right[1]) * step;
            g_flyPlace[2] += motion.up * step;
            place = g_flyPlace;
        }
        run(xm::cry::fill(g_manifest->teleport, {{"x", std::format("{}", place[0])}, {"y", std::format("{}", place[1])},
                                                  {"z", std::format("{}", place[2])}}));
    }
}

void addWorldPage(const PwHost* host)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    if (manifest.speed.empty() && manifest.position.empty() && manifest.worldCalls.empty() && manifest.commands.empty() &&
        manifest.freeCamera.empty() && manifest.fly.empty() && std::ranges::all_of(manifest.switches, &xm::cry::Line::onPlayerPage))
        return;
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    xm::modules::giveSections(host, world, manifest.sections);
    if (!manifest.speed.empty()) {
        host->choice(world, "Game speed", &g_speed, kSpeedNames, static_cast<int>(std::size(kSpeedNames)));
        host->describe(world, "Slows the whole game down or speeds it up. Set again after each load.");
    }
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt",
                                    {characterPlace, moveCharacter, onWorker});
    }
    if (!manifest.freeCamera.empty()) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, describedOr("Free camera", "The view leaves the character: the mouse turns it as the game's camera, the game's movement keys move it along the view (jump up, crouch down, sprint faster)."));
    }
    if (!manifest.fly.empty()) {
        host->toggle(world, "Fly", &g_fly);
        host->describe(world, describedOr("Fly", "The character flies with the game's own keys: moving along the view, jump (or E) up, crouch (or Q) down, sprint faster."));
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

int g_fovChoice = xm::modules::fov::kNone; // the menu keeps the player's choice

// The fov line's answer, a view in degrees; nullopt for anything else (nil while the camera is not made yet).
std::optional<double> viewDegrees(const std::string& text)
{
    double degrees = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), degrees);
    namespace fov = xm::modules::fov;
    if (error != std::errc() || end != text.data() + text.size() || !std::isfinite(degrees) || degrees <= fov::kLeast ||
        degrees >= fov::kMost)
        return std::nullopt;
    return degrees;
}

void addFieldOfView(const PwHost* host)
{
    if (g_manifest->fov.empty())
        return;
    PwPage* own = host->page(host->root, "Pausewand"); // the menu's own, as in an Unreal game
    namespace fov = xm::modules::fov;
    host->choice(own, "Field of view", &g_fovChoice, fov::kNames, static_cast<int>(std::size(fov::kNames)));
    host->describe(own, describedOr("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
}

// On the worker, at each pass. Nothing is written while the choice is +0° and nothing was added before.
void holdFieldOfView(const xm::cry::Manifest& manifest)
{
    static xm::modules::fov::Holder holder;
    static std::string lastError;
    if (manifest.fov.empty())
        return;
    const std::string error = holder.hold(
        std::atomic_ref(g_fovChoice).load(),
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
            const bool done = lua(xm::cry::fill(manifest.setFov, {{"degrees", std::format("{:.4f}", degrees)}}), out);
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

std::mutex g_itemsLock;
std::vector<Item> g_carried, g_catalog;   // as last read, for the grids
std::vector<Item> g_carriedShown, g_catalogShown; // what each grid's tiles were filled from (render thread)
bool g_catalogRead = false, g_carriedRead = false;
std::atomic<long long> g_carriedWanted = 0; // when the Inventory grid last asked (ms): read while it is open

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
    const xm::cry::Icons& icons = *g_manifest->icons;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::string error;
    if (!pak.open(std::filesystem::path(exe).parent_path() / std::filesystem::path(std::u8string(icons.pak.begin(), icons.pak.end())), error)) {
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
    g_carriedWanted = nowMs();
    {
        std::lock_guard lock(g_itemsLock);
        if (!g_carriedRead) {
            g_host->decorate(page, "inventory", "");
            g_host->loading(page, g_ready ? "Reading the items carried" : "Load a save first");
            return;
        }
        g_carriedShown = labelled(g_carried);
    }
    g_host->decorate(page, "inventory", xm::later("Items carried: {}", g_carriedShown.size()).c_str());
    for (const Item& item : g_carriedShown) {
        g_host->tile(page, item.title.c_str(), xm::tr(item.group.c_str()), std::format("x {}", item.count).c_str(), "", false);
        g_pictures.show(g_host, page, item.icon);
        g_host->describe(page, described(item).c_str());
    }
    g_pictures.loading(g_host, page);
}

void fillCatalog(PwPage* page, void*)
{
    std::unordered_map<std::string, int> carried;
    {
        std::lock_guard lock(g_itemsLock);
        if (!g_catalogRead) {
            g_host->decorate(page, "add", "");
            g_host->loading(page, g_ready ? "Reading the catalog" : "Load a save first");
            return;
        }
        if (g_catalogShown.size() != g_catalog.size())
            g_catalogShown = labelled(g_catalog);
        for (const Item& item : g_carried)
            carried[item.key] += item.count;
    }
    g_carriedWanted = nowMs(); // the quantities carried, beside the catalog's tiles
    g_host->decorate(page, "add", xm::later("Items in the catalog: {}", g_catalogShown.size()).c_str());
    for (const Item& item : g_catalogShown) {
        const auto found = carried.find(item.key);
        g_host->tile(page, item.title.c_str(), xm::tr(item.group.c_str()),
                     found == carried.end() ? "" : std::format("x {}", found->second).c_str(), "", false);
        g_pictures.show(g_host, page, item.icon);
        g_host->describe(page, described(item).c_str());
    }
    g_pictures.loading(g_host, page);
}

// The give or remove line, on the items picked; the carried list read again right after. `done` says one done ("Added
// {}", its title and quantity in place).
void act(const std::vector<Item>& shown, const std::string& line, const char* what, const char* done, const size_t* tiles, size_t count,
         int quantity)
{
    if (!g_ready) { // said once, not once per tile
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    // One chunk per item: one the game refuses leaves the others done.
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < shown.size()) {
            const Item& item = shown[tiles[i]];
            const int n = std::max(quantity, 1);
            runAction(xm::cry::fill(line, {{"key", item.key}, {"count", std::to_string(n)}}), what,
                      xm::trf(done, counted(item.title, n)));
        }
    g_carriedWanted = nowMs();
}

// ---- Summon page (the manifest's creature lines): creatures made where the player looks, as the engine's own spawners
// make theirs, so that their AI runs; the same grid as an Unreal game's.

std::mutex g_summonLock;
std::vector<std::vector<std::string>> g_summoned; // per creature line: the names of the creatures made (under g_summonLock)
std::unordered_map<std::string, std::uintptr_t> g_classes; // entity class name -> its class (worker only)
constexpr float kSummonAhead = 8;   // metres ahead of the player
constexpr float kSummonSpacing = 1.5; // metres between creatures made together
constexpr int kMostSummonedAtOnce = 10; // per tile and press, as on an Unreal game's page: each waits for a game frame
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
    if (lua(chunk, out) && out.find(": ") != std::string::npos) {
        std::uintptr_t entity = 0;
        const std::string hex = out.substr(out.find(": ") + 2, 16);
        std::from_chars(hex.data(), hex.data() + hex.size(), entity, 16);
        found = xm::cry::entityClassOf(entity);
    }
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
        "return table.concat(o, ';')", count, kSummonAhead, kSummonSpacing);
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
    g_host->notify(xm::trf("Summoned: {}", counted(title, made)).c_str());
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
    g_host->notify(xm::trf("Removed {}", counted(title, removed)).c_str());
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
        g_host->tile(page, xm::tr(what.title.c_str()), xm::tr(what.group.c_str()), made ? std::format("x {}", made).c_str() : "", "", false);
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
    PwPage* page = host->grid(host->root, "Summon", "Summon", fillSummons, [](void*, const size_t* tiles, size_t count, int quantity) {
        for (size_t i = 0; i < count; ++i)
            if (tiles[i] < g_manifest->summons.size())
                onWorker([line = tiles[i], quantity] { summon(line, std::clamp(quantity, 1, kMostSummonedAtOnce)); });
    }, nullptr);
    host->alternate(page, "Remove", [](void*, const size_t* tiles, size_t count, int quantity) {
        for (size_t i = 0; i < count; ++i)
            if (tiles[i] < g_manifest->summons.size())
                onWorker([line = tiles[i], quantity] { unsummon(line, std::max(quantity, 1)); });
    }, nullptr);
    host->decorate(page, "summon", "");
}

void addInventory(const PwHost* host)
{
    PwPage* carried = host->grid(host->root, "Inventory", "Add", fillCarried, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->give, "Add", "Added {}", tiles, count, quantity);
    }, nullptr);
    host->alternate(carried, "Remove", [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->remove, "Remove", "Removed {}", tiles, count, quantity);
    }, nullptr);
    host->decorate(carried, "inventory", "");
    PwPage* catalog = host->grid(host->root, "Add items", "Add", fillCatalog, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_catalogShown, g_manifest->give, "Add", "Added {}", tiles, count, quantity);
    }, nullptr);
    host->decorate(catalog, "add", "");
}

// ---- The worker: the script system hooked, then the held values, the values shown, the inventory and the actions.

using namespace std::chrono_literals;
constexpr auto kPass = 250ms;                // the worker's pace: a held value is set again four times a second
constexpr long long kShownEveryMs = 1000;    // the values shown, read again
constexpr long long kCarriedEveryMs = 1000;  // the items carried, read again while a grid wants them
constexpr long long kCarriedWantedMs = 3000; // a grid filled within this long still wants them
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
    std::string out;
    if (manifest.playing.empty())
        g_playing = true;
    else if (lua(manifest.playing, out))
        g_playing = out == "true";
}

// Whether a save is loaded, by the ready line; nullopt when the game gave no answer (a long frame, a loading screen):
// things stay as they were, but the speed is given again. A save leaving takes its items, the actions asked for it and
// the playing state.
std::optional<bool> checkReady(const xm::cry::Manifest& manifest)
{
    std::string out;
    if (!manifest.ready.empty() && !lua(manifest.ready, out)) {
        giveAgain(); // a loading screen maybe, one save loaded from another without ready going false
        return std::nullopt;
    }
    const bool ready = manifest.ready.empty() || out == "true";
    if (ready != g_ready) {
        g_ready = ready;
        giveAgain();
        say(ready ? "a save is loaded" : "no save loaded");
        if (!ready) { // the next save's items, not this one's
            std::lock_guard lock(g_itemsLock);
            g_carriedRead = false;
            g_carried.clear();
        }
    }
    if (!ready) {
        g_playing = false;
        static bool said = false;
        if (!said && !out.empty() && out != "false")
            say("ready line: " + out);
        said = true;
        std::lock_guard lock(g_workLock);
        if (!g_work.empty()) { // asked for the save that went: not run on the next one, and said so
            g_work.clear();
            g_host->notify(xm::tr("Load a save first"));
        }
    }
    return ready;
}

// Each hold line on its own: one failing (after a game update) leaves the others held. Its error is said when it
// changes only: four times a second otherwise.
void hold(const xm::cry::Manifest& manifest)
{
    static std::vector<std::string> lastError(manifest.holds.size());
    std::string out;
    for (std::size_t i = 0; i < manifest.holds.size(); ++i)
        if (std::atomic_ref(g_holding[i]).load() && !lua(manifest.holds[i].lua, out) && out != lastError[i])
            say("hold " + manifest.holds[i].label + ": " + (lastError[i] = out));
}

// The actions asked for since the last pass; whether there were any.
bool runQueued()
{
    bool ran = false;
    for (;;) {
        std::function<void()> next;
        {
            std::lock_guard lock(g_workLock);
            if (g_work.empty())
                return ran;
            next = std::move(g_work.front());
            g_work.pop_front();
        }
        next();
        ran = true;
    }
}

void readShown(const xm::cry::Manifest& manifest)
{
    std::string out;
    for (std::size_t i = 0; i < manifest.shows.size(); ++i) {
        const bool ok = lua(manifest.shows[i].lua, out);
        std::lock_guard lock(g_shownLock);
        g_shown[i] = ok ? out : "?";
    }
}

// The catalog, once: its pictures then read on a thread of their own, the held values going on meanwhile.
void readCatalog(const xm::cry::Manifest& manifest)
{
    static std::string lastError; // said when it changes only
    std::string out;
    ensureDefined(manifest.define);
    if (!lua(manifest.catalog, out)) {
        if (out != lastError)
            say("catalog line: " + (lastError = out));
        return;
    }
    auto items = parseItems(out);
    say(std::format("catalog: {} items", items.size()));
    auto labels = labelsOf(items);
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
        if (out != lastError)
            say("carried line: " + (lastError = out));
        return;
    }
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
    long long lastShown = 0, lastCarried = 0, catalogTried = -kCatalogRetryMs;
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
        if (runQueued())
            lastCarried = 0; // what an action changed, read at once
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
        if (now - g_carriedWanted < kCarriedWantedMs && now - lastCarried >= kCarriedEveryMs) {
            lastCarried = now;
            readCarried(manifest);
        }
    }
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR || !PW_HAS(host, info))
        return false;
    host = xm::modules::codedHost(host);
    g_host = host;
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto manifest = xm::modules::findManifest(host, xm::cry::parseManifest, xm::modules::anyManifest, sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no CryEngine manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::cry::Manifest(std::move(*manifest));
    xm::modules::giveTheme(host, sealedTheme, g_manifest->theme);
    xm::modules::giveTranslations(host, sealedTranslations, g_manifest->translations);
    // The game's code is in the script DLL: its build tells an update, not the small launcher executable.
    if (!g_manifest->build.empty()) {
        wchar_t path[MAX_PATH] = {};
        const HMODULE script = g_manifest->script.empty() ? nullptr : GetModuleHandleA(g_manifest->script.c_str());
        GetModuleFileNameW(script, path, MAX_PATH);
        if (!g_manifest->script.empty() && !script)
            say(g_manifest->script + " not loaded yet: the game's build not checked");
        else
            xm::modules::sayIfUpdated(host, path, g_manifest->build);
    }
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    holdUntilPlaying(*g_manifest); // held from the start: the menu then offers no title screen's logo (worker not started)
    g_paramSwitches = std::make_unique<bool[]>(g_manifest->paramSwitches.size());
    g_timerHolds = std::make_unique<bool[]>(g_manifest->timerHolds.size());
    g_crosshairs = std::make_unique<bool[]>(g_manifest->crosshairs.size());
    g_paramSet.assign(g_manifest->paramSwitches.size(), -1);
    g_paramOwn.assign(g_manifest->paramSwitches.size(), {});
    g_multiplierChosen = std::make_unique<int[]>(g_manifest->paramMultipliers.size());
    g_multiplierSet.assign(g_manifest->paramMultipliers.size(), 1.0f);
    g_multiplierOwn.assign(g_manifest->paramMultipliers.size(), {});
    g_multiplierRows = std::make_unique<xm::modules::FactorChoice[]>(g_manifest->paramMultipliers.size());
    g_switches = std::make_unique<bool[]>(g_manifest->switches.size()); // shown on the Player and World pages
    g_switchesSet.assign(g_manifest->switches.size(), -1);
    g_switchesAgain.assign(g_manifest->switches.size(), false);
    addPlayerPage(host);
    addWorldPage(host);
    addFieldOfView(host);
    // The overlay waits for the loading's end: a first drawing before it leaves the menu invisible in one game.
    cryoverlay::start(host, *g_manifest, {lua, [] { return g_playing.load() && g_defined.load(); }, say,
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
                           return moveCharacter({where.level, where.x, where.y, where.z}, why);
                       },
                       [](std::function<void()> job) {
                           if (g_ready) // a move asked while no save is in is dropped, unsaid
                               later(std::move(job));
                       },
                       lua},
                      g_manifest->worldMaps, g_manifest->mapPins ? &*g_manifest->mapPins : nullptr, g_manifest->mapThings);
    if (g_manifest->inventory())
        addInventory(host);
    if (!g_manifest->summons.empty())
        addSummons(host);
    std::thread(work).detach();
    if (!g_manifest->freeCamera.empty())
        std::thread(driveFreeCamera).detach();
    if (!g_manifest->fly.empty())
        std::thread(driveFly).detach();
    return true;
}
