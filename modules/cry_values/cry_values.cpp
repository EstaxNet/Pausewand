// "Game values" module for CryEngine games: infinite health, stamina..., money and the inventory, from a manifest whose
// lines are Lua the game's own script system runs (cry/script, cry/manifest). The counterpart of unreal_values.

#include "core/build.hpp"
#include "core/i18n.hpp"
#include "cry/manifest.hpp"
#include "overlay.hpp"
#include "cry/pak.hpp"
#include "cry/script.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif

#include <pausewand.h>
#include <windows.h>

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

// ---- The manifest, in Pausewand.pak (as unreal_values finds its own)

std::optional<std::string> stored(const std::string& name)
{
    const std::size_t size = g_host->fileRead(name.c_str(), nullptr, 0);
    if (size == static_cast<std::size_t>(-1))
        return std::nullopt;
    std::string content(size, '\0');
    g_host->fileRead(name.c_str(), content.data(), content.size());
    return content;
}

std::vector<std::string> storedNames(const std::string& prefix)
{
    std::vector<std::string> names;
    g_host->fileList(prefix.c_str(), [](const char* name, void* user) { static_cast<std::vector<std::string>*>(user)->push_back(name); },
                     &names);
    return names;
}

std::optional<xm::pack::Files> openPack(const std::string& content, std::string& error)
{
#ifdef XM_PACK_KEYS
    const xm::pack::Bytes bytes(content.begin(), content.end());
    std::array<std::uint8_t, 32> secret{}; // kept as two halves; whole only here, on the stack
    for (std::size_t i = 0; i < secret.size(); ++i)
        secret[i] = xm::packkeys::kSecretA[i] ^ xm::packkeys::kSecretB[i];
    auto files = xm::pack::open(bytes, secret, xm::packkeys::kPublic, error);
    secret.fill(0);
    return files;
#else
    (void)content;
    error = "this build of the module opens no packs";
    return std::nullopt;
#endif
}

bool forGame(const xm::cry::Manifest& manifest)
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return _wcsicmp(std::filesystem::path(exe).filename().c_str(), std::filesystem::path(manifest.exe).filename().c_str()) == 0;
}

bool endsWith(const std::string& name, std::string_view end)
{
    return name.size() > end.size() && _stricmp(name.c_str() + name.size() - end.size(), end.data()) == 0;
}

// The running game's manifest, among the sealed packs then the plain manifests of modules/; `theme` and `translations`
// receive what a pack holds besides.
std::optional<xm::cry::Manifest> findManifest(std::string& theme, std::string& translations)
{
    const auto names = storedNames("modules/");
    for (const std::string& name : names) {
        if (!endsWith(name, ".pwpack"))
            continue;
        std::string error;
        const auto content = stored(name);
        auto files = content ? openPack(*content, error) : std::nullopt;
        const std::string* text = files ? xm::pack::find(*files, "manifest") : nullptr;
        auto manifest = text ? xm::cry::parseManifest(*text, error) : std::nullopt;
        const bool ours = manifest && forGame(*manifest);
        if (const std::string* sealed = ours ? xm::pack::find(*files, "theme") : nullptr)
            theme = *sealed;
        if (const std::string* sealed = ours ? xm::pack::find(*files, "translations") : nullptr)
            translations = *sealed;
        if (files)
            xm::pack::wipe(*files);
        if (!manifest)
            say(std::format("{}: {}", name, files && !text ? "no manifest in the pack" : error));
        else if (ours) {
            say(name + ": sealed manifest opened");
            return manifest;
        }
    }
    for (const std::string& name : names) {
        if (!endsWith(name, ".manifest"))
            continue;
        std::string error;
        auto manifest = xm::cry::parseManifest(stored(name).value_or(""), error);
        if (!manifest)
            say(std::format("{}: {}", name, error));
        else if (forGame(*manifest))
            return manifest;
    }
    return std::nullopt;
}

