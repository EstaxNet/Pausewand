// "Game values" module for REDengine 4 games: the Player and World pages from a manifest whose lines are calls of the
// game's own functions (red4/engine, red4/manifest). The counterpart of red3_values.

#include "core/build.hpp"
#include "core/i18n.hpp"
#include "red4/engine.hpp"
#include "red4/manifest.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/fov.hpp"
#include "../common/manifest_search.hpp"
#include "../common/positions.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

const PwHost* g_host = nullptr;
const xm::red4::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

constexpr const char* kThroughGame = "Done through the game's own functions.";
constexpr const char* kAddsAmount = "Enter, then Enter again, adds this amount; another one typed is kept.";   // Gold to add
constexpr const char* kGivesAmount = "Enter, then Enter again, gives this amount; another one typed is kept."; // amount rows

const char* describedOr(const std::string& row, const char* fallback)
{
    const auto it = g_manifest->descriptions.find(row);
    return it == g_manifest->descriptions.end() ? fallback : it->second.c_str();
}

// ---- Calls: run by the worker (red4::run waits for the game's next tick), never from the menu's thread.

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

// A row the game refused, said on screen (the log has why).
void sayRefused(const std::string& label)
{
    g_host->notify(xm::trf("{}: the game refused it", xm::tr(label.c_str())).c_str());
}

constexpr int kCallWaitMs = 3000; // the game ticks many times a second; paused for longer, the call is dropped

// The calls of a row, one after the other at one tick (with what the row keeps between its runs, if any); false at the
// first refused, said in the log.
bool callsRun(const std::string& text, const std::string& what, xm::red4::Kept* kept = nullptr)
{
    std::string out;
    if (xm::red4::run(xm::red4::calls(text), out, kCallWaitMs, kept))
        return true;
    if (!what.empty()) // "": refused already said
        say(std::format("{}: refused{}", what, out.empty() ? "" : ": " + out));
    return false;
}

// ---- Switches: the host flips each bool; the worker runs the row's on or off calls when it differs from what it last
// gave, and the on calls again after a stall (a load remakes what they changed).

constexpr auto kTogglesEvery = std::chrono::milliseconds(500); // the switches looked at, the holds run (unless every=)

// ---- Shown values (show lines): each row's last result, read once a second while the game has its character.

constexpr auto kShownEvery = std::chrono::seconds(1);
std::mutex g_shownLock;
std::vector<std::string> g_shown; // one per show line, as the Player page shows it: "" while unread

// A shown value: whole when it is, else one decimal ("296.8").
std::string numberText(double value)
{
    constexpr double kWholeAtMost = 1e15; // within long long's range: an infinite or huge float would not convert
    return std::abs(value) < kWholeAtMost && value == std::floor(value) ? std::format("{}", static_cast<long long>(value)) : std::format("{:.1f}", value);
}

