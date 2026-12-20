// "Game values" module for REDengine 4 games: the Player and World pages from a manifest whose lines are calls of the
// game's own functions (red4/engine, red4/manifest). The counterpart of red3_values.

#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "world_map.hpp"
#include "red4/bindings.hpp"
#include "red4/engine.hpp"
#include "red4/manifest.hpp"
#include "red4/resources.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/clock.hpp"
#include "../common/sections.hpp"
#include "../common/title_state.hpp"
#include "../common/fov.hpp"
#include "../common/free_camera.hpp"
#include "../common/item_details.hpp"
#include "../common/map_page.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/overlay.hpp"
#include "../common/pictures.hpp"
#include "../common/positions.hpp"

#include <pausewand.h>
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib") // timeBeginPeriod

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
#include <fstream>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

const PwHost* g_host = nullptr;
const xm::red4::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

// A retried read's error said in the log once, not at each try: `last`, the caller's (one thread's), the last one said.
void sayChanged(std::string& last, const std::string& text)
{
    if (text != last)
        say(text);
    last = text;
}

constexpr const char* kThroughGame = "Done through the game's own functions.";
constexpr const char* kAddsAmount = "Enter, then Enter again, adds this amount; another one typed is kept.";   // Gold to add
constexpr const char* kGivesAmount = "Enter, then Enter again, gives this amount; another one typed is kept."; // amount rows

const char* describedOr(const std::string& row, const char* fallback)
{
    return xm::modules::describedOr(g_manifest->descriptions, row, fallback);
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
// gave, and the on calls again after a stall (a load remakes what they changed). A choice row is a switch whose on calls
// take the option chosen (its first, the game's own, is off).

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
    bool held = false;    // a hold row or a held choice: its calls run at every pass while on (or every line->every ms), none when off
    std::chrono::steady_clock::time_point due; // a hold's next run (worker only)
    xm::red4::Kept kept;  // what its calls keep between runs, released when it is turned off (worker only)
    unsigned world = 0;   // the world its kept results belong to (xm::red4::worlds) (worker only)
    bool shown = false;   // the menu's (read through atomic_ref)
    bool given = false;   // the state last given to the game (worker only)
    unsigned stalls = 0;  // the stalls seen when it was given (worker only)
    bool ran = false;     // a hold: it ran since it was turned on, its off calls due (worker only)
    // A choice row: the option the menu shows (its first the game's own: off), and its options' texts, kept for the host.
    bool choice = false;
    int chosen = 0;       // the menu's (read through atomic_ref)
    int givenOption = 0;  // the option last given to the game: a switch's 1 on, 0 off (worker only)
    std::vector<std::string> names;
    std::vector<const char*> options;
};
std::vector<std::unique_ptr<Toggle>> g_toggles;
std::chrono::milliseconds g_pass = kTogglesEvery; // the worker's pass: the shortest hold's every, if shorter

// Which world the game is in: it changes at a load, seen as a stall of the game's ticks (it ticks on while paused) or as
// another character's object (the same address may come back, hence both).
unsigned worldNow()
{
    return xm::red4::worlds() + xm::red4::stalls();
}

// Another save loaded: what the rows kept belongs to the old world ("Freeze time of day"'s time): given back.
void releaseOldWorld()
{
    const unsigned world = worldNow();
    for (const auto& toggle : g_toggles)
        if (toggle->world != world) {
            xm::red4::release(toggle->kept, kCallWaitMs);
            toggle->world = world;
        }
}

// The option the menu wants: a choice's index among its options, a switch's or a hold's 1 on, 0 off.
int optionWanted(Toggle& toggle)
{
    if (!toggle.choice)
        return std::atomic_ref(toggle.shown).load() ? 1 : 0;
    return std::clamp(std::atomic_ref(toggle.chosen).load(), 0, static_cast<int>(toggle.line->options.size()) - 1);
}

// Whether a switch, a choice or a hold has something to do: on, or given, or its off calls due.
bool anyToggleActive()
{
    return std::ranges::any_of(g_toggles, [](const auto& toggle) {
        return optionWanted(*toggle) != 0 || toggle->given || toggle->ran;
    });
}

// A row's on calls for the option `wanted` (not 0): a choice's with that option filled in, a switch's or a hold's as written.
std::string onCalls(const Toggle& toggle, int wanted)
{
    return toggle.choice ? xm::red4::choiceCalls(*toggle.line, toggle.line->options[static_cast<std::size_t>(wanted)]) : toggle.line->call;
}