std::optional<std::string> packFile(const std::string& sealed, const std::string& name)
{
    return !sealed.empty() ? std::optional(sealed) : stored("modules/" + name);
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
    const auto found = g_manifest->descriptions.find(row);
    return found != g_manifest->descriptions.end() ? found->second.c_str() : fallback;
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

void applyParamSwitches(const xm::cry::Manifest& manifest)
{
    constexpr auto kRetryAfter = std::chrono::seconds(10); // a failed search reads the whole code: not at each pass
    static std::vector<std::string> lastError(manifest.paramSwitches.size());
    static std::vector<std::chrono::steady_clock::time_point> nextTry(manifest.paramSwitches.size());
    for (std::size_t i = 0; i < manifest.paramSwitches.size(); ++i) {
        const int on = std::atomic_ref(g_paramSwitches[i]).load() ? 1 : 0;
        if ((!on && g_paramSet[i] < 0) || on == g_paramSet[i] || std::chrono::steady_clock::now() < nextTry[i])
            continue;
        const xm::cry::ParamSwitch& line = manifest.paramSwitches[i];
        for (const auto& [key, value] : line.values)
            xm::cry::rpgParam(key); // each name's offset first: the structure may be found only through a later one
        std::vector<float*> where;
        for (const auto& [key, value] : line.values)
            if (float* found = xm::cry::rpgParam(key))
                where.push_back(found);
            else
                break;
        if (where.size() != line.values.size()) {
            // tried again later: the switch shows what the player chose, not what the game has
            sayChanged(lastError[i], std::format("{}: parameter {} not found", line.label, line.values[where.size()].first));
            nextTry[i] = std::chrono::steady_clock::now() + kRetryAfter;
            continue;
        }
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
        sayChanged(lastError[i], "");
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
    for (const xm::cry::Line& call : calls) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::cry::Line*>(user);
            runAction(line->lua, line->label, xm::tr(line->label.c_str()));
        }, const_cast<xm::cry::Line*>(&call));
        host->describe(page, describedOr(call.label, "Through the game's own function: its interface and saves follow."));
    }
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
        host->text(page, "Gold to add", amount, sizeof(amount), [](void*) {
            if (const int count = std::atoi(amount))
                runAction(xm::cry::fill(g_manifest->gold, {{"count", std::to_string(count)}}), "Gold to add",
                          count > 0 ? xm::trf("Added {} gold", count) : xm::trf("Removed {} gold", -count));
            g_host->fileWrite(file.c_str(), amount, std::strlen(amount));
        }, nullptr);
        host->describe(page, "Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes gold away).");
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

