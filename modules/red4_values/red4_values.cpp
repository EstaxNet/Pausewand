// "Game values" module for REDengine 4 games: the Player and World pages from a manifest whose lines are calls of the
// game's own functions (red4/engine, red4/manifest). The counterpart of red3_values.

#include "core/build.hpp"
#include "core/i18n.hpp"
#include "red4/engine.hpp"
#include "red4/manifest.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/manifest_search.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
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

// The calls of a row, one after the other at one tick; false at the first refused, said in the log.
bool callsRun(const std::string& text, const std::string& what)
{
    std::string out;
    if (xm::red4::run(xm::red4::calls(text), out, kCallWaitMs))
        return true;
    if (!what.empty()) // "": refused already said
        say(std::format("{}: refused{}", what, out.empty() ? "" : ": " + out));
    return false;
}

// ---- Switches: the host flips each bool; the worker runs the row's on or off calls when it differs from what it last
// gave, and the on calls again after a stall (a load remakes what they changed).

constexpr auto kTogglesEvery = std::chrono::milliseconds(500); // the switches looked at, the holds run (unless every=)

struct Toggle {
    const xm::red4::Line* line;
    bool held = false;    // a hold row: its calls run at every pass while on (or every line->every ms), none when off
    std::chrono::steady_clock::time_point due; // a hold's next run (worker only)
    bool shown = false;   // the menu's (read through atomic_ref)
    bool given = false;   // the state last given to the game (worker only)
    unsigned stalls = 0;  // the stalls seen when it was given; a hold's: 1 while it runs (worker only)
};
std::vector<std::unique_ptr<Toggle>> g_toggles;
std::chrono::milliseconds g_pass = kTogglesEvery; // the worker's pass: the shortest hold's every, if shorter

void applyToggles()
{
    // Nothing given before the game has its character (its menus, a load): the switches wait, as they show.
    const bool anyOn = std::ranges::any_of(g_toggles, [](const auto& toggle) {
        return std::atomic_ref(toggle->shown).load() || toggle->given || (toggle->held && toggle->stalls);
    });
    if (!anyOn || !xm::red4::characterReady(kCallWaitMs))
        return;
    const unsigned stalls = xm::red4::stalls();
    // Holds wait while the game is paused (the menu open over it): what they check is only updated as it runs, and they
    // would give it again and again meanwhile (a status effect stacked a hundred times, 2026-12-07).
    const bool anyHeld = std::ranges::any_of(g_toggles, [](const auto& toggle) { return toggle->held && std::atomic_ref(toggle->shown).load(); });
    const bool paused = anyHeld && xm::red4::gamePaused(kCallWaitMs);
    for (const auto& toggle : g_toggles) {
        const bool wanted = std::atomic_ref(toggle->shown).load();
        if (toggle->held) {
            if (!wanted) {
                if (toggle->stalls) { // it ran: its off calls, once
                    toggle->stalls = 0;
                    if (!toggle->line->off.empty())
                        callsRun(toggle->line->off, toggle->line->label);
                }
                toggle->given = false;
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (paused || now < toggle->due)
                continue;
            toggle->stalls = 1; // here: it ran since it was turned on
            toggle->due = now + (toggle->line->every ? std::chrono::milliseconds(toggle->line->every) : kTogglesEvery);
            // Said once when its calls start being refused, not at every pass.
            const bool ran = wanted && callsRun(toggle->line->call, toggle->given ? "" : toggle->line->label);
            if (wanted && !ran && !toggle->given)
                sayRefused(toggle->line->label);
            toggle->given = wanted && !ran; // here: refused already said
            continue;
        }
        if (wanted == toggle->given && (!wanted || stalls == toggle->stalls))
            continue;
        if (callsRun(wanted ? toggle->line->call : toggle->line->off, toggle->line->label)) {
            toggle->given = wanted;
            toggle->stalls = stalls;
        } else if (wanted != toggle->given) {
            std::atomic_ref(toggle->shown).store(toggle->given); // refused: the switch shows what the game has
            sayRefused(toggle->line->label);
        } else {
            toggle->stalls = stalls; // given again after a load and refused: not tried at every pass
        }
    }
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
        applyToggles();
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

void addToggles(const PwHost* host, PwPage* page, const std::vector<xm::red4::Line>& lines, bool held = false)
{
    for (const xm::red4::Line& line : lines) {
        g_toggles.push_back(std::make_unique<Toggle>(Toggle{&line, held}));
        if (held && line.every)
            g_pass = std::min(g_pass, std::chrono::milliseconds(line.every));
        host->toggle(page, line.label.c_str(), &g_toggles.back()->shown);
        host->describe(page, describedOr(line.label, kThroughGame));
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
    PwPage* player = host->page(host->root, "Player");
    host->decorate(player, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    addCalls(host, player, manifest.calls);
    static xm::red4::Line gold;
    if (!manifest.gold.empty()) {
        gold = {"Gold to add", manifest.gold, "1000"};
        addAmount(host, player, gold, "Enter, then Enter again, adds this amount; another one typed is kept.");
    }
    for (const xm::red4::Line& amount : manifest.amounts)
        addAmount(host, player, amount, "Enter, then Enter again, gives this amount; another one typed is kept.");
    addToggles(host, player, manifest.holds, true);
    addToggles(host, player, manifest.toggles);
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty() && manifest.worldHolds.empty())
        return;
    PwPage* world = host->page(host->root, "World");
    addCalls(host, world, manifest.worldCalls);
    addToggles(host, world, manifest.worldHolds, true);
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