// A hold or a held choice at a pass, `wanted` the option the menu shows (optionWanted): its on calls run when due (not
// while the game is paused), its off calls once when turned off (a choice back to its first option).
void applyHold(Toggle& toggle, int wanted, bool paused)
{
    if (wanted == 0) {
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
    const bool ran = callsRun(onCalls(toggle, wanted), toggle.given ? "" : toggle.line->label, &toggle.kept);
    if (!ran && !toggle.given)
        sayRefused(toggle.line->label);
    toggle.given = !ran; // here: refused already said
}

// A switch or a choice at a pass, `wanted` the option the menu shows (optionWanted): its on calls (a choice's with that
// option) or its off calls when it differs from what it gave, its on calls again after a stall; refused, the row shows
// the game's state again.
void applySwitch(Toggle& toggle, int wanted, unsigned stalls)
{
    if (wanted == toggle.givenOption && (wanted == 0 || stalls == toggle.stalls))
        return;
    if (callsRun(wanted ? onCalls(toggle, wanted) : toggle.line->off, toggle.line->label, &toggle.kept)) {
        toggle.given = wanted != 0;
        toggle.givenOption = wanted;
        toggle.stalls = stalls;
        if (!wanted)
            xm::red4::release(toggle.kept, kCallWaitMs);
    } else if (wanted != toggle.givenOption) {
        if (toggle.choice) // refused: the row shows what the game has
            std::atomic_ref(toggle.chosen).store(toggle.givenOption);
        else
            std::atomic_ref(toggle.shown).store(toggle.given);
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
    const bool anyHeld = std::ranges::any_of(g_toggles, [](const auto& toggle) { return toggle->held && optionWanted(*toggle) != 0; });
    const bool paused = anyHeld && xm::red4::gamePaused(kCallWaitMs);
    for (const auto& toggle : g_toggles) {
        const int wanted = optionWanted(*toggle);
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
    static std::string lastError; // worker only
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
    if (error.empty()) {
        g_fovHeld = choice;
        lastError.clear();
    } else {
        sayChanged(lastError, "Field of view: " + error);
    }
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

// ---- Add items and Inventory (the manifest's give, remove and group lines): TweakDB's item records, named and described
// in the game's language, filed by their item type; what the character carries.

void runCalls(const std::string& text, const std::string& what, const std::string& done);

struct CatalogItem {
    std::string key, title, group, description; // key: the record's TweakDBID, "0x..." (the give line's {key})
    std::string kind;                           // its type in the game's language, for a carried one's details
    std::string picture;                        // its icon's key (its UIIcon record's iconKey, "0x..."), "" when none
};

// The qualities, in the Quality stat's order (Common 0 to Legendary 4); gamedataQuality's names too.
constexpr const char* kQualities[] = {"Common", "Uncommon", "Rare", "Epic", "Legendary"};

// A carried item's quality (its Quality stat, "+" by its IsItemPlus stat), "" when none.
std::string qualityOf(const xm::red4::Carried& item)
{
    if (!(item.quality >= 0 && item.quality < static_cast<float>(std::size(kQualities))))
        return {};
    return std::string(xm::tr(kQualities[static_cast<int>(item.quality)])) + (item.plus > 0 ? "+" : "");
}

// An item record's quality (its gamedataQuality's name), "" when none or Random (the loot's own roll).
std::string qualityOf(const xm::red4::Item& item)
{
    std::vector<const char*> names(std::begin(kQualities), std::end(kQualities));
    names.push_back("Iconic");
    for (const char* name : names) {
        if (item.qualityName == xm::red4::nameHash(name))
            return xm::tr(name);
        if (item.qualityName == xm::red4::nameHash(std::string(name) + "Plus"))
            return std::string(xm::tr(name)) + "+";
    }
    return item.qualityName == xm::red4::nameHash("LegendaryPlusPlus") ? std::string(xm::tr("Legendary")) + "++" : "";
}

// A carried weapon's damage per second, a garment's armor, a line each; "" for neither.
std::string combatText(const xm::red4::Carried* stats)
{
    std::string text;
    if (stats && stats->dps > 0)
        text = std::format("{}: {:.0f}", xm::tr("Damage"), stats->dps);
    if (stats && stats->armor > 0)
        text += std::format("{}{}: {:.0f}", text.empty() ? "" : "\n", xm::tr("Armor"), stats->armor);
    return text;
}

// The text beside a tile: its type and quality, a carried item's stats (each when known: -1 none), then the game's
// description.
std::string details(const std::string& kind, const std::string& quality, const xm::red4::Carried* stats,
                    const std::string& description)
{
    std::string text = kind;
    if (!quality.empty())
        text += (text.empty() ? "" : " · ") + quality;
    const std::string weight = stats && stats->weight >= 0 ? std::format("{:.1f}", stats->weight) : "";
    const std::string value = stats && stats->price > 0 ? std::format("{:.0f}", stats->price) : "";
    for (const std::string& part : {combatText(stats), xm::modules::itemDetails(weight, value, description)})
        if (!part.empty())
            text += (text.empty() ? "" : "\n") + part;
    return text;
}

// A carried item as the Inventory grid shows it.
struct CarriedItem {
    std::string id, title, group, description; // id: its gameItemID's bytes, "0x..." (the remove line's {item})
    std::string key;                            // its catalog tile's key (the give line's {key})
    int quantity = 0;
    std::string picture;                        // its catalog item's
};

std::mutex g_catalogLock;
std::vector<CatalogItem> g_catalog;                         // under g_catalogLock
std::map<std::uint64_t, CatalogItem> g_named;               // every named item of a group, by record (under g_catalogLock)
bool g_catalogRead = false;                                 // under g_catalogLock
std::vector<CarriedItem> g_carried;                         // as last read (under g_catalogLock)
std::map<std::string, int> g_carriedByKey;                  // a catalog tile's key -> how many carried (under g_catalogLock)
bool g_carriedRead = false;                                 // under g_catalogLock
std::vector<CatalogItem> g_catalogShown;                    // what each grid's tiles were filled from (render thread)
std::vector<CarriedItem> g_carriedShown;
std::atomic<long long> g_carriedWanted = 0;                 // when a grid last asked (ms since the clock's epoch)
constexpr long long kCarriedWantedMs = 3000;                // a grid asked this lately: what is carried read again
constexpr long long kCarriedEveryMs = 1000;                 // read again at most this often (each read: one game frame)
long long g_carriedReadMs = 0;                              // when it was last read (worker only)
constexpr long long kCatalogRetryMs = 10000;                // a read the game did not answer, tried again
long long g_catalogTriedMs = -kCatalogRetryMs;              // worker only

// A record's TweakDBID as the give line takes it: "0x0B00000012345678".
std::string recordKey(std::uint64_t id)
{
    return std::format("0x{:016X}", id);
}

// ---- The items' pictures: each icon's part of its atlas (inkatlas), cut from the atlas's texture, read from the
// game's archives on a thread of their own (a long read the worker does not wait on; whatever happens there, the game
// goes on without pictures).

xm::modules::pictures::Store g_pictures;
std::mutex g_garagePicturesLock;
std::set<std::uint64_t> g_garagePicturesAsked; // the garage's icons whose pictures were asked (under g_garagePicturesLock)
constexpr int kPictureSide = 128; // pixels each way at most: a tile's picture is smaller, and 3000 of them stay light
constexpr int kIconReadTries = 3; // the icon records asked this many times (kCatalogRetryMs apart) before giving up

// The game's Oodle (in its bin\x64, loaded by the game) unpacking a Kraken segment; -1 when it is not there. Given its
// decoder's memory: the game's Oodle asserts (and the game stops) when it would allocate its own.
std::int64_t unpackKraken(const void* packed, std::int64_t packedSize, void* out, std::int64_t size)
{
    using Decompress = std::int64_t (*)(const void*, std::int64_t, void*, std::int64_t, int, int, int, void*, std::int64_t,
                                        void*, void*, void*, std::int64_t, int);
    using MemoryNeeded = std::int64_t (*)(int compressor, std::int64_t size);
    static const HMODULE oodle = GetModuleHandleW(L"oo2ext_7_win64.dll");
    static const auto decompress = oodle ? reinterpret_cast<Decompress>(GetProcAddress(oodle, "OodleLZ_Decompress")) : nullptr;
    static const auto needed = oodle ? reinterpret_cast<MemoryNeeded>(GetProcAddress(oodle, "OodleLZDecoder_MemorySizeNeeded")) : nullptr;
    constexpr int kAnyCompressor = -1, kFuzzSafe = 1, kThreadPhaseAll = 3; // checked input, single-threaded
    if (!decompress || !needed)
        return -1;
    std::vector<std::uint8_t> memory(static_cast<std::size_t>(std::max<std::int64_t>(0, needed(kAnyCompressor, size))));
    return decompress(packed, packedSize, out, size, kFuzzSafe, 0, 0, nullptr, 0, nullptr, nullptr, memory.data(),
                      static_cast<std::int64_t>(memory.size()), kThreadPhaseAll);
}

// The game's folder (its executable in bin\x64).
std::filesystem::path gameFolder()
{
    return xm::modules::runningExecutable().parent_path().parent_path().parent_path();
}

// An atlas's parts and its texture's pixels (upright RGBA); no pixels, with `why`, when a file could not be read.
struct AtlasPixels {
    std::unordered_map<std::uint64_t, std::array<float, 4>> parts;
    std::vector<std::uint8_t> rgba;
    int width = 0, height = 0;
};
// An atlas's texture and parts, read from the archives; none with `why`.
std::optional<xm::red4::Atlas> atlasOf(const xm::red4::Archives& archives, std::uint64_t path, std::string& why)
{
    std::vector<std::string> atlasFile = archives.read(path, why);
    const std::optional<xm::red4::Cr2w> file = atlasFile.empty() ? std::nullopt : xm::red4::readCr2w(std::move(atlasFile[0]), why);
    return file ? xm::red4::readAtlas(*file, why) : std::nullopt;
}

// An atlas's parts and its texture's pixels; `parsed` the atlas when already read (by findByPart), else read here.
AtlasPixels atlasPixels(const xm::red4::Archives& archives, std::uint64_t path, std::optional<xm::red4::Atlas> parsed,
                        std::string& why)
{
    AtlasPixels pixels;
    std::optional<xm::red4::Atlas> atlas = parsed ? std::move(parsed) : atlasOf(archives, path, why);
    if (!atlas)
        return pixels;
    pixels.parts = std::move(atlas->parts);
    std::vector<std::string> texture = archives.read(xm::red4::nameHash(atlas->texture), why); // its CR2W, then its pixels
    if (texture.size() < 2)
        return why = why.empty() ? "its texture holds no pixels" : why, pixels;
    if (const std::optional<xm::red4::Cr2w> header = xm::red4::readCr2w(std::move(texture[0]), why))
        pixels.rgba = xm::red4::readTexture(*header, texture[1], pixels.width, pixels.height, why);
    return pixels;
}

// A picture made or refused (`why`): the catalog's counted on its pages (`expected`), any other kept as it comes, a
// refusal said in the log.
void putPicture(const std::string& key, std::vector<std::uint8_t> rgba, int side, const std::string& why, bool expected)
{
    std::string refused;
    if (expected)
        g_pictures.add(key, std::move(rgba), side, side, why);
    else if (!g_pictures.keep(key, std::move(rgba), side, side, refused))
        say(std::format("picture {}: {}", key, refused.empty() ? why : refused));
}

// The game's archives, their index (675,000 files) read once for the session by the first that needs them. Any thread.
const xm::red4::Archives& gameArchives()
{
    static const xm::red4::Archives archives({gameFolder() / "archive" / "pc" / "ep1", gameFolder() / "archive" / "pc" / "content"}, unpackKraken);
    return archives;
}

// What the pictures are read from, once for the session: the game's icon records (by iconKey) and its archives. Read by
// the first load that needs them; a failure is not kept, the next load tries again.
struct PictureSources {
    std::map<std::uint64_t, xm::red4::Icon> icons;
    const xm::red4::Archives* archives = nullptr;
};
const PictureSources& pictureSources()
{
    static std::mutex lock; // one reading at a time; the sources are then only read
    static PictureSources sources;
    const std::lock_guard guard(lock);
    if (sources.archives)
        return sources;
    std::string error;
    // A load or a pause can keep the game from answering: tried again, as the catalog is.
    for (int tries = 1; !xm::red4::readIcons(sources.icons, error); ++tries) {
        if (tries == kIconReadTries)
            throw std::runtime_error("icons: " + error);
        std::this_thread::sleep_for(std::chrono::milliseconds(kCatalogRetryMs));
    }
    sources.archives = &gameArchives();
    return sources;
}

// Pictures to cut: atlas -> (icon, part), and the atlases already read on the way (findByPart's).
using ByAtlas = std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, std::uint64_t>>>;
using Parsed = std::map<std::uint64_t, xm::red4::Atlas>;

// Where the pictures without an icon record are (foods, drinks: the game makes theirs from their IconPath): each atlas
// the records name searched for a part of that name (`byPart`: part -> icons), found ones put in `byAtlas` (their
// atlases kept in `parsed`), those left said missing.
void findByPart(const PictureSources& sources, std::map<std::uint64_t, std::vector<std::uint64_t>> byPart, ByAtlas& byAtlas,
                Parsed& parsed, bool expected)
{
    std::set<std::uint64_t> atlases;
    for (const auto& [id, icon] : sources.icons)
        atlases.insert(icon.atlas);
    for (const std::uint64_t path : atlases) {
        if (byPart.empty())
            break;
        std::string why;
        std::optional<xm::red4::Atlas> atlas = atlasOf(*sources.archives, path, why);
        if (!atlas)
            continue;
        bool used = false;
        for (const auto& [part, rect] : atlas->parts)
            if (const auto named = byPart.find(part); named != byPart.end()) {
                for (const std::uint64_t icon : named->second)
                    byAtlas[path].emplace_back(icon, part);
                byPart.erase(named);
                used = true;
            }
        if (used)
            parsed.emplace(path, std::move(*atlas));
    }
    for (const auto& [part, left] : byPart)
        for (const std::uint64_t icon : left)
            putPicture(recordKey(icon), {}, 0, "no icon record, no atlas part of its IconPath", expected);
}

// Each picture of `byAtlas` cut from its atlas's texture: atlases read one at a time, each texture decoded once for all
// its parts.
void cutPictures(const xm::red4::Archives& archives, const ByAtlas& byAtlas, Parsed parsed, bool expected)
{
    for (const auto& [atlasPath, parts] : byAtlas) {
        std::string why;
        const auto known = parsed.find(atlasPath);
        std::optional<xm::red4::Atlas> read = known != parsed.end() ? std::optional(std::move(known->second)) : std::nullopt;
        const AtlasPixels atlas = atlasPixels(archives, atlasPath, std::move(read), why);
        for (const auto& [icon, part] : parts) {
            const auto rect = atlas.parts.find(part);
            int side = 0;
            std::vector<std::uint8_t> picture;
            if (!atlas.rgba.empty() && rect != atlas.parts.end())
                picture = xm::red4::iconOf(atlas.rgba, atlas.width, atlas.height, rect->second, kPictureSide, side);
            const std::string refusal = atlas.rgba.empty()            ? std::format("atlas {:016X}: {}", atlasPath, why)
                                        : rect == atlas.parts.end() ? "not in its atlas"
                                                                      : "its part holds no pixel";
            putPicture(recordKey(icon), std::move(picture), side, refusal, expected);
        }
    }
}

// The pictures of `wanted` (icon keys, each with its IconPath's part). `expected`: the catalog's, counted on its pages
// while they load; else more of them (a garage's vehicles), kept as they come.
void loadPictures(std::map<std::uint64_t, std::uint64_t> wanted, bool expected)
{
    try {
        if (expected)
            g_pictures.expect(wanted.size());
        const PictureSources& sources = pictureSources();
        ByAtlas byAtlas;
        std::map<std::uint64_t, std::vector<std::uint64_t>> byPart; // no icon record: its IconPath's part -> icons
        for (const auto& [icon, part] : wanted)
            if (const auto found = sources.icons.find(icon); found != sources.icons.end())
                byAtlas[found->second.atlas].emplace_back(icon, found->second.part);
            else if (part)
                byPart[part].push_back(icon);
            else
                putPicture(recordKey(icon), {}, 0, "no icon record", expected);
        Parsed parsed;
        findByPart(sources, std::move(byPart), byAtlas, parsed, expected);
        cutPictures(*sources.archives, byAtlas, std::move(parsed), expected);
        if (expected)
            say(std::format("pictures: {}, {} archived files indexed", g_pictures.tally(), sources.archives->size()));
    } catch (const std::exception& error) {
        if (expected) {
            g_pictures.expect(0); // none more coming: the pages stop saying they are loading
        } else { // the garage's: asked again at its next reading
            const std::lock_guard lock(g_garagePicturesLock);
            for (const auto& [icon, part] : wanted)
                g_garagePicturesAsked.erase(icon);
        }
        say(std::string("pictures not read: ") + error.what());
    }
}

// ---- The Overlay page: the mark lines' targets, seen through the game's active camera

constexpr auto kReadyKept = std::chrono::seconds(1); // the character's presence asked again after this long

std::optional<overlay::View> overlayView(std::string& error)
{
    xm::red4::Camera camera; // read at a tick of the game: paced by it
    if (!xm::red4::readCamera(camera, error))
        return std::nullopt;
    overlay::View view{};
    for (int i = 0; i < 3; ++i) {
        view.place[i] = camera.place[i];
        view.ahead[i] = camera.ahead[i];
        view.up[i] = camera.up[i];
    }
    view.fov = camera.fov * xm::modules::freecam::kRadiansPerDegree;
    return view;
}

bool overlayPoints(std::size_t line, double range, int, std::vector<overlay::Point>& points, std::string& error)
{
    const xm::red4::MarkLine& mark = g_manifest->marks[line];
    std::vector<xm::red4::Target> targets;
    if (!xm::red4::readTargets({mark.query, static_cast<float>(range), mark.classes, mark.unless, mark.hostile}, targets, error))
        return false;
    for (const xm::red4::Target& target : targets) {
        overlay::Point point{target.x, target.y, target.z};
        point.id = std::format("{:x}", target.object);
        point.title = target.name;
        point.bar = target.health; // an enemy's health bar; -1 none
        if (point.title.empty() && target.record) { // an item on the ground: named as the catalog names its record
            const std::lock_guard lock(g_catalogLock);
            if (const auto named = g_named.find(target.record); named != g_named.end())
                point.title = named->second.title;
        }
        point.line = line;
        point.hostile = mark.hostile;
        point.treasure = mark.treasure;
        points.push_back(std::move(point));
    }
    return true;
}

// A save in and not loading, asked of the game at most once a second: the overlay's threads ask before each read.
bool overlayReady()
{
    static std::mutex lock; // guards both
    static std::chrono::steady_clock::time_point asked;
    static bool ready = false;
    const std::lock_guard guard(lock);
    if (const auto now = std::chrono::steady_clock::now(); now - asked > kReadyKept) {
        ready = xm::red4::ticking() && xm::red4::characterReady(kCallWaitMs);
        asked = now;
    }
    return ready;
}

// A line's calls (title, inmenu) asked: whether their last value is not 0; none when they gave no number (the game
// busy), its error said once in the log under `line` (`lastError`, the caller's thread's, keeps the last one said).
std::optional<bool> askTrue(const std::string& lineCalls, std::string_view line, std::string& lastError)
{
    std::string out;
    std::optional<double> last;
    if (xm::red4::run(xm::red4::calls(lineCalls), out, kCallWaitMs, nullptr, &last) && last) {
        lastError.clear();
        return *last != 0;
    }
    sayChanged(lastError, std::format("{}: {}", line, out.empty() ? "no number returned" : out));
    return std::nullopt;
}

// The inmenu line's calls: true while one of the game's menus shows over play (none: never).
bool gameMenuShown()
{
    static std::string lastError; // the overlay's thread only
    return !g_manifest->inMenu.empty() && askTrue(g_manifest->inMenu, "inmenu", lastError).value_or(false);
}

void startOverlay(const PwHost* host)
{
    if (g_manifest->marks.empty())
        return;
    overlay::Source source;
    for (const xm::red4::MarkLine& mark : g_manifest->marks)
        source.marks.push_back({mark.label, mark.icon, false});
    source.view = overlayView;
    source.points = overlayPoints;
    source.ready = overlayReady;
    source.hides = [] { return xm::red4::gamePaused(kCallWaitMs) || gameMenuShown(); }; // its menus: nothing over them
    source.say = say;
    source.minimap = g_manifest->worldMap.has_value();
    overlay::start(host, std::move(source));
}

// A carried item's gameItemID as the remove line takes it: its bytes in memory order, "0x...".
std::string itemKey(const xm::red4::Bytes& id)
{
    std::string text = "0x";
    for (const std::uint8_t byte : id)
        text += std::format("{:02X}", byte);
    return text;
}

using xm::modules::nowMs;

// The seconds since `last`, which becomes now: a driver's frame.
float nextFrame(std::chrono::steady_clock::time_point& last)
{
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - last).count();
    last = now;
    return seconds;
}

// The game in front and the menu closed: the keys are the drivers'.
bool keysForDriver(HWND window)
{
    return !g_host->menuOpen() && xm::gameInFront(window);
}

// A place as a line's {x} {y} {z}.
std::map<std::string, std::string> placeValues(float x, float y, float z)
{
    return {{"x", std::format("{}", x)}, {"y", std::format("{}", y)}, {"z", std::format("{}", z)}};
}

// Where the character faces, on the ground: `ahead` and `right` (each a unit x y); the facing's own length on the ground
// (near 0: looking straight up or down, the axes then meaningless).
float groundAxes(const float facing[3], float ahead[2], float right[2])
{
    const float length = std::hypot(facing[0], facing[1]);
    const float divisor = std::max(length, 0.01f);
    ahead[0] = facing[0] / divisor;
    ahead[1] = facing[1] / divisor;
    right[0] = ahead[1];
    right[1] = -ahead[0];
    return length;
}

// The manifest makes the item pages: give and group lines (remove too, for the Inventory).
bool itemPages()
{
    return !g_manifest->give.empty() && !g_manifest->groups.empty();
}

bool catalogWanted()
{
    if (!itemPages())
        return false;
    const std::lock_guard lock(g_catalogLock);
    return !g_catalogRead && nowMs() - g_catalogTriedMs >= kCatalogRetryMs;
}

bool carriedWanted()
{
    const long long now = nowMs();
    return !g_manifest->remove.empty() && now - g_carriedWanted.load() < kCarriedWantedMs && now - g_carriedReadMs >= kCarriedEveryMs;
}

// An item's picture's key: its icon's iconKey, as loadPictures keeps it; "" when it has none.
std::string pictureKey(const xm::red4::Item& item)
{
    return item.icon ? recordKey(xm::red4::iconKey(item.icon)) : "";
}

// On the worker, once the character is there: every named item of a type a group line names.
void readCatalog()
{
    g_catalogTriedMs = nowMs();
    std::vector<xm::red4::Item> items;
    std::string error;
    static std::string lastError; // worker only
    if (!xm::red4::readItems(items, error)) {
        sayChanged(lastError, "catalog: " + error);
        return;
    }
    std::map<std::uint64_t, const std::string*> groups;
    for (const auto& [type, group] : g_manifest->groups)
        groups.emplace(xm::red4::nameHash(type), &group);
    // One tile per name in a group: an item's records (its qualities, the presets its wearers carry) share one, the best
    // quality given (the lowest id among equals: the same from one session to the next).
    std::map<std::pair<std::string, std::string>, const xm::red4::Item*> best;
    std::map<std::uint64_t, CatalogItem> named;
    for (const xm::red4::Item& item : items)
        if (const auto group = groups.find(item.type); group != groups.end() && !item.name.empty()) {
            const xm::red4::Item*& kept = best[{*group->second, item.name}];
            if (!kept || item.quality > kept->quality || (item.quality == kept->quality && item.id < kept->id))
                kept = &item;
            named[item.id] = {"", item.name, *group->second, item.description, item.kind, ""};
        }
    std::vector<CatalogItem> catalog;
    std::map<std::uint64_t, std::uint64_t> pictures; // the icons shown, each read once: icon key -> its IconPath's part
    for (const auto& [shown, item] : best) {
        catalog.push_back({recordKey(item->id), shown.second, shown.first,
                           details(item->kind, qualityOf(*item), nullptr, item->description), item->kind, pictureKey(*item)});
        if (item->icon)
            pictures.emplace(xm::red4::iconKey(item->icon), item->iconPart);
    }
    if (pictures.empty()) // the icon resolver missing (a game update): no archive read for nothing
        say("pictures: no item's icon found");
    else
        std::thread(loadPictures, std::move(pictures), true).detach();
    // A carried record's tile: the one shown under its name, whichever record it is.
    for (auto& [id, item] : named) {
        const xm::red4::Item& tile = *best.at({item.group, item.title});
        item.key = recordKey(tile.id);
        item.picture = pictureKey(tile);
    }
    say(std::format("catalog: {} item records, {} shown", items.size(), catalog.size()));
    const std::lock_guard lock(g_catalogLock);
    g_catalog = std::move(catalog);
    g_named = std::move(named);
    g_catalogRead = true;
}

// On the worker, while a grid is open: what the character carries, the items the catalog names.
void readCarried()
{
    g_carriedReadMs = nowMs();
    std::vector<xm::red4::Carried> carried;
    std::string error;
    static std::string lastError; // worker only: said once, not at each read
    if (!xm::red4::readCarried(carried, error)) {
        sayChanged(lastError, "carried: " + error);
        return;
    }
    lastError.clear();
    const std::lock_guard lock(g_catalogLock);
    g_carried.clear();
    g_carriedByKey.clear();
    for (const xm::red4::Carried& item : carried) {
        const auto named = g_named.find(item.record());
        if (named == g_named.end() || item.quantity <= 0)
            continue; // an item no group names: a quest's, a shard
        g_carried.push_back({itemKey(item.id), named->second.title, named->second.group,
                             details(named->second.kind, qualityOf(item), &item, named->second.description), named->second.key,
                             item.quantity, named->second.picture});
        g_carriedByKey[named->second.key] += item.quantity;
    }
    std::ranges::sort(g_carried, {}, [](const CarriedItem& item) { return std::tie(item.group, item.title, item.id); });
    g_carriedRead = true;
}

void fillCatalog(PwPage* page, void*)
{
    g_carriedWanted = nowMs(); // the quantities carried, beside the tiles
    std::map<std::string, int> carried;
    {
        const std::lock_guard lock(g_catalogLock);
        if (!g_catalogRead) {
            g_host->decorate(page, "add", "");
            g_host->loading(page, "Reading the catalog");
            return;
        }
        if (g_catalogShown.size() != g_catalog.size())
            g_catalogShown = g_catalog;
        carried = g_carriedByKey;
    }
    g_host->decorate(page, "add", xm::later("Items in the catalog: {}", g_catalogShown.size()).c_str());
    for (const CatalogItem& item : g_catalogShown) {
        const auto found = carried.find(item.key);
        g_host->tile(page, item.title.c_str(), xm::tr(item.group.c_str()),
                     found == carried.end() ? "" : std::format("x {}", found->second).c_str(), "", false);
        g_host->describe(page, item.description.c_str());
        g_pictures.show(g_host, page, item.picture);
    }
    g_pictures.loading(g_host, page);
}

void fillCarried(PwPage* page, void*)
{
    g_carriedWanted = nowMs();
    {
        const std::lock_guard lock(g_catalogLock);
        if (!g_catalogRead || !g_carriedRead) {
            g_host->decorate(page, "inventory", "");
            g_host->loading(page, g_catalogRead ? "Reading the items carried" : "Reading the catalog");
            return;
        }
        g_carriedShown = g_carried;
    }
    g_host->decorate(page, "inventory", xm::later("Items carried: {}", g_carriedShown.size()).c_str());
    for (const CarriedItem& item : g_carriedShown) {
        g_host->tile(page, item.title.c_str(), xm::tr(item.group.c_str()), std::format("x {}", item.quantity).c_str(), "", false);
        g_host->describe(page, item.description.c_str());
        g_pictures.show(g_host, page, item.picture);
    }
    g_pictures.loading(g_host, page);
}

// What a banner names: "Overture", or "Overture x3" for more than one.
std::string counted(const std::string& title, int count)
{
    return count > 1 ? std::format("{} x{}", title, count) : title;
}

// The give line with an item's record, `n` of it.
void giveItem(const std::string& key, const std::string& title, int n)
{
    runCalls(xm::red4::fill(g_manifest->give, {{"key", key}, {"count", std::to_string(n)}}), "Add items",
             xm::trf("Added {}", counted(title, n)));
}

// The give line on a grid's tiles picked, each its own run: one the game refuses leaves the others given.
template <typename Tile>
void giveTiles(const std::vector<Tile>& shown, const size_t* tiles, size_t count, int quantity)
{
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < shown.size())
            giveItem(shown[tiles[i]].key, shown[tiles[i]].title, std::max(quantity, 1));
    g_carriedWanted = nowMs();
}

void giveItems(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(g_catalogShown, tiles, count, quantity);
}

// The Inventory's Enter, as in the other kits: more of the carried items picked.
void giveCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(g_carriedShown, tiles, count, quantity);
}

// The remove line on the tiles picked: as many as chosen, never more than carried.
void removeItems(void*, const size_t* tiles, size_t count, int quantity)
{
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < g_carriedShown.size()) {
            const CarriedItem& item = g_carriedShown[tiles[i]];
            const int n = std::clamp(quantity, 1, item.quantity);
            runCalls(xm::red4::fill(g_manifest->remove, {{"item", item.id}, {"count", std::to_string(n)}}), "Inventory",
                     xm::trf("Removed {}", counted(item.title, n)));
        }
    g_carriedWanted = nowMs();
}