void applySwitches(const xm::cry::Manifest& manifest)
{
    static std::vector<std::string> lastError(manifest.switches.size());
    for (std::size_t i = 0; i < manifest.switches.size(); ++i) {
        const int on = std::atomic_ref(g_switches[i]).load() ? 1 : 0;
        // Off and never given: the game's own state left alone. Given already and not to give again: nothing to do.
        if ((!on && g_switchesSet[i] < 0) || (on == g_switchesSet[i] && !g_switchesAgain[i]))
            continue;
        std::string out;
        if (lua(xm::cry::fill(manifest.switches[i].lua, {{"on", on ? "true" : "false"}}), out)) {
            g_switchesSet[i] = on;
            g_switchesAgain[i] = false;
            sayChanged(lastError[i], "");
        } else {
            sayChanged(lastError[i], manifest.switches[i].label + ": " + out);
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

struct Position {
    std::string map, name;
    double x = 0, y = 0, z = 0;
    std::uint32_t id = 0; // while the game runs: names change, ids do not
};
constexpr std::size_t kKeptPositions = 20;
std::mutex g_positionsLock;
std::vector<Position> g_positions;   // newest last
std::optional<Position> g_lastPoint; // where the character was before the last teleport
std::uint32_t g_nextPositionId = 1;
std::string g_positionsFile;         // in the player's files: teleport/<exe>.txt, as for an Unreal game

struct PositionRow {
    std::uint32_t id;
    char name[64];
};
std::deque<PositionRow> g_positionRows; // what the Saved positions page shows, at stable addresses for its pages

// One line per position: map, name, then "x y z", split by tabs.
void savePositions() // under g_positionsLock
{
    std::string text;
    for (const Position& p : g_positions)
        text += std::format("{}\t{}\t{:.3f} {:.3f} {:.3f}\n", p.map, p.name, p.x, p.y, p.z);
    g_host->fileWrite(g_positionsFile.c_str(), text.data(), text.size());
}

void loadPositions()
{
    std::istringstream file(stored(g_positionsFile).value_or(""));
    for (std::string line; std::getline(file, line);) {
        const auto a = line.find('\t'), b = line.find('\t', a + 1);
        if (a == std::string::npos || b == std::string::npos)
            continue;
        // A file edited by hand may hold anything: a line that does not read is left out.
        if (const auto place = xm::cry::parsePlace(line.substr(b + 1) + " " + line.substr(0, a)))
            g_positions.push_back({place->map, line.substr(a + 1, b - a - 1), place->x, place->y, place->z, g_nextPositionId++});
    }
}

// Where the character stands, by the position line: on the worker.
std::optional<xm::cry::Place> here()
{
    std::string out;
    if (!lua(g_manifest->position, out))
        say("position line: " + out);
    return xm::cry::parsePlace(out);
}

void savePosition(void*)
{
    onWorker([] {
        const auto place = here();
        if (!place) {
            g_host->notify(xm::tr("The position could not be read"));
            return;
        }
        const std::lock_guard lock(g_positionsLock);
        int number = 1;
        for (const Position& position : g_positions)
            if (position.name.starts_with("Position "))
                number = std::max(number, std::atoi(position.name.c_str() + 9) + 1);
        g_positions.push_back({place->map, std::format("Position {}", number), place->x, place->y, place->z, g_nextPositionId++});
        if (g_positions.size() > kKeptPositions)
            g_positions.erase(g_positions.begin());
        savePositions();
        say("teleport: " + g_positions.back().name + " saved in " + place->map);
        g_host->notify(xm::trf("Position saved: {}", g_positions.back().name).c_str());
    });
}

// Moves the character to `target`, keeping where it was as the last point.
void teleport(Position target)
{
    onWorker([target] {
        const auto from = here();
        if (!from) { // the map unknown: maybe another one, whose coordinates mean nothing here
            g_host->notify(xm::tr("The position could not be read"));
            return;
        }
        if (from->map != target.map) {
            g_host->notify(xm::trf("{} is on another map ({})", target.name, target.map).c_str());
            return;
        }
        std::string out;
        const std::string line = xm::cry::fill(g_manifest->teleport, {{"x", std::format("{:.3f}", target.x)},
                                                                       {"y", std::format("{:.3f}", target.y)},
                                                                       {"z", std::format("{:.3f}", target.z)}});
        if (!lua(line, out)) {
            say("teleport to " + target.name + ": " + out);
            g_host->notify(xm::trf("Could not go to {}", target.name).c_str());
            return;
        }
        const std::lock_guard lock(g_positionsLock);
        g_lastPoint = Position{from->map, "Last point", from->x, from->y, from->z};
        g_host->notify(xm::trf("Teleported: {}", xm::tr(target.name.c_str())).c_str());
    });
}

void backToLastPoint(void*)
{
    std::optional<Position> last;
    {
        const std::lock_guard lock(g_positionsLock);
        last = g_lastPoint;
    }
    if (last)
        teleport(*last);
    else
        g_host->notify(xm::tr("No last point yet: it is kept at each teleport"));
}

Position* positionOf(const PositionRow& row) // under g_positionsLock
{
    const auto found = std::ranges::find(g_positions, row.id, &Position::id);
    return found == g_positions.end() ? nullptr : &*found;
}

void goToPosition(void* user)
{
    std::optional<Position> found;
    {
        const std::lock_guard lock(g_positionsLock);
        if (const Position* position = positionOf(*static_cast<PositionRow*>(user)))
            found = *position;
    }
    if (found)
        teleport(*found);
}

// The name typed on the position's page: kept, or the old one back if it was emptied.
void renamePosition(void* user)
{
    auto& row = *static_cast<PositionRow*>(user);
    const std::lock_guard lock(g_positionsLock);
    Position* position = positionOf(row);
    if (!position)
        return;
    std::string name = row.name;
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    if (name.empty() || name.find('\t') != std::string::npos) {
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        return;
    }
    position->name = name;
    savePositions();
}

void forgetPosition(void* user)
{
    const std::lock_guard lock(g_positionsLock);
    const auto& row = *static_cast<PositionRow*>(user);
    std::erase_if(g_positions, [&](const Position& position) { return position.id == row.id; });
    savePositions();
    g_host->notify(xm::trf("Forgotten: {}", row.name).c_str());
}

void forgetPositions(void*)
{
    const std::lock_guard lock(g_positionsLock);
    g_positions.clear();
    savePositions();
    g_host->notify(xm::tr("Saved positions forgotten"));
}

// One position's page: go there, its name, forget it.
void fillPosition(PwPage* page, void* user)
{
    auto& row = *static_cast<PositionRow*>(user);
    const std::lock_guard lock(g_positionsLock);
    const Position* position = positionOf(row);
    if (!position) {
        g_host->decorate(page, "world", "This position was forgotten.");
        return;
    }
    g_host->decorate(page, "world", position->map.c_str());
    g_host->action(page, "Go there", goToPosition, &row);
    g_host->text(page, "Name", row.name, sizeof(row.name), renamePosition, &row);
    g_host->action(page, "Forget this position", forgetPosition, &row);
}

void fillPositions(PwPage* page, void*)
{
    const std::lock_guard lock(g_positionsLock);
    g_positionRows.clear();
    g_host->decorate(page, "world", xm::later("Saved positions: {}", g_positions.size()).c_str());
    for (auto position = g_positions.rbegin(); position != g_positions.rend(); ++position) {
        PositionRow& row = g_positionRows.emplace_back(PositionRow{position->id, {}});
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        g_host->dynamic(page, position->name.c_str(), fillPosition, &row);
        g_host->describe(page, position->map.c_str());
    }
    if (!g_positions.empty()) {
        g_host->action(page, "Forget every saved position", forgetPositions, nullptr);
        g_host->describe(page, "Of every map, in this game.");
    }
}

// A command line's Lua: the console command, as the game's own console runs it.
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

// A command line's button: its console command run with the engine's dev mode on.
void addCommands(const PwHost* host, PwPage* page, const std::vector<xm::cry::Line>& commands)
{
    for (const xm::cry::Line& command : commands) {
        host->action(page, command.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::cry::Line*>(user);
            runAction(consoleChunk(line->lua), line->label, xm::tr(line->label.c_str()), true);
        }, const_cast<xm::cry::Line*>(&command));
        host->describe(page, describedOr(command.label, "Through the game's own console command."));
    }
}

void addWorldPage(const PwHost* host)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    if (manifest.speed.empty() && manifest.position.empty() && manifest.worldCalls.empty() && manifest.commands.empty() &&
        std::ranges::all_of(manifest.switches, &xm::cry::Line::onPlayerPage))
        return;
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    if (!manifest.speed.empty()) {
        host->choice(world, "Game speed", &g_speed, kSpeedNames, static_cast<int>(std::size(kSpeedNames)));
        host->describe(world, "Slows the whole game down or speeds it up. Set again after each load.");
    }
    if (!manifest.position.empty()) {
        g_positionsFile = "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt";
        loadPositions();
        host->action(world, "Save this position", savePosition, nullptr);
        host->describe(world, "Where the character stands, kept for this game and its map.");
        host->action(world, "Back to the last point", backToLastPoint, nullptr);
        host->describe(world, "Where the character was before the last teleport.");
        host->dynamic(world, "Saved positions", fillPositions, nullptr);
    }
    // What is done once, then the switches.
    addCalls(host, world, manifest.worldCalls);
    addCommands(host, world, manifest.commands);
    for (std::size_t i = 0; i < manifest.switches.size(); ++i)
        if (!manifest.switches[i].onPlayerPage)
            addSwitch(host, world, i);
}

// ---- The Pausewand page's Field of view (the manifest's fov and setfov lines): degrees added to the game's own view.
// A view the game changes itself (a zoom, its own setting) becomes the one the degrees are added to.

constexpr const char* kFovNames[] = {"-10°", "-5°", "+0°", "+5°", "+10°", "+15°", "+20°", "+25°", "+30°"};
constexpr double kFovDegrees[] = {-10, -5, 0, 5, 10, 15, 20, 25, 30};
constexpr int kFovNone = 2;       // +0°
int g_fovChoice = kFovNone;       // the menu keeps the player's choice
constexpr double kFovSame = 0.01; // degrees: a view read back as written
constexpr double kFovLeast = 0, kFovMost = 180; // degrees: a view outside (both excluded) is not one the game has made

// The fov line's answer, a view in degrees; nullopt for anything else (nil while the camera is not made yet).
std::optional<double> viewDegrees(const std::string& text)
{
    double degrees = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), degrees);
    if (error != std::errc() || end != text.data() + text.size() || !std::isfinite(degrees) || degrees <= kFovLeast || degrees >= kFovMost)
        return std::nullopt;
    return degrees;
}