void readShown()
{
    static std::chrono::steady_clock::time_point next;
    const auto now = std::chrono::steady_clock::now();
    if (g_manifest->shows.empty() || now < next)
        return;
    next = now + kShownEvery;
    std::vector<std::string> values;
    for (const xm::red4::Line& show : g_manifest->shows) {
        std::string out;
        std::optional<double> last;
        const bool read = xm::red4::run(xm::red4::calls(show.call), out, kCallWaitMs, nullptr, &last);
        values.push_back(read && last ? numberText(*last) : "");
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

// ---- The game's speed (the speed line): the same choice, texts and values as the other engines' World page.

constexpr const char* kSpeedNames[] = {"x0.25", "x0.5", "x1", "x2", "x4"};
constexpr const char* kSpeedValues[] = {"0.25", "0.5", "1", "2", "4"};
constexpr int kSpeedNormal = 2; // x1
int g_speed = kSpeedNormal;     // the menu's (read through atomic_ref), kept between sessions
int g_speedSet = kSpeedNormal;  // the choice last given to the game (worker only); x1 never given before another
unsigned g_speedStalls = 0;     // the stalls seen when it was given: a load undoes it (worker only)

void applySpeed()
{
    const int speed = std::atomic_ref(g_speed).load();
    const unsigned stalls = xm::red4::stalls();
    if (g_manifest->speed.empty() || speed < 0 || speed >= static_cast<int>(std::size(kSpeedValues)) ||
        (speed == g_speedSet && (speed == kSpeedNormal || stalls == g_speedStalls)))
        return;
    if (callsRun(xm::red4::fill(g_manifest->speed, {{"speed", kSpeedValues[speed]}}), g_speedSet == -1 ? "" : "Game speed")) {
        g_speedSet = speed;
        g_speedStalls = stalls;
    } else {
        if (g_speedSet != -1)
            sayRefused("Game speed");
        g_speedSet = -1; // refused: said once, tried again at the next passes
    }
}

struct Toggle {
    const xm::red4::Line* line;
    bool held = false;    // a hold row: its calls run at every pass while on (or every line->every ms), none when off
    std::chrono::steady_clock::time_point due; // a hold's next run (worker only)
    xm::red4::Kept kept;  // what its calls keep between runs, released when it is turned off (worker only)
    unsigned world = 0;   // the world its kept results belong to (xm::red4::worlds) (worker only)
    bool shown = false;   // the menu's (read through atomic_ref)
    bool given = false;   // the state last given to the game (worker only)
    unsigned stalls = 0;  // the stalls seen when it was given (worker only)
    bool ran = false;     // a hold: it ran since it was turned on, its off calls due (worker only)
};
std::vector<std::unique_ptr<Toggle>> g_toggles;
std::chrono::milliseconds g_pass = kTogglesEvery; // the worker's pass: the shortest hold's every, if shorter

// Another save loaded: what the rows kept belongs to the old world ("Freeze time of day"'s time): given back. A load is
// seen as a stall of the game's ticks (it ticks on while paused), or as another character's object (the same address
// may come back, hence both).
void releaseOldWorld()
{
    const unsigned world = xm::red4::worlds() + xm::red4::stalls();
    for (const auto& toggle : g_toggles)
        if (toggle->world != world) {
            xm::red4::release(toggle->kept, kCallWaitMs);
            toggle->world = world;
        }
}

// Whether a switch or a hold has something to do: on, or given, or its off calls due.
bool anyToggleActive()
{
    return std::ranges::any_of(g_toggles, [](const auto& toggle) {
        return std::atomic_ref(toggle->shown).load() || toggle->given || toggle->ran;
    });
}

// A hold at a pass: its calls run when due (not while the game is paused), its off calls once when turned off.
void applyHold(Toggle& toggle, bool wanted, bool paused)
{
    if (!wanted) {
        if (toggle.ran) { // its off calls, once
            toggle.ran = false;
            if (!toggle.line->off.empty())
                callsRun(toggle.line->off, toggle.line->label, &toggle.kept);
            xm::red4::release(toggle.kept, kCallWaitMs);
        }
        toggle.given = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (paused || now < toggle.due)
        return;
    toggle.ran = true;
    toggle.due = now + (toggle.line->every ? std::chrono::milliseconds(toggle.line->every) : kTogglesEvery);
    // Said once when its calls start being refused, not at every pass.
    const bool ran = callsRun(toggle.line->call, toggle.given ? "" : toggle.line->label, &toggle.kept);
    if (!ran && !toggle.given)
        sayRefused(toggle.line->label);
    toggle.given = !ran; // here: refused already said
}

// A switch at a pass: its on or off calls when the menu's state differs from what it gave, its on calls again after a
// stall; refused, the switch shows the game's state again.
void applySwitch(Toggle& toggle, bool wanted, unsigned stalls)
{
    if (wanted == toggle.given && (!wanted || stalls == toggle.stalls))
        return;
    if (callsRun(wanted ? toggle.line->call : toggle.line->off, toggle.line->label, &toggle.kept)) {
        toggle.given = wanted;
        toggle.stalls = stalls;
        if (!wanted)
            xm::red4::release(toggle.kept, kCallWaitMs);
    } else if (wanted != toggle.given) {
        std::atomic_ref(toggle.shown).store(toggle.given); // refused: the switch shows what the game has
        sayRefused(toggle.line->label);
    } else {
        toggle.stalls = stalls; // given again after a load and refused: not tried at every pass
    }
}

void applyToggles(bool ready)
{
    // Nothing given before the game has its character (its menus, a load): the switches wait, as they show.
    if (!ready)
        return;
    const unsigned stalls = xm::red4::stalls();
    releaseOldWorld();
    // Holds wait while the game is paused (the menu open over it): what they check is only updated as it runs, and they
    // would give it again and again meanwhile (a status effect stacked a hundred times, 2026-12-07).
    const bool anyHeld = std::ranges::any_of(g_toggles, [](const auto& toggle) { return toggle->held && std::atomic_ref(toggle->shown).load(); });
    const bool paused = anyHeld && xm::red4::gamePaused(kCallWaitMs);
    for (const auto& toggle : g_toggles) {
        const bool wanted = std::atomic_ref(toggle->shown).load();
        if (toggle->held) {
            applyHold(*toggle, wanted, paused);
            continue;
        }
        applySwitch(*toggle, wanted, stalls);
    }
}

// The last call's result read as `count` floats from its start (a Float, a Vector4's x, y, z); false and `why` when a
// call failed.
bool resultFloats(const std::string& text, float* out, std::size_t count, std::string& why)
{
    xm::red4::Bytes bytes{};
    if (!xm::red4::run(xm::red4::calls(text), why, kCallWaitMs, nullptr, nullptr, &bytes))
        return false;
    std::memcpy(out, bytes.data(), count * sizeof(float));
    return true;
}

// ---- The Pausewand page's Field of view (the manifest's fov and setfov lines, common/fov): degrees added to the game's
// own view.

int g_fovChoice = xm::modules::fov::kNone; // the menu's (read through atomic_ref)
int g_fovHeld = xm::modules::fov::kNone;   // the choice last held (worker only): back at +0°, one more pass gives the view back

// On the worker, at each pass where the character is there.
void holdFieldOfView()
{
    static xm::modules::fov::Holder holder;
    static std::string lastError;
    const int choice = std::atomic_ref(g_fovChoice).load();
    const std::string error = holder.hold(
        choice,
        [](std::string& why) -> std::optional<double> {
            float degrees = 0;
            return resultFloats(g_manifest->fov, &degrees, 1, why) ? std::optional<double>(degrees) : std::nullopt;
        },
        [](double degrees, std::string& why) {
            return xm::red4::run(xm::red4::calls(xm::red4::fill(g_manifest->setFov, {{"degrees", std::format("{:.4f}", degrees)}})), why,
                                 kCallWaitMs);
        });
    if (error.empty())
        g_fovHeld = choice;
    if (error != lastError && !error.empty())
        say("Field of view: " + error);
    lastError = error;
}

// Held while a choice is made, and once more back at +0°: the game's own view given back.
bool fieldOfViewWanted()
{
    namespace fov = xm::modules::fov;
    return !g_manifest->fov.empty() && (std::atomic_ref(g_fovChoice).load() != fov::kNone || g_fovHeld != fov::kNone);
}

void addFieldOfView(const PwHost* host)
{
    if (g_manifest->fov.empty())
        return;
    PwPage* own = host->page(host->root, "Pausewand"); // the menu's own, as in the other kits
    namespace fov = xm::modules::fov;
    host->choice(own, "Field of view", &g_fovChoice, fov::kNames, static_cast<int>(std::size(fov::kNames)));
    host->describe(own, describedOr("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
}

// What the worker does at each pass, after a queued job: the speed and the shown values (once the game has its
// character), the switches and holds.
void pass()
{
    // The game asked once, and only while it ticks: at its start or in a load, each question would wait kCallWaitMs.
    const bool wanted = !g_manifest->shows.empty() || !g_manifest->speed.empty() || anyToggleActive() || fieldOfViewWanted();
    const bool ready = wanted && xm::red4::ticking() && xm::red4::characterReady(kCallWaitMs);
    if (ready) {
        applySpeed();
        readShown();
        if (fieldOfViewWanted())
            holdFieldOfView();
    }
    applyToggles(ready);
}

void work()
{
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(g_workLock);
            if (g_workSignal.wait_for(lock, g_pass, [] { return !g_work.empty(); })) {
                job = std::move(g_work.front());
                g_work.pop_front();
            }
        }
        if (job)
            job();
        pass();
    }
}

// A row's calls run one after the other; `done` (in the player's language) said once they worked, else the refusal.
void runCalls(const std::string& text, const std::string& what, const std::string& done)
{
    later([text, what, done] {
        if (callsRun(text, what))
            g_host->notify(done.c_str());
        else
            sayRefused(what);
    });
}

// ---- Saved positions (common/positions): the character's place from the position line, set by its teleport line.

std::optional<xm::modules::positions::Place> characterPlace()
{
    std::string out;
    float xyz[3] = {};
    if (!resultFloats(g_manifest->position, xyz, std::size(xyz), out))
        return std::nullopt;
    return xm::modules::positions::Place{g_manifest->game, xyz[0], xyz[1], xyz[2]}; // one world: the game's name
}

bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    return xm::red4::run(xm::red4::calls(xm::red4::fill(g_manifest->teleport, xm::modules::positions::coordinates(place))), why,
                         kCallWaitMs);
}

// ---- Pages

void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::red4::Line>& calls)
{
    for (const xm::red4::Line& call : calls) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::red4::Line*>(user);
            runCalls(line->call, line->label, xm::tr(line->label.c_str()));
        }, const_cast<xm::red4::Line*>(&call));
        host->describe(page, describedOr(call.label, kThroughGame));
    }
}