// ---- Summon (the summon, summoncharacter and summonrow lines): the garage's vehicles, named in the game's language, one
// summoned the way the game's own call key does (it comes from the nearest road); the game's named characters, filed by
// faction, brought a few metres behind; the manifest's own tiles.

struct SummonTile {
    std::string key, title, group; // key: the record's TweakDBID, "0x..." (the summon line's {key})
    int type = 0;                  // gamedataVehicleType (the line's {type}); kCharacter: a character's
    bool groupShown = false;       // its group already in the game's language (a faction's), else the menu's word
    std::string picture;           // a vehicle's: its icon's key, as loadPictures keeps it; "" when none
};
constexpr int kCharacter = -1;                 // a tile's type: a character, brought by the summoncharacter line
constexpr int kOwnRow = -2;                    // a tile's type: a summonrow line's, its index in the key
constexpr int kBike = 0;                       // gamedataVehicleType's Bike: filed as a motorcycle, any other as a car
constexpr const char* kCharactersGroup = "Characters"; // the group of a character with no faction (the menu's word)
constexpr int kMostSummonedAtOnce = 10;        // characters per tile and press
// Metres behind the character: the game's spawner (the police's) brings no one where the camera looks, so in front
// they came only once the player looked away; behind, at once.
constexpr float kSummonBehind = 3;
constexpr float kSummonSpacing = 1.5f;         // metres between characters brought together
std::mutex g_summonsLock;
std::vector<SummonTile> g_characters;         // the game's named characters, read once (under g_summonsLock)
bool g_charactersRead = false;                 // under g_summonsLock
long long g_charactersTriedMs = -kCatalogRetryMs; // worker only
std::vector<SummonTile> g_vehicles;    // under g_summonsLock
bool g_vehiclesRead = false;            // under g_summonsLock
std::vector<SummonTile> g_summonsShown; // what the grid's tiles were filled from (render thread)
std::atomic<long long> g_vehiclesWanted = 0; // when the grid last asked (ms): the garage read again (one unlocked since)
constexpr long long kVehiclesEveryMs = 5000;  // read again at most this often while the grid is open
long long g_vehiclesReadMs = -kVehiclesEveryMs; // worker only