void addFieldOfView(const PwHost* host)
{
    if (g_manifest->fov.empty())
        return;
    PwPage* own = host->page(host->root, "Pausewand"); // the menu's own, as in an Unreal game
    host->choice(own, "Field of view", &g_fovChoice, kFovNames, static_cast<int>(std::size(kFovNames)));
    host->describe(own, describedOr("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
}

// On the worker, at each pass. Nothing is written while the choice is +0° and nothing was added before.
void holdFieldOfView(const xm::cry::Manifest& manifest)
{
    static std::optional<double> written; // what was last given to the game
    static double base = 0;               // the game's own view
    static std::string lastError;
    const int choice = std::atomic_ref(g_fovChoice).load();
    const double degrees = choice >= 0 && choice < static_cast<int>(std::size(kFovDegrees)) ? kFovDegrees[choice] : 0;
    if (manifest.fov.empty() || (degrees == 0 && !written))
        return;
    std::string out;
    if (!lua(manifest.fov, out)) {
        sayChanged(lastError, "fov line: " + out);
        return;
    }
    const auto now = viewDegrees(out);
    if (!now) {
        sayChanged(lastError, "fov line: not a view in degrees: " + out); // nothing added to a camera not made yet
        return;
    }
    if (!written || std::abs(*now - *written) > kFovSame)
        base = *now; // the game's own, changed since
    const double wanted = base + degrees;
    const auto kept = degrees == 0 ? std::nullopt : std::optional(wanted); // back at the game's own: let go
    if (std::abs(*now - wanted) <= kFovSame) {
        written = kept;
        return;
    }
    if (lua(xm::cry::fill(manifest.setFov, {{"degrees", std::format("{:.4f}", wanted)}}), out)) {
        written = kept;
        sayChanged(lastError, "");
    } else {
        sayChanged(lastError, "setfov line: " + out);
    }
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

long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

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

// The items' pictures, from the game's pak (the manifest's icons line), decoded on the worker. Each is handed to the
// menu once, which keeps it by its icon name; the module's copy is then freed.
struct Pictures {
    std::mutex lock;
    struct Decoded {
        std::vector<std::uint8_t> rgba;
        int width = 0, height = 0;
    };
    // Decoded, not handed yet, RGBA at the file's size. shortcut: kept whole (a first game's are 64 x 64, 57 MB for all); scale
    // them down to the tile's size if a game ships larger ones.
    std::unordered_map<std::string, Decoded> waiting;
    std::unordered_set<std::string> handed;
    std::size_t wanted = 0, done = 0;
} g_pictures;

constexpr int kLargestPicture = 1024; // each way: what the SDK's pixels takes

// The last tile's picture, by its key (an item's icon, a summon's picture path): handed to the menu the first time.
void picture(PwPage* page, const std::string& key)
{
    if (key.empty() || !PW_HAS(g_host, pixels))
        return;
    std::lock_guard lock(g_pictures.lock);
    if (g_pictures.handed.contains(key)) {
        g_host->pixels(page, key.c_str(), nullptr, 0, 0);
    } else if (const auto found = g_pictures.waiting.find(key); found != g_pictures.waiting.end()) {
        g_host->pixels(page, key.c_str(), found->second.rgba.data(), found->second.width, found->second.height);
        g_pictures.handed.insert(key);
        g_pictures.waiting.erase(found);
    }
}

void picture(PwPage* page, const Item& item)
{
    picture(page, item.icon);
}

void picturesLoading(PwPage* page)
{
    std::lock_guard lock(g_pictures.lock);
    if (g_pictures.done < g_pictures.wanted)
        g_host->loading(page, xm::later("Loading pictures {}/{}", g_pictures.done, g_pictures.wanted).c_str());
}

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

// The icons line's pak, opened: false (and said) when it cannot be.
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

// The picture at `path` in the pak, decoded; empty with `error` when not (missing, too large).
std::vector<std::uint8_t> readPicture(xm::cry::Pak& pak, const std::string& path, int& width, int& height, std::string& error)
{
    std::vector<std::uint8_t> rgba;
    if (const auto file = pak.read(path))
        rgba = xm::cry::decodeDds(*file, width, height, error);
    else
        error = "not in the pak";
    if (!rgba.empty() && (width > kLargestPicture || height > kLargestPicture)) {
        error = std::format("{}x{} pixels, {} at most", width, height, kLargestPicture);
        rgba.clear();
    }
    return rgba;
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
    {
        std::lock_guard lock(g_pictures.lock);
        g_pictures.wanted = names.size();
    }
    std::size_t refused = 0;
    std::string firstRefusal;
    for (const std::string& name : names) {
        int width = 0, height = 0;
        error.clear();
        std::vector<std::uint8_t> rgba = readPicture(pak, icons.prefix + name + icons.suffix, width, height, error);
        std::lock_guard lock(g_pictures.lock);
        ++g_pictures.done;
        if (rgba.empty()) {
            if (refused++ == 0)
                firstRefusal = name + ": " + error;
            continue;
        }
        g_pictures.waiting[name] = {std::move(rgba), width, height};
    }
    say(std::format("pictures: {} of {} read{}", names.size() - refused, names.size(), refused ? " (first missing: " + firstRefusal + ")" : ""));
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
    std::string details;
    if (!item.weight.empty())
        details += std::format("{}: {}", xm::tr("Weight"), item.weight);
    if (!item.price.empty())
        details += std::format("{}{}: {}", details.empty() ? "" : "\n", xm::tr("Value"), item.price);
    return details.empty() || item.description.empty() ? details + item.description : details + "\n\n" + item.description;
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
        picture(page, item);
        g_host->describe(page, described(item).c_str());
    }
    picturesLoading(page);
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
        picture(page, item);
        g_host->describe(page, described(item).c_str());
    }
    picturesLoading(page);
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

// ---- Summon page (the manifest's summon lines): creatures made where the player looks, as the engine's own spawners
// make theirs, so that their AI runs; the same grid as an Unreal game's.

std::mutex g_summonLock;
std::vector<std::vector<std::string>> g_summoned; // per summon line: the names of the creatures made (under g_summonLock)
std::unordered_map<std::string, std::uintptr_t> g_classes; // entity class name -> its class (worker only)
constexpr float kSummonAhead = 8;   // metres ahead of the player
constexpr float kSummonSpacing = 1.5; // metres between creatures made together
constexpr int kMostSummonedAtOnce = 10; // per tile and press, as on an Unreal game's page: each waits for a game frame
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

// `count` creatures of a summon line, side by side where the player looks, on the ground.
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
        ++made;
    }
    if (made == 0) {
        sayCannotSummon(what);
        return;
    }
    const std::string title = xm::tr(what.title.c_str());
    g_host->notify(xm::trf("Summoned: {}", counted(title, made)).c_str());
}

