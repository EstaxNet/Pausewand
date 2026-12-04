// "Game values" module for CryEngine games: infinite health, stamina..., money and the inventory, from a manifest whose
// lines are Lua the game's own script system runs (cry/script, cry/manifest). The counterpart of unreal_values.

#include "core/build.hpp"
#include "core/i18n.hpp"
#include "cry/manifest.hpp"
#include "cry/pak.hpp"
#include "cry/script.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif

#include <pausewand.h>
#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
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

// ---- Lua, always from the worker thread: the render thread's callbacks only queue work for it.

bool lua(const std::string& chunk, std::string& out)
{
    return xm::cry::run(chunk, out);
}

// The manifest's define line, run when the game's Lua state lacks it (the first time, or a new state): on its own, so
// that the other lines keep their own line numbers and are not parsed with it each time.
void ensureDefined(const std::string& define)
{
    std::string out;
    // Only on an answer saying it is missing: a check that timed out (a loading screen) is no reason to define it all
    // again, which would throw away what its helpers keep (a catalog read once).
    if (define.empty() || !lua("return __pausewand_defined == true", out) || out == "true")
        return;
    static std::string lastError; // said when it changes only: tried again at each pass
    if (!lua(define + "\n__pausewand_defined = true", out) && out != lastError)
        say("define line: " + (lastError = out));
}

std::mutex g_workLock;
std::deque<std::function<void()>> g_work;

void later(std::function<void()> work)
{
    std::lock_guard lock(g_workLock);
    g_work.push_back(std::move(work));
}

std::atomic<bool> g_ready = false; // a save is loaded (the ready line said so)