// A page's holds and switches, in the manifest's order: the creator groups them (survival, combat, moving), whatever kind
// each is.
void addSwitches(const PwHost* host, PwPage* page, const std::vector<xm::red4::Line>& holds, const std::vector<xm::red4::Line>& toggles)
{
    std::vector<std::pair<const xm::red4::Line*, bool>> rows; // a line, held
    for (const xm::red4::Line& line : holds)
        rows.emplace_back(&line, true);
    for (const xm::red4::Line& line : toggles)
        rows.emplace_back(&line, false);
    std::ranges::stable_sort(rows, {}, [](const auto& row) { return row.first->order; });
    for (const auto& [line, held] : rows) {
        g_toggles.push_back(std::make_unique<Toggle>(Toggle{line, held}));
        if (held && line->every)
            g_pass = std::min(g_pass, std::chrono::milliseconds(line->every));
        host->toggle(page, line->label.c_str(), &g_toggles.back()->shown);
        host->describe(page, describedOr(line->label, kThroughGame));
    }
}

// An amount typed on the Player page, run with {count} at each Enter, the one typed kept for the next times.
struct Amount {
    const xm::red4::Line* line;
    std::string file;
    char text[16] = {};
};
std::vector<std::unique_ptr<Amount>> g_amounts;

void addAmount(const PwHost* host, PwPage* page, const xm::red4::Line& line, const char* fallback)
{
    auto amount = std::make_unique<Amount>();
    amount->line = &line;
    std::string name = line.label; // the label as a file name: what a name cannot hold replaced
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
            runCalls(xm::red4::fill(amount->line->call, {{"count", std::to_string(count)}}), amount->line->label,
                     std::format("{} {}", xm::tr(amount->line->label.c_str()), count));
        g_host->fileWrite(amount->file.c_str(), amount->text, std::strlen(amount->text));
    }, amount.get());
    host->describe(page, describedOr(line.label, fallback));
    g_amounts.push_back(std::move(amount));
}

