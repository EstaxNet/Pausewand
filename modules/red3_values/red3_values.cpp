// "Game values" module for REDengine 3 games: the Player and World pages from a manifest whose lines are the game's own
// console commands (red3/console, red3/manifest). The counterpart of unreal_values and cry_values.

#include "core/build.hpp"
#include "core/i18n.hpp"
#include "pack/pack.hpp"
#include "red3/console.hpp"
#include "red3/files.hpp"
#include "red3/manifest.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/manifest_search.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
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
#include <tuple>
#include <unordered_map>
#include <unordered_set>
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
        if (!xm::red3::run(command, out, kCommandWaitMs)) {
            say(std::format("{}: {} refused{}", what, command, out.empty() ? "" : ": " + out));
            g_host->notify(xm::trf("{}: the game refused it", xm::tr(what.c_str())).c_str());
            return;
        }
        g_host->notify(done.c_str());
    });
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
    }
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
};
std::mutex g_itemsLock;
using Catalog = std::shared_ptr<const std::vector<Item>>; // shared, never changed once made: a page takes it whole
Catalog g_catalog;                // sorted by group then title (under g_itemsLock)
std::string g_catalogLanguage;    // the language its texts were read in, "" before (under g_itemsLock)
bool g_catalogQueued = false;     // a reading waits on the worker (under g_itemsLock)
Catalog g_catalogShown;           // what the page shows, in tile order (the render thread, as the grid's fill and run)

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

std::vector<Item> catalogIn(const std::string& language)
{
    const xm::red3::Manifest& manifest = *g_manifest;
    auto texts = textsIn(language);
    if (texts.empty() && language != "en") {
        say(std::format("catalog: no texts in {}, the English ones instead", language));
        texts = textsIn("en");
    }
    const auto text = [&](const std::string& key) {
        const auto found = key.empty() ? texts.end() : texts.find(xm::red3::keyHash(key));
        return found == texts.end() ? std::string() : found->second;
    };
    std::vector<Item> items;
    std::unordered_set<std::string> seen; // an item defined again: the definition of the first itemfiles line kept
    for (const std::string& files : manifest.itemFiles)
        for (const std::string& bundle : manifest.itemBundles)
            for (const auto& [name, xml] : xm::red3::bundleFiles(besideGame(bundle), files, ".xml"))
                for (const xm::red3::ItemDefinition& item : xm::red3::itemDefinitions(xml)) {
                    std::string title = text(item.titleKey);
                    if (title.empty() || !offered(manifest, item) || !seen.insert(item.name).second)
                        continue;
                    const auto group = manifest.groups.find(item.category);
                    items.push_back({item.name, std::move(title), group != manifest.groups.end() ? group->second : "Miscellaneous",
                                     text(item.descriptionKey)});
                }
    std::ranges::sort(items, [](const Item& a, const Item& b) { return std::tie(a.group, a.title) < std::tie(b.group, b.title); });
    return items;
}

// On the worker. Whatever the game's files hold, it ends: a damaged file (an allocation it asks for, a read that fails)
// leaves the page empty rather than ending the game, and the page asks again only when the language changes.
void readCatalog(const std::string& language)
{
    std::vector<Item> items;
    try {
        items = catalogIn(language);
        say(std::format("catalog: {} items, in {}", items.size(), language));
    } catch (const std::exception& error) {
        say(std::format("catalog: not read ({})", error.what()));
    }
    std::lock_guard lock(g_itemsLock);
    g_catalog = std::make_shared<const std::vector<Item>>(std::move(items));
    g_catalogLanguage = language;
    g_catalogQueued = false;
}

void fillCatalog(PwPage* page, void*)
{
    const std::string language = g_host->language();
    {
        std::lock_guard lock(g_itemsLock);
        if (g_catalogLanguage != language && !g_catalogQueued) { // read again in a language changed meanwhile
            g_catalogQueued = true;
            later([language] { readCatalog(language); });
        }
        if (g_catalogLanguage.empty()) {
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
    }
}

void giveItems(const size_t* tiles, size_t count, int quantity)
{
    const int n = std::max(quantity, 1);
    for (size_t i = 0; i < count; ++i)
        if (g_catalogShown && tiles[i] < g_catalogShown->size()) {
            const Item& item = (*g_catalogShown)[tiles[i]];
            runCommand(xm::red3::fill(g_manifest->give, {{"key", item.key}, {"count", std::to_string(n)}}), "Add",
                       xm::trf("Added {}", n > 1 ? std::format("{} x{}", item.title, n) : item.title));
        }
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
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty())
        return;
    PwPage* world = host->page(host->root, "World");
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
    if (g_manifest->catalog())
        addCatalog(host);
    std::thread(work).detach();
    return true;
}