// The last `count` creatures of a summon line made, removed, newest first (those the game removed already, skipped).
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
        picture(page, what.picture);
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
            if (rgba.empty()) {
                say(std::format("summon {}: picture {}: {}", what.title, what.picture, error));
                continue;
            }
            std::lock_guard lock(g_pictures.lock);
            g_pictures.waiting[what.picture] = {std::move(rgba), width, height};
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
        if (checkReady(manifest) != true)
            continue;
        checkPlaying(manifest);
        hold(manifest);
        applySpeed(manifest);
        applySwitches(manifest);
        applyParamSwitches(manifest);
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
    g_host = host;
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto manifest = findManifest(sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no CryEngine manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::cry::Manifest(std::move(*manifest));
    if (!sealedTheme.empty() || !g_manifest->theme.empty()) {
        const std::string text = packFile(sealedTheme, g_manifest->theme).value_or("");
        if (text.empty())
            say("theme " + g_manifest->theme + " not found in modules/");
        else if (!host->theme(text.c_str(), "modules"))
            say("theme " + g_manifest->theme + " refused (see the line above)");
    }
    if (!sealedTranslations.empty() || !g_manifest->translations.empty()) {
        if (const auto file = packFile(sealedTranslations, g_manifest->translations); file && !file->empty()) {
            xm::addTranslations(*file);
            if (PW_HAS(host, addTranslations))
                host->addTranslations(file->c_str());
        } else {
            say("translations " + g_manifest->translations + " not found in modules/");
        }
    }
    // The game's code is in the script DLL: its build tells an update, not the small launcher executable.
    if (!g_manifest->build.empty()) {
        wchar_t path[MAX_PATH] = {};
        const HMODULE script = g_manifest->script.empty() ? nullptr : GetModuleHandleA(g_manifest->script.c_str());
        GetModuleFileNameW(script, path, MAX_PATH);
        if (!g_manifest->script.empty() && !script) {
            say(g_manifest->script + " not loaded yet: the game's build not checked");
        } else if (const std::string build = xm::exeBuild(path); build != g_manifest->build) {
            say(std::format("game updated since its manifest: made on build {}, running {}", g_manifest->build, build));
            host->notify(xm::tr("This game was updated since its menu was made: some of it may no longer work"));
        }
    }
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    g_paramSwitches = std::make_unique<bool[]>(g_manifest->paramSwitches.size());
    g_paramSet.assign(g_manifest->paramSwitches.size(), -1);
    g_paramOwn.assign(g_manifest->paramSwitches.size(), {});
    g_switches = std::make_unique<bool[]>(g_manifest->switches.size()); // shown on the Player and World pages
    g_switchesSet.assign(g_manifest->switches.size(), -1);
    g_switchesAgain.assign(g_manifest->switches.size(), false);
    addPlayerPage(host);
    addWorldPage(host);
    addFieldOfView(host);
    // The overlay waits for the loading's end: a first drawing before it leaves the menu invisible in one game.
    cryoverlay::start(host, *g_manifest, {lua, [] { return g_playing.load() && g_defined.load(); }, say});
    if (g_manifest->inventory())
        addInventory(host);
    if (!g_manifest->summons.empty())
        addSummons(host);
    std::thread(work).detach();
    return true;
}