bool vehiclesWanted()
{
    const long long now = nowMs();
    return !g_manifest->summon.empty() && now - g_vehiclesWanted.load() < kCarriedWantedMs && now - g_vehiclesReadMs >= kVehiclesEveryMs;
}

bool charactersWanted()
{
    if (g_manifest->summonCharacter.empty() || nowMs() - g_charactersTriedMs < kCatalogRetryMs)
        return false;
    const std::lock_guard lock(g_summonsLock);
    return !g_charactersRead;
}

// On the worker, once: the game's named characters, one tile per name in a faction (the lowest id: the same from one
// session to the next).
void loadCharacters()
{
    g_charactersTriedMs = nowMs();
    std::vector<xm::red4::Character> characters;
    std::string error;
    static std::string lastError; // worker only
    if (!xm::red4::readCharacters(characters, error)) {
        sayChanged(lastError, "characters: " + error);
        return;
    }
    std::map<std::pair<std::string, std::string>, std::uint64_t> best;
    for (const xm::red4::Character& character : characters) {
        auto [kept, added] = best.try_emplace({character.group, character.name}, character.id);
        if (!added && character.id < kept->second)
            kept->second = character.id;
    }
    std::vector<SummonTile> tiles;
    for (const auto& [shown, id] : best)
        tiles.push_back({recordKey(id), shown.second, shown.first.empty() ? kCharactersGroup : shown.first, kCharacter, !shown.first.empty()});
    say(std::format("characters: {} records, {} shown", characters.size(), tiles.size()));
    const std::lock_guard lock(g_summonsLock);
    g_characters = std::move(tiles);
    g_charactersRead = true;
}