// A line run for an action, on the worker: a Lua error is said on screen.
void runAction(const std::string& chunk, const std::string& what)
{
    // Without a save, nothing to act on: refused now rather than run on whatever save loads next.
    if (!g_ready) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    later([chunk, what] {
        std::string out;
        ensureDefined(g_manifest->define); // a save loaded since may have a Lua state of its own
        if (!lua(chunk, out)) {
            say(what + ": " + out);
            g_host->notify(xm::trf("{}: the game refused it", xm::tr(what.c_str())).c_str());
        }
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

void addPlayerPage(const PwHost* host)
{
    const xm::cry::Manifest& manifest = *g_manifest;
    PwPage* page = host->page(host->root, "Player");
    host->decorate(page, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    g_shown.resize(manifest.shows.size());
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(page, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    for (const xm::cry::Line& call : manifest.calls) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::cry::Line*>(user);
            runAction(line->lua, line->label);
        }, const_cast<xm::cry::Line*>(&call));
        host->describe(page, describedOr(call.label, "Through the game's own function: its interface and saves follow."));
    }
    // Money: an amount, 1,000 at first, added at each Enter; one typed instead is kept for the next times.
    if (!manifest.gold.empty()) {
        static char amount[16] = "1000";
        static const std::string file = "gold/" + std::filesystem::path(manifest.exe).stem().string() + ".txt";
        char kept[sizeof(amount)] = {};
        if (const std::size_t size = g_host->fileRead(file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
            std::memcpy(amount, kept, sizeof(kept));
        host->text(page, "Gold to add", amount, sizeof(amount), [](void*) {
            if (const int count = std::atoi(amount))
                runAction(xm::cry::fill(g_manifest->gold, {{"count", std::to_string(count)}}), "Gold to add");
            g_host->fileWrite(file.c_str(), amount, std::strlen(amount));
        }, nullptr);
        host->describe(page, "Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes gold away).");
    }
    g_holding = std::make_unique<bool[]>(manifest.holds.size());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i) {
        const xm::cry::Line& hold = manifest.holds[i];
        // In English: the menu translates the phrase when it knows it, and keeps the player's choice under this name.
        const std::string text = hold.whole ? hold.label : "Infinite " + hold.label;
        host->toggle(page, text.c_str(), &g_holding[i]);
        host->describe(page, describedOr(text, hold.whole ? "The game keeps this while it is on."
                                                          : xm::later("Keeps {} at its maximum.", hold.label).c_str()));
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

// The tile's picture, when the menu takes pixels (SDK 1.5): handed the first time, named by its icon after.
void picture(PwPage* page, const Item& item)
{
    if (item.icon.empty() || !PW_HAS(g_host, pixels))
        return;
    std::lock_guard lock(g_pictures.lock);
    if (g_pictures.handed.contains(item.icon)) {
        g_host->pixels(page, item.icon.c_str(), nullptr, 0, 0);
    } else if (const auto found = g_pictures.waiting.find(item.icon); found != g_pictures.waiting.end()) {
        g_host->pixels(page, item.icon.c_str(), found->second.rgba.data(), found->second.width, found->second.height);
        g_pictures.handed.insert(item.icon);
        g_pictures.waiting.erase(found);
    }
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

void loadPicturesFrom(const std::vector<Item>& items)
{
    const xm::cry::Icons& icons = *g_manifest->icons;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    xm::cry::Pak pak;
    std::string error;
    if (!pak.open(std::filesystem::path(exe).parent_path() / std::filesystem::path(std::u8string(icons.pak.begin(), icons.pak.end())), error)) {
        say("pictures: " + error);
        return;
    }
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
        std::vector<std::uint8_t> rgba;
        error.clear();
        if (const auto file = pak.read(icons.prefix + name + icons.suffix))
            rgba = xm::cry::decodeDds(*file, width, height, error);
        else
            error = "not in the pak";
        if (!rgba.empty() && (width > kLargestPicture || height > kLargestPicture)) {
            error = std::format("{}x{} pixels, {} at most", width, height, kLargestPicture);
            rgba.clear();
        }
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
        g_carriedShown = g_carried;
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
            g_catalogShown = g_catalog;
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

// The give or remove line, on the items picked; the carried list read again right after.
void act(const std::vector<Item>& shown, const std::string& line, const char* what, const size_t* tiles, size_t count, int quantity)
{
    if (!g_ready) { // said once, not once per tile
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    // One chunk per item: one the game refuses leaves the others done.
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < shown.size())
            runAction(xm::cry::fill(line, {{"key", shown[tiles[i]].key}, {"count", std::to_string(std::max(quantity, 1))}}), what);
    g_carriedWanted = nowMs();
}

void addInventory(const PwHost* host)
{
    PwPage* carried = host->grid(host->root, "Inventory", "Add", fillCarried, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->give, "Add", tiles, count, quantity);
    }, nullptr);
    host->alternate(carried, "Remove", [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_carriedShown, g_manifest->remove, "Remove", tiles, count, quantity);
    }, nullptr);
    host->decorate(carried, "inventory", "");
    PwPage* catalog = host->grid(host->root, "Add items", "Add", fillCatalog, [](void*, const size_t* tiles, size_t count, int quantity) {
        act(g_catalogShown, g_manifest->give, "Add", tiles, count, quantity);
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

// Whether a save is loaded, by the ready line; nullopt when the game gave no answer (a long frame, a loading screen):
// things stay as they were. A save leaving takes its items and the actions asked for it.
std::optional<bool> checkReady(const xm::cry::Manifest& manifest)
{
    std::string out;
    if (!manifest.ready.empty() && !lua(manifest.ready, out))
        return std::nullopt;
    const bool ready = manifest.ready.empty() || out == "true";
    if (ready != g_ready) {
        g_ready = ready;
        say(ready ? "a save is loaded" : "no save loaded");
        if (!ready) { // the next save's items, not this one's
            std::lock_guard lock(g_itemsLock);
            g_carriedRead = false;
            g_carried.clear();
        }
    }
    if (!ready) {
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
    {
        std::lock_guard lock(g_itemsLock);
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
    long long lastShown = 0, lastCarried = 0, catalogTried = -kCatalogRetryMs;
    for (;; std::this_thread::sleep_for(kPass)) {
        ensureDefined(manifest.define);
        if (checkReady(manifest) != true)
            continue;
        hold(manifest);
        if (runQueued())
            lastCarried = 0; // what an action changed, read at once
        const long long now = nowMs();
        if (now - lastShown >= kShownEveryMs) {
            lastShown = now;
            readShown(manifest);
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
    addPlayerPage(host);
    if (g_manifest->inventory())
        addInventory(host);
    std::thread(work).detach();
    return true;
}