void addPages(const PwHost* host)
{
    const xm::red4::Manifest& manifest = *g_manifest;
    addFieldOfView(host);
    PwPage* player = host->page(host->root, "Player");
    host->decorate(player, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(player, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    addCalls(host, player, manifest.calls);
    static xm::red4::Line gold;
    if (!manifest.gold.empty()) {
        gold = {"Gold to add", manifest.gold, "1000"};
        addAmount(host, player, gold, kAddsAmount);
    }
    for (const xm::red4::Line& amount : manifest.amounts)
        addAmount(host, player, amount, kGivesAmount);
    addSwitches(host, player, manifest.holds, manifest.toggles);
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty() && manifest.worldHolds.empty() && manifest.speed.empty() &&
        manifest.worldAmounts.empty() && manifest.position.empty())
        return;
    PwPage* world = host->page(host->root, "World");
    // Game speed first, as in the other kits.
    if (!manifest.speed.empty()) {
        host->choice(world, "Game speed", &g_speed, kSpeedNames, static_cast<int>(std::size(kSpeedNames)));
        host->describe(world, describedOr("Game speed", "Slows the whole game down or speeds it up. Set again after each load."));
    }
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt",
                                    {characterPlace, moveCharacter, [](std::function<void()> job) { later(std::move(job)); }});
    }
    addCalls(host, world, manifest.worldCalls);
    for (const xm::red4::Line& amount : manifest.worldAmounts)
        addAmount(host, world, amount, kGivesAmount);
    addSwitches(host, world, manifest.worldHolds, manifest.worldToggles);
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
        host, xm::red4::parseManifest, [](std::string_view text) { return text.find("engine redengine4") != std::string_view::npos; },
        sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no REDengine 4 manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::red4::Manifest(std::move(*manifest));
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
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!g_manifest->build.empty()) {
        if (const std::string build = xm::exeBuild(exe); build != g_manifest->build) {
            say(std::format("game updated since its manifest: made on build {}, running {}", g_manifest->build, build));
            host->notify(xm::tr("This game was updated since its menu was made: some of it may no longer work"));
        }
    }
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    addPages(host);
    // The address file (150 MB) read on the worker: the game's start is not held up; calls wait for it there.
    std::thread([addresses = std::filesystem::path(exe).parent_path() / g_manifest->addresses] {
        if (const std::string error = xm::red4::install(addresses); !error.empty())
            say("engine: " + error);
        work();
    }).detach();
    return true;
}