// On the worker, while the grid is open: the garage, named.
void loadGarage()
{
    g_vehiclesReadMs = nowMs();
    std::vector<xm::red4::Vehicle> vehicles;
    std::string error;
    if (!xm::red4::readVehicles(vehicles, error)) {
        say("garage: " + error);
        return;
    }
    std::vector<SummonTile> tiles;
    std::map<std::uint64_t, std::uint64_t> pictures; // icons not asked for yet: key -> no IconPath part
    std::unique_lock asking(g_garagePicturesLock);
    for (const xm::red4::Vehicle& vehicle : vehicles)
        if (!vehicle.name.empty()) {
            const std::uint64_t icon = vehicle.icon ? xm::red4::iconKey(vehicle.icon) : 0;
            tiles.push_back({recordKey(vehicle.id), vehicle.name, vehicle.type == kBike ? "Motorcycles" : "Cars", vehicle.type, false,
                             icon ? recordKey(icon) : ""});
            if (icon && g_garagePicturesAsked.insert(icon).second)
                pictures.emplace(icon, 0);
        }
    asking.unlock();
    if (!pictures.empty())
        std::thread(loadPictures, std::move(pictures), false).detach();
    std::ranges::sort(tiles, {}, [](const SummonTile& tile) { return std::tie(tile.group, tile.title, tile.key); });
    const std::lock_guard lock(g_summonsLock);
    g_vehicles = std::move(tiles);
    g_vehiclesRead = true;
}

// A summonrow tile's line (its key: the line's index).
const xm::red4::Line& ownRow(const SummonTile& tile)
{
    return g_manifest->summonRows[std::stoul(tile.key)];
}

// The text beside a tile: a summonrow's own describe line, a character's, a vehicle's.
const char* summonDescription(const SummonTile& tile)
{
    if (tile.type == kOwnRow)
        return xm::tr(describedOr(ownRow(tile).label, kThroughGame));
    if (tile.type == kCharacter)
        return xm::tr(describedOr("Summon a character", "Comes a few metres behind you."));
    return xm::tr(describedOr("Summon", "Comes to you from the nearest road, as with the game's own call key."));
}

// Whether the page has catalogs to read (the garage, the characters), not only the manifest's own tiles.
bool summonCatalogs()
{
    return !g_manifest->summon.empty() || !g_manifest->summonCharacter.empty();
}

void fillSummons(PwPage* page, void*)
{
    g_vehiclesWanted = nowMs();
    {
        const std::lock_guard lock(g_summonsLock);
        // Loading only while a catalog is still to come: a manifest with summonrow lines alone has none to wait for.
        if (summonCatalogs() && !g_vehiclesRead && !g_charactersRead) {
            g_host->decorate(page, "summon", "");
            g_host->loading(page, "Reading the garage");
            return;
        }
        g_summonsShown = g_vehicles;
        g_summonsShown.insert(g_summonsShown.end(), g_characters.begin(), g_characters.end());
        for (std::size_t i = 0; i < g_manifest->summonRows.size(); ++i) // the manifest's own, groups and labels its texts
            g_summonsShown.push_back({std::to_string(i), xm::tr(g_manifest->summonRows[i].label.c_str()), g_manifest->summonRows[i].group, kOwnRow});
    }
    g_host->decorate(page, "summon", "");
    for (const SummonTile& tile : g_summonsShown) {
        g_host->tile(page, tile.title.c_str(), tile.groupShown ? tile.group.c_str() : xm::tr(tile.group.c_str()), "", "", false);
        g_pictures.show(g_host, page, tile.picture);
        g_host->describe(page, summonDescription(tile));
    }
}

// A character brought `n` times, side by side a few metres behind the character (where it stands and faces, read on
// the worker).
void summonCharacter(const SummonTile& tile, int n)
{
    later([tile, n] {
        float place[3] = {}, facing[3] = {};
        std::string why;
        if (!resultFloats(g_manifest->position, place, 3, why) || !resultFloats(g_manifest->facing, facing, 3, why)) {
            say("summon: " + why);
            sayRefused("Summon");
            return;
        }
        float ahead[2], right[2];
        groundAxes(facing, ahead, right);
        for (int i = 0; i < n; ++i) {
            const float side = (static_cast<float>(i) - static_cast<float>(n - 1) / 2) * kSummonSpacing;
            auto at = placeValues(place[0] - ahead[0] * kSummonBehind + right[0] * side,
                                  place[1] - ahead[1] * kSummonBehind + right[1] * side, place[2]);
            at["key"] = tile.key;
            if (!callsRun(xm::red4::fill(g_manifest->summonCharacter, at), "Summon")) {
                sayRefused("Summon");
                return;
            }
        }
        g_host->notify(xm::trf("Summoned: {}", counted(tile.title, n)).c_str());
    });
}

// A vehicle of the garage, by the summon line: it comes from the nearest road.
void summonVehicle(const SummonTile& tile)
{
    runCalls(xm::red4::fill(g_manifest->summon, {{"key", tile.key}, {"type", std::to_string(tile.type)}}), "Summon",
             xm::trf("Summoned: {}", tile.title));
}

// The tiles picked: a vehicle by the summon line (the game brings one at a time, the last one asked), a character by
// the summoncharacter line, as many as chosen; a summonrow's tile by its own calls, once.
void summonTiles(void*, const size_t* tiles, size_t count, int quantity)
{
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < g_summonsShown.size()) {
            const SummonTile& tile = g_summonsShown[tiles[i]];
            if (tile.type == kOwnRow)
                runCalls(ownRow(tile).call, ownRow(tile).label, xm::trf("Summoned: {}", xm::tr(ownRow(tile).label.c_str())));
            else if (tile.type == kCharacter)
                summonCharacter(tile, std::clamp(quantity, 1, kMostSummonedAtOnce));
            else
                summonVehicle(tile);
        }
}

void addSummonPage(const PwHost* host)
{
    if (!summonCatalogs() && g_manifest->summonRows.empty())
        return;
    PwPage* page = host->grid(host->root, "Summon", "Summon", fillSummons, summonTiles, nullptr);
    host->decorate(page, "summon", "");
}

void addItemPages(const PwHost* host)
{
    if (!itemPages())
        return;
    if (!g_manifest->remove.empty()) {
        PwPage* inventory = host->grid(host->root, "Inventory", "Add", fillCarried, giveCarried, nullptr);
        host->alternate(inventory, "Remove", removeItems, nullptr);
        host->decorate(inventory, "inventory", "");
    }
    PwPage* catalog = host->grid(host->root, "Add items", "Add", fillCatalog, giveItems, nullptr);
    host->decorate(catalog, "add", "");
}

// ---- Free camera (the freecamera line, whose calls keep $camera: the character's camera component): the camera moved
// away from the character by its local transform (SetLocalTransform), as Freefly-style mods do; back where it was when
// turned off. Moved from its own thread about 60 times a second while the game is in front and the menu closed: the
// player's own movement keys (the bindings line: forward, back, left, right, jump up, crouch down, sprint faster), else
// keys by position (W S A D on QWERTY, Z S Q D on AZERTY, E up, Q down, A on AZERTY, Shift faster); the mouse or the
// arrows to turn. The game gets neither keyboard nor mouse meanwhile. A load turns it off.

bool g_freeCamera = false;               // the menu's switch (read through atomic_ref)
std::atomic<bool> g_cameraActive{false}; // the camera driven: set by the worker once its place is read
std::atomic<unsigned> g_cameraWorld{0};  // worlds() + stalls() when turned on: another, a load (the driver waits)
unsigned g_cameraCharacter = 0;          // worlds() when turned on (worker only): another, another camera
std::mutex g_placeLock;                  // one placing at a time: no move of the driver's lands after the put-back
namespace freecam = xm::modules::freecam; // the controls, shared with the other kits' free cameras
using freecam::kRadiansPerDegree;
std::mutex g_keysLock;      // the free camera's and Fly's drivers read the keys while the worker reads them again
freecam::Keys g_cameraKeys; // the player's keys, read as the camera or Fly is turned on (under g_keysLock)

// The player's keys, from the bindings line's file under %LOCALAPPDATA%; which ones said in the log.
void readBindings()
{
    freecam::Keys keys;
    wchar_t folder[MAX_PATH] = {}; // wide: a user's folder named outside the ANSI code page is found too
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
    if (!g_manifest->bindings.empty() && size != 0 && size < MAX_PATH) {
        std::ifstream in(std::filesystem::path(folder) / g_manifest->bindings, std::ios::binary);
        const xm::red4::Bindings own = xm::red4::parseBindings(std::string{std::istreambuf_iterator<char>(in), {}});
        if (own.found())
            keys = {own.forward, own.back, own.left, own.right, own.up, own.down, own.fast};
        say(own.found() ? std::format("free camera: the player's keys ({} forward, {} up)", own.forward.size(), own.up.size())
                        : "free camera: no movement keys in %LOCALAPPDATA%\\" + g_manifest->bindings + ", keys by position instead");
    }
    const std::lock_guard lock(g_keysLock);
    g_cameraKeys = std::move(keys);
}

freecam::Motion heldKeys(HWND window)
{
    const std::lock_guard lock(g_keysLock);
    return freecam::heldMotion(window, g_cameraKeys);
}

// Where the camera is, in the character's frame (x right, y ahead, z up), and where it looks.
struct CameraView {
    float x = 0, y = 0, z = 0, yaw = 0, pitch = 0; // metres; degrees, yaw turning left
};

// A camera's local transform: a position (x y z w) and an orientation quaternion (i j k r).
struct Transform {
    float position[4] = {0, 0, 0, 1}, orientation[4] = {0, 0, 0, 1};
};

std::mutex g_cameraLock;
CameraView g_cameraView; // under g_cameraLock
Transform g_cameraHome;  // the camera's own when turned on: where it is put back

bool placeCamera(const Transform& at, std::string& why)
{
    const float* p = at.position;
    const float* q = at.orientation;
    const std::string text = std::format("{}; $camera.SetLocalTransform({} {} {} {}, {} {} {} {})", g_manifest->freeCamera, p[0], p[1],
                                         p[2], p[3], q[0], q[1], q[2], q[3]);
    return xm::red4::run(xm::red4::calls(text), why, kCallWaitMs);
}

// A view's transform: at its place, turned by its yaw about z, then tilted by its pitch about x.
Transform transformOf(const CameraView& view)
{
    const float halfYaw = view.yaw * kRadiansPerDegree / 2, halfPitch = view.pitch * kRadiansPerDegree / 2;
    const float sz = std::sin(halfYaw), cz = std::cos(halfYaw), sx = std::sin(halfPitch), cx = std::cos(halfPitch);
    return {{view.x, view.y, view.z, 1}, {cz * sx, sz * sx, sz * cx, cz * cx}};
}

// The view a transform starts from: its place, its tilt (a rotation about x only: the character's own turn is its
// body's). q and -q are the same turn: read with r >= 0, else the tilt reads near 360 degrees and jumps to the clamp.
CameraView viewOf(const Transform& at)
{
    const float* q = at.orientation;
    const float i = q[3] < 0 ? -q[0] : q[0];
    return {at.position[0], at.position[1], at.position[2], 0, 2 * std::atan2(i, std::abs(q[3])) / kRadiansPerDegree};
}

// The keyboard and mouse given back to the game, the camera put back where it was (unless it is another one); the
// timer's precision given back too.
void releaseFreeCamera(bool putBack = true)
{
    const std::lock_guard place(g_placeLock);
    if (!g_cameraActive.exchange(false))
        return;
    g_host->holdInput(false);
    timeEndPeriod(1);
    std::string why;
    if (putBack && !placeCamera(g_cameraHome, why))
        say("free camera: not put back: " + why);
}

void dropFreeCamera(const std::string& why, const char* said)
{
    releaseFreeCamera();
    std::atomic_ref(g_freeCamera).store(false);
    say("Free camera off: " + why);
    g_host->notify(xm::tr(said));
}

// Asked of the worker while the switch and the camera disagree, or while it is driven (a load to notice).
bool freeCameraWanted()
{
    return !g_manifest->freeCamera.empty() && (std::atomic_ref(g_freeCamera).load() || g_cameraActive);
}

bool g_fly = false;                      // Fly's switch (read through atomic_ref), below
std::atomic<bool> g_flying{false};       // the character held in the air, below

// The camera taken: its own transform kept to be put back, the player's keys read, the keyboard and mouse held. Flying
// stops: the two exclude each other.
void takeFreeCamera(unsigned world)
{
    std::string why;
    if (!resultFloats(g_manifest->freeCamera + "; $camera.GetLocalPosition()", g_cameraHome.position, 4, why) ||
        !resultFloats(g_manifest->freeCamera + "; $camera.GetLocalOrientation()", g_cameraHome.orientation, 4, why)) {
        dropFreeCamera(why, "Free camera not available in this game");
        return;
    }
    if (std::atomic_ref(g_fly).load()) { // only once the camera can be taken: a refused one leaves flying on
        std::atomic_ref(g_fly).store(false);
        g_flying = false;
        g_host->notify(xm::tr("Fly turned off: the free camera is on"));
    }
    {
        const std::lock_guard lock(g_cameraLock);
        g_cameraView = viewOf(g_cameraHome);
    }
    g_cameraWorld = world;
    g_cameraCharacter = xm::red4::worlds();
    readBindings(); // each time: the player may have changed them since
    timeBeginPeriod(1); // the driver's 16 ms sleeps, not Windows' 15.6 ms ticks rounded up
    g_host->holdInput(true);
    g_cameraActive = true;
}

// The worker's, the character there: the camera taken or given back as the switch says.
void applyFreeCamera()
{
    if (g_manifest->freeCamera.empty())
        return;
    const unsigned world = worldNow();
    if (g_cameraActive && world != g_cameraWorld) {
        // Another character, another camera: nothing to put back; the same one (a stall without a new save): put back.
        releaseFreeCamera(xm::red4::worlds() == g_cameraCharacter);
        std::atomic_ref(g_freeCamera).store(false);
        g_host->notify(xm::tr("Free camera turned off: the game took its view back"));
        return;
    }
    const bool wanted = std::atomic_ref(g_freeCamera).load();
    if (wanted == g_cameraActive)
        return;
    if (wanted)
        takeFreeCamera(world);
    else
        releaseFreeCamera();
}

// A load since `world` (no tick, or a stall): nothing moved, the worker turns it off at its next pass.
bool worldChangedSince(unsigned world)
{
    return !xm::red4::ticking() || worldNow() != world;
}

void driveFreeCamera()
{
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(freecam::kFrame);
        const float seconds = nextFrame(last);
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const auto window = static_cast<HWND>(g_host->window());
        if (!g_cameraActive || !keysForDriver(window) || worldChangedSince(g_cameraWorld))
            continue;
        const freecam::Motion motion = heldKeys(window);
        if (!motion.any(dx, dy))
            continue;
        Transform moved;
        {
            const std::lock_guard lock(g_cameraLock);
            freecam::moveView(g_cameraView, motion, dx, dy, seconds);
            moved = transformOf(g_cameraView);
        }
        std::string why;
        const std::lock_guard place(g_placeLock);
        if (g_cameraActive && !worldChangedSince(g_cameraWorld) && !placeCamera(moved, why))
            say("free camera: " + why);
    }
}

// ---- Fly (the fly line: where the character faces / its move, with the position line): the character held in the air
// and moved from its own thread about 60 times a second where the player's keys take it: its movement keys along where it
// faces, jump up, crouch down, sprint faster (keys by position without them). The mouse stays the game's: the move keeps
// the character's orientation in the same tick, so a turn is never undone. The free camera and flying exclude each other.

std::atomic<unsigned> g_flyWorld{0};    // worldNow() when it took off: another, a load
std::mutex g_flyLock;
float g_flyPlace[3] = {};                // where it is held (under g_flyLock)
constexpr float kLongestFlyStep = 0.1f;  // seconds: a frame longer than this moves the character this much at most
constexpr float kLeastGroundFacing = 0.01f; // a facing shorter on the ground: straight up or down

// The character put at `place` by the fly line's move, which keeps its orientation in the same tick.
bool flyTo(const float place[3], std::string& why)
{
    return xm::red4::run(xm::red4::calls(xm::red4::fill(g_manifest->fly, placeValues(place[0], place[1], place[2]))), why,
                         kCallWaitMs);
}

// Asked of the worker while the switch and the flight disagree, or while it flies (a load to notice).
bool flyWanted()
{
    return !g_manifest->fly.empty() && (std::atomic_ref(g_fly).load() || g_flying);
}

// The character taken up: the free camera given back first (the two exclude each other), held where it stands, the
// player's keys read.
void takeOff()
{
    if (std::atomic_ref(g_freeCamera).load()) {
        std::atomic_ref(g_freeCamera).store(false); // applyFreeCamera gives the camera back at this pass
        g_host->notify(xm::tr("Free camera turned off: flying is on"));
        applyFreeCamera();
    }
    std::string why;
    float place[3] = {};
    if (!resultFloats(g_manifest->position, place, 3, why)) {
        std::atomic_ref(g_fly).store(false);
        say("fly: its place could not be read: " + why);
        return;
    }
    {
        const std::lock_guard lock(g_flyLock);
        std::copy(std::begin(place), std::end(place), g_flyPlace);
    }
    g_flyWorld = worldNow();
    readBindings(); // each time: the player may have changed them since
    g_flying = true;
}

// The worker's, the character there: flying started or stopped as the switch says; the free camera's switch turned off
// when both are wanted (the one turned on last wins), a load stops it.
void applyFly()
{
    if (g_manifest->fly.empty())
        return;
    if (g_flying && worldNow() != g_flyWorld) {
        g_flying = false;
        std::atomic_ref(g_fly).store(false);
        return;
    }
    const bool wanted = std::atomic_ref(g_fly).load();
    if (wanted == g_flying)
        return;
    if (wanted)
        takeOff();
    else
        g_flying = false;
}

void driveFly()
{
    auto last = std::chrono::steady_clock::now();
    std::string said; // a refusal said once, not at each frame
    const auto sayOnce = [&said](const std::string& why) { sayChanged(said, "fly: " + why); };
    for (;;) {
        std::this_thread::sleep_for(freecam::kFrame);
        const float seconds = std::min(nextFrame(last), kLongestFlyStep); // a long wait: no leap
        const auto window = static_cast<HWND>(g_host->window());
        if (!g_flying || !keysForDriver(window) || worldChangedSince(g_flyWorld))
            continue;
        float facing[3] = {};
        std::string why;
        if (!resultFloats(g_manifest->facing, facing, 3, why)) {
            sayOnce(why);
            continue;
        }
        float ahead[2], right[2];
        if (groundAxes(facing, ahead, right) < kLeastGroundFacing)
            continue; // looking straight up or down: no way along the ground
        const freecam::Motion motion = heldKeys(window);
        const float step = (motion.fast ? freecam::kFastSpeed : freecam::kSpeed) * seconds;
        float place[3];
        {
            const std::lock_guard lock(g_flyLock);
            g_flyPlace[0] += (motion.forward * ahead[0] + motion.side * right[0]) * step;
            g_flyPlace[1] += (motion.forward * ahead[1] + motion.side * right[1]) * step;
            g_flyPlace[2] += motion.up * step;
            std::copy(std::begin(g_flyPlace), std::end(g_flyPlace), place);
        }
        // Held there even without a key: gravity would take it down between two frames otherwise.
        if (g_flying && !flyTo(place, why))
            sayOnce(why);
        else
            said.clear();
    }
}

// Whether the game is at its title screen, as its title line last said (worker only): nothing given before it says
// no. Its pre-game screens have a character already, and a change given then (the game's speed) crashed it, 2026-12-09.
std::optional<bool> g_atTitle;

// What the worker does at each pass, after a queued job: the speed and the shown values (once the game has its
// character), the switches and holds; the catalog, once; what is carried, while a grid shows it.
void pass()
{
    // The game asked once, and only while it ticks: at its start or in a load, each question would wait kCallWaitMs.
    const bool wanted = !g_manifest->shows.empty() || !g_manifest->speed.empty() || anyToggleActive() || fieldOfViewWanted() ||
                        catalogWanted() || carriedWanted() || freeCameraWanted() || flyWanted() || vehiclesWanted() ||
                        charactersWanted();
    const bool playing = g_manifest->title.empty() || g_atTitle == false;
    const bool ready = wanted && playing && xm::red4::ticking() && xm::red4::characterReady(kCallWaitMs);
    if (ready) {
        applySpeed();
        readShown();
        if (fieldOfViewWanted())
            holdFieldOfView();
        if (catalogWanted())
            readCatalog();
        if (carriedWanted())
            readCarried();
        if (vehiclesWanted())
            loadGarage();
        if (charactersWanted())
            loadCharacters();
        applyFreeCamera();
        applyFly();
    }
    applyToggles(ready);
}

// The title line's calls, once a second: their last value not 0 at the title screen; no answer (the game busy): as it
// was.
void tellTitle(xm::modules::TitleState& title)
{
    constexpr auto kAskEvery = std::chrono::seconds(1);
    static std::chrono::steady_clock::time_point next;
    if (g_manifest->title.empty() || std::chrono::steady_clock::now() < next)
        return;
    next = std::chrono::steady_clock::now() + kAskEvery;
    // No answer that long while the game ticks (a game update broke the title line): played, as before the line held
    // everything back, said once; the logo is all it then costs.
    constexpr int kUnansweredGiveUp = 30; // asks, one a second
    static std::string lastError; // worker only
    static int unanswered = 0;    // worker only
    if (const std::optional<bool> shown = askTrue(g_manifest->title, "title", lastError)) {
        unanswered = 0;
        g_atTitle = shown;
        title.tell(g_host, *shown);
    } else if (xm::red4::ticking() && ++unanswered == kUnansweredGiveUp && !g_atTitle) {
        say(std::format("title: no answer for {} s while the game runs: switches given without it", kUnansweredGiveUp));
        g_atTitle = false;
    }
}

void work()
{
    xm::modules::TitleState title; // the title screen (the title line) told to the menu, for its logo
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
        tellTitle(title);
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
    if (!xm::red4::run(xm::red4::calls(xm::red4::fill(g_manifest->teleport, xm::modules::positions::coordinates(place))), why,
                       kCallWaitMs))
        return false;
    // Flying: held at the new place, else Fly's next move takes the character back.
    const std::lock_guard lock(g_flyLock);
    g_flyPlace[0] = static_cast<float>(place.x);
    g_flyPlace[1] = static_cast<float>(place.y);
    g_flyPlace[2] = static_cast<float>(place.z);
    return true;
}

// A +place button: to where its last call says, as to a saved position. No place now (no handle on the way: zeros): said.
void goToPlace(const xm::red4::Line& line)
{
    later([&line] {
        float xyz[3] = {};
        std::string why;
        if (!resultFloats(line.call, xyz, std::size(xyz), why) || std::ranges::all_of(xyz, [](float v) { return v == 0; })) {
            say(std::format("{}: no place{}", line.label, why.empty() ? "" : ": " + why));
            sayRefused(line.label);
            return;
        }
        xm::modules::positions::teleport({g_manifest->game, xyz[0], xyz[1], xyz[2]}, line.label);
    });
}

// ---- Pages

void addCalls(const PwHost* host, PwPage* page, const std::vector<xm::red4::Line>& calls)
{
    const auto run = [](const xm::red4::Line& line) {
        if (line.place)
            goToPlace(line);
        else
            runCalls(line.call, line.label, xm::tr(line.label.c_str()));
    };
    xm::modules::addWithPicks(host, page, calls, [](const xm::red4::Line& line) { return line.pick; }, [host, page](const xm::red4::Line& call) {
        host->action(page, call.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::red4::Line*>(user);
            if (line->place)
                goToPlace(*line);
            else
                runCalls(line->call, line->label, xm::tr(line->label.c_str()));
        }, const_cast<xm::red4::Line*>(&call));
        host->describe(page, describedOr(call.label, kThroughGame));
    }, run);
}

// A page's holds, switches and choices, in the manifest's order: the creator groups them (survival, combat, moving),
// whatever kind each is.
void addSwitches(const PwHost* host, PwPage* page, const std::vector<xm::red4::Line>& holds, const std::vector<xm::red4::Line>& toggles,
                 const std::vector<xm::red4::Line>& choices)
{
    enum class Kind { Hold, Switch, Choice };
    std::vector<std::pair<const xm::red4::Line*, Kind>> rows;
    for (const xm::red4::Line& line : holds)
        rows.emplace_back(&line, Kind::Hold);
    for (const xm::red4::Line& line : toggles)
        rows.emplace_back(&line, Kind::Switch);
    for (const xm::red4::Line& line : choices)
        rows.emplace_back(&line, Kind::Choice);
    std::ranges::stable_sort(rows, {}, [](const auto& row) { return row.first->order; });
    for (const auto& [line, kind] : rows) {
        const bool held = kind == Kind::Hold || line->held; // a hold, or a choice with +hold
        Toggle& toggle = *g_toggles.emplace_back(std::make_unique<Toggle>(Toggle{line, held}));
        if (held && line->every)
            g_pass = std::min(g_pass, std::chrono::milliseconds(line->every));
        if (kind == Kind::Choice) {
            toggle.choice = true;
            for (const float value : line->options)
                toggle.names.push_back(xm::red4::choiceName(*line, value));
            for (const std::string& name : toggle.names)
                toggle.options.push_back(name.c_str());
            host->choice(page, line->label.c_str(), &toggle.chosen, toggle.options.data(), static_cast<int>(toggle.options.size()));
        } else {
            host->toggle(page, line->label.c_str(), &toggle.shown);
        }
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
    amount->file = xm::modules::amountFile(g_manifest->exe, line.label);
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
    xm::modules::giveSections(host, player, manifest.sections);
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
    addSwitches(host, player, manifest.holds, manifest.toggles, manifest.choices);
    addItemPages(host);
    addSummonPage(host);
    if (manifest.worldCalls.empty() && manifest.worldToggles.empty() && manifest.worldHolds.empty() && manifest.worldChoices.empty() &&
        manifest.speed.empty() &&
        manifest.worldAmounts.empty() && manifest.position.empty() && manifest.freeCamera.empty())
        return;
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    xm::modules::giveSections(host, world, manifest.sections);
    // Game speed first, as in the other kits.
    if (!manifest.speed.empty()) {
        host->choice(world, "Game speed", &g_speed, kSpeedNames, static_cast<int>(std::size(kSpeedNames)));
        host->describe(world, describedOr("Game speed", "Slows the whole game down or speeds it up. Set again after each load."));
    }
    if (!manifest.freeCamera.empty()) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, describedOr("Free camera", "The view leaves the character, the game gets no keys: mouse or arrows turn, "
                                                         "your movement keys move (jump up, crouch down, sprint faster). A load takes "
                                                         "the view back."));
    }
    if (!manifest.fly.empty()) {
        host->toggle(world, "Fly", &g_fly);
        host->describe(world, describedOr("Fly", "The character flies with the game's own keys: moving along the view, jump (or E) up, "
                                                 "crouch (or Q) down, sprint faster."));
    }
    if (!manifest.position.empty()) {
        xm::modules::positions::add(*host, world, "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt",
                                    {characterPlace, moveCharacter, [](std::function<void()> job) { later(std::move(job)); }});
    }
    addCalls(host, world, manifest.worldCalls);
    for (const xm::red4::Line& amount : manifest.worldAmounts)
        addAmount(host, world, amount, kGivesAmount);
    addSwitches(host, world, manifest.worldHolds, manifest.worldToggles, manifest.worldChoices);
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
    auto manifest = xm::modules::findManifest(
        host, xm::red4::parseManifest, [](std::string_view text) { return text.find("engine redengine4") != std::string_view::npos; },
        sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no REDengine 4 manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::red4::Manifest(std::move(*manifest));
    xm::modules::giveTheme(host, sealedTheme, g_manifest->theme);
    xm::modules::giveTranslations(host, sealedTranslations, g_manifest->translations);
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    xm::modules::sayIfUpdated(host, exe, g_manifest->build);
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    addPages(host);
    startOverlay(host);
    if (!g_manifest->position.empty()) // a tab of its own, below the Overlay's
        worldmap::add(host, host->root,
                      {[]() -> std::optional<worldmap::Where> {
                           if (!g_manifest->title.empty() && g_atTitle != false) // on the worker; a character before the game: not one to show or move
                               return std::nullopt;
                           const auto place = characterPlace();
                           return place ? std::optional(worldmap::Where{place->x, place->y, place->z}) : std::nullopt;
                       },
                       [](const worldmap::Where& where, std::string& why) { return moveCharacter({g_manifest->game, where.x, where.y, where.z}, why); },
                       [](std::function<void()> job) { later(std::move(job)); },
                       []() -> const xm::red4::Archives* {
                           try {
                               return &gameArchives();
                           } catch (const std::exception& error) {
                               say(std::string("the archives are not read: ") + error.what());
                               return nullptr;
                           }
                       },
                       say},
                      *g_manifest);
    // The address file (150 MB) read on the worker: the game's start is not held up; calls wait for it there.
    std::thread([addresses = std::filesystem::path(exe).parent_path() / g_manifest->addresses] {
        if (const std::string error = xm::red4::install(addresses); !error.empty())
            say("engine: " + error);
        work();
    }).detach();
    if (!g_manifest->freeCamera.empty())
        std::thread(driveFreeCamera).detach();
    if (!g_manifest->fly.empty())
        std::thread(driveFly).detach();
    return true;
}
