// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module, for players: infinite health, stamina..., and the inventory, in Unreal games.
// A manifest next to this DLL (<anything>.manifest, whose "exe" line names the game) lists the values by
// name; they are found by reflection after each game load, so nothing depends on addresses.

#include "artwork.hpp"
#include "blocks.hpp"
#include "commands.hpp"
#include "eaches.hpp"
#include "loot.hpp"
#include "sets.hpp"
#include "switch_groups.hpp"
#include "factor_rows.hpp"
#include "../common/clock.hpp"
#include "../common/factor_choice.hpp"
#include "tables.hpp"
#include "weights.hpp"
#include "first_person.hpp"
#include "fov.hpp"
#include "literals.hpp"
#include "stops.hpp"
#include "summons.hpp"
#include "rows.hpp"
#include "overlay.hpp"
#include "world_map.hpp"
#include "enemies.hpp"
#include "objects.hpp"
#include "core/build.hpp"
#include "core/i18n.hpp"
#include "unreal/manifest.hpp"
#include "core/manifest_syntax.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/sections.hpp"
#include "../common/start_patches.hpp"
#include "../common/title_state.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/module.hpp"
#include "../common/page_rows.hpp"
#include "../common/stored.hpp"
#include "other_build.hpp"
#include "camera.hpp"
#include "positions.hpp"
#include "unreal/calls.hpp"
#include "unreal/holder.hpp"
#include "unreal/inventory.hpp"
#include "../common/free_camera.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <deque>
#include <cstdio>
#include <functional>
#include <format>
#include <memory>
#include <optional>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <map>
#include <set>
#include <unordered_set>
#include <vector>

namespace {

using xm::modules::g_host;
using xm::modules::say;
using objects::readGame;
xm::unreal::Holder* g_holder = nullptr;       // lives until the game exits
xm::unreal::Inventory* g_inventory = nullptr; // same

// What the open grids show, in tile order: kept until they are filled again.
std::vector<xm::unreal::CarriedItem> g_carried;
std::vector<xm::unreal::CatalogItem> g_catalog;

// What the holder and the inventory work with: the game's memory and the log.
xm::unreal::Access gameAccess()
{
    return {readGame, [](std::uintptr_t address, const void* data, std::size_t size) { return g_host->write(address, data, size); }, say};
}

constexpr const char* kMissing = "Not available in this game version";
std::string g_goldLabel = "Gold to add"; // the money row's text (a manifest's currency names it), greyed when missing

// ---- Character: the manifest's show and call lines, game functions called on the holder's thread.

const xm::Manifest* g_manifest = nullptr; // lives as long as the game: the rows point into it
std::mutex g_shownLock;
std::vector<std::string> g_shown;           // each show line's value, as last read ("16")
std::atomic<bool> g_readQueued = false;
// The show values, read again on the holder's thread; one read waiting at most.
void readShown()
{
    if (!g_manifest || g_manifest->shows.empty() || g_readQueued.exchange(true))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (!objects::settled(*g_host, pawn)) { // "..." until then
            g_readQueued = false;
            return;
        }
        std::vector<std::string> values;
        static std::map<std::string, std::string> lastErrors; // by label, each said when it changes: read every second
        for (const xm::ManifestCommand& show : g_manifest->shows) {
            std::string value = "-";
            const std::string failed = commands::run(ue, show, &value, pawn);
            xm::modules::sayChanged(lastErrors[show.label], failed.empty() ? "" : "character: " + show.label + ": " + failed);
            values.push_back(value);
        }
        {
            const std::lock_guard lock(g_shownLock);
            g_shown = std::move(values);
        }
        g_readQueued = false;
    });
}

// A TMap's elements, {key, value, hash links}, with an 8-byte key and a value of at most 8 bytes: both maps read below
// (RowMap, FName -> row; a row's ingredients, object -> int32) are laid out so.
constexpr std::uintptr_t kMapElementBytes = 24;
constexpr std::uintptr_t kMapValueAt = 8;
// Caps on counts read from the game: a count read wrongly would otherwise walk far into memory.
constexpr std::int32_t kMostRecipes = 1000;
constexpr std::int32_t kMostIngredients = 64;

// The recipe table's rows, read from its object: none when the table or its row structure is not there.
struct RecipeRows {
    std::uintptr_t rows = 0;          // RowMap's elements
    std::int32_t count = 0;           // and how many
    bool read = false;                // false if RowMap could not be read
    std::int32_t ingredientsAt = -1;  // the ingredients map in a row, -1 if the row structure has none
};
std::optional<RecipeRows> recipeRows(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestRecipes& line)
{
    const std::int32_t tableAt = object ? ue.offsetOf(ue.classOf(object), line.table) : -1;
    std::uintptr_t table = 0;
    if (tableAt < 0 || !readGame(object + static_cast<std::uintptr_t>(tableAt), &table, 8) || !table)
        return std::nullopt;
    const std::uintptr_t tableClass = ue.classOf(table);
    const std::int32_t rowStructAt = tableClass ? ue.offsetOf(tableClass, "RowStruct") : -1;
    std::uintptr_t rowStruct = 0;
    if (rowStructAt < 0 || !readGame(table + static_cast<std::uintptr_t>(rowStructAt), &rowStruct, 8) || !rowStruct)
        return std::nullopt;
    RecipeRows found{.ingredientsAt = ue.offsetOf(rowStruct, line.ingredients)};
    // RowMap is not reflected: a TMap<FName, uint8*> right after RowStruct, the row its element's value.
    const std::uintptr_t rowMap = table + static_cast<std::uintptr_t>(rowStructAt) + 8;
    found.read = readGame(rowMap, &found.rows, 8) && readGame(rowMap + 8, &found.count, 4);
    return found;
}

// Adds to `missing` the item definitions a row's ingredients map (object -> how many) asks more of than is carried.
void addMissing(const xm::unreal::Reader& ue, std::uintptr_t map, std::unordered_map<std::uintptr_t, int>& carried,
                std::unordered_set<std::uintptr_t>& missing)
{
    std::uintptr_t elements = 0;
    std::int32_t used = 0;
    if (!readGame(map, &elements, 8) || !readGame(map + 8, &used, 4))
        return;
    for (std::int32_t e = 0; e < used && e < kMostIngredients; ++e) {
        const std::uintptr_t element = elements + kMapElementBytes * static_cast<std::uintptr_t>(e);
        std::uintptr_t definition = 0;
        std::int32_t needed = 0;
        if (readGame(element, &definition, 8) && definition && ue.itemOf(definition) &&
            readGame(element + kMapValueAt, &needed, 4) && carried[definition] < needed)
            missing.insert(definition);
    }
}

// The item definitions the recipes line's recipes ask more of than the player carries (the herbalist's), each recipe on
// its own: one ingredient short for one of them makes it missing. The function returns the known recipes as indices
// into the table its object holds; each row has a map, item definition -> how many. None when it cannot be asked yet
// (no recipes line or inventory, the object not there, what the player carries not read).
std::optional<std::unordered_set<std::uintptr_t>> missingIngredients(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    std::unordered_set<std::uintptr_t> missing;
    const auto& line = g_manifest ? g_manifest->recipes : std::nullopt;
    if (!line || !g_inventory)
        return std::nullopt;
    const std::uintptr_t object = commands::objectOf(ue, line->objectClass, pawn);
    if (object && objects::isDefault(ue, object)) {
        commands::forgetObject(line->objectClass); // only the default yet: the live one looked for at the next ask
        return std::nullopt;
    }
    const auto table = recipeRows(ue, object, *line);
    if (!table)
        return std::nullopt;
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), line->function);
    std::unordered_map<std::uintptr_t, int> carried;
    g_inventory->refresh(); // read again for the next time (the handle model reads only while asked)
    for (const auto& item : g_inventory->carried())
        carried[item.definition] += item.count;
    if (!g_inventory->carriedRead())
        return std::nullopt; // not read yet: every ingredient would seem missing (and the game's call is not made for nothing)
    std::vector<std::uint8_t> params;
    if (!function || table->ingredientsAt < 0 || !table->read ||
        !objects::callFilled(ue, *g_host, object, function, {}, params).empty())
        return std::nullopt;
    // shortcut: the returned array is the game's allocation and is never freed (4 bytes per recipe, every 30 s while the
    // herbalist is on); free it through the engine's allocator if a session ever runs long enough to matter.
    for (const auto& field : ue.fields(function)) {
        const auto array = field.name == "ReturnValue" && field.type == "ArrayProperty" ? calls::arrayIn(params, field.offset) : std::nullopt;
        if (!array)
            continue;
        for (std::int32_t k = 0; k < array->count && k < kMostRecipes; ++k) {
            std::int32_t index = -1;
            std::uintptr_t row = 0;
            if (!readGame(array->data + 4 * static_cast<std::uintptr_t>(k), &index, 4) || index < 0 || index >= table->count ||
                !readGame(table->rows + kMapElementBytes * static_cast<std::uintptr_t>(index) + kMapValueAt, &row, 8) || !row)
                continue;
            addMissing(ue, row + static_cast<std::uintptr_t>(table->ingredientsAt), carried, missing);
        }
    }
    return missing;
}

// The byte the manifest's drawn= names, as the game has it now; none without that line or its live object. The holder's
// thread only.
std::optional<std::uint8_t> drawnNow(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!g_manifest->drawn)
        return std::nullopt;
    const xm::DrawnValue& line = *g_manifest->drawn;
    const std::uintptr_t object = commands::liveObjectOf(ue, line.objectClass, pawn);
    const std::int32_t offset = object ? ue.offsetOf(ue.classOf(object), line.field) : -1;
    std::uint8_t value = 0;
    if (offset < 0 || !readGame(object + static_cast<std::uintptr_t>(offset + line.byte), &value, 1))
        return std::nullopt;
    return value;
}

// The call lines of a button from `from` (an index in g_manifest->calls), on the holder's thread: every line with its
// label, in the manifest's order (one button for a game function called on several places); the first that fails
// stops the others. A wait line hands the rest to a thread that runs them that much later (the holder's thread, the
// game's calls with it, never waits). `again`: given again by itself, nothing said on screen, and not over a weather the
// story brings (drawn=: given once the game draws one of its own after it).
void runCallsFrom(const xm::ManifestCommand* command, std::size_t from, bool again)
{
    g_holder->run([command, from, again](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (const auto now = again && from == 0 ? drawnNow(ue, pawn) : std::nullopt; now && !g_manifest->drawn->covers(*now))
            return;
        const stops::Lift lift; // a button may need what a switch stops: the next phase while the clock is frozen
        const std::vector<xm::ManifestCommand>& calls = g_manifest->calls;
        for (std::size_t i = from; i < calls.size(); ++i) {
            const xm::ManifestCommand& line = calls[i];
            if (line.label != command->label)
                continue;
            if (line.waits()) {
                std::thread([command, again, next = i + 1, wait = std::chrono::milliseconds(std::stoi(line.function))] {
                    std::this_thread::sleep_for(wait);
                    runCallsFrom(command, next, again);
                }).detach();
                return;
            }
            if (const std::string failed = commands::run(ue, line, nullptr, pawn); !failed.empty()) {
                say("character: " + line.label + ": " + failed);
                if (!again)
                    g_host->notify(xm::trf("Could not do it: {}", xm::tr(line.label.c_str())).c_str());
                return;
            }
        }
        if (!again)
            g_host->notify(xm::tr(command->label.c_str()));
    });
}

void runPicked(void* user, bool again)
{
    runCallsFrom(static_cast<const xm::ManifestCommand*>(user), 0, again);
    readShown(); // after the call, in the holder's order
}

void runCharacterCall(void* user)
{
    runPicked(user, false);
}

// Something the choice row's thread asks of the holder again and again: at most once a second, one request waiting at
// most, the answer coming for the next look. Never freed (the holder answers later).
class SteadyAsk {
public:
    template <typename Read>
    void look(Read read)
    {
        constexpr long long kEveryMs = 1000;
        const long long now = xm::modules::nowMs();
        if (now < next_ || asked_.exchange(true))
            return;
        next_ = now + kEveryMs;
        g_holder->run([this, read](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            read(ue, pawn);
            asked_ = false;
        });
    }

private:
    std::atomic<bool> asked_ = false;
    long long next_ = 0; // the asking thread only
};

// The world the player is in, as the holder last saw it: its character, by address and name (a new one may take the
// address of the last).
std::uint64_t worldNow()
{
    static std::atomic<std::uint64_t> world = 0;
    static SteadyAsk ask;
    ask.look([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        world = std::hash<std::string>{}(std::format("{:X} {}", pawn, ue.nameOf(pawn)));
    });
    return world;
}

// Whether the game has drawn another weather than the option's (its command's last argument), as the holder last read it
// (the manifest's drawn=), each reading answered once. A number out of the range is not a
// weather to undo (a storm the story brings).
bool drawnAnother(void* user)
{
    constexpr int kNothing = -1;
    static std::atomic<int> drawn = kNothing;
    static SteadyAsk ask;
    ask.look([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (const auto value = drawnNow(ue, pawn); value && g_manifest->drawn->covers(*value))
            drawn = *value;
    });
    const int value = drawn.exchange(kNothing);
    const std::vector<std::string>& args = static_cast<const xm::ManifestCommand*>(user)->args;
    return value != kNothing && !args.empty() && args.back() != std::to_string(value);
}

// The module's own switches, by label: one greyed out by an unavailable line is also turned off.
std::unordered_map<std::string, bool*> g_switchesByLabel;
// A value's or an effect's label -> the text of the switch that holds it (several labels may share one).
std::unordered_map<std::string, std::string> g_switchTextOf;
// Switches without a row of their own, and the switch they follow: values grouped under one text ("Super damage").
std::vector<std::pair<bool*, bool*>> g_followers;

// Scale lines' switches, and the factor each follows: on while it is off ×1 (at ×1 the game keeps its own number).
struct Scaled {
    float* factor; // its choice's (factor_rows)
    bool* follower;
    float step; // the range's: how far off 1 counts as off it (xm::offOne)
};
std::vector<Scaled> g_scaled;
// A regen's choice of rates: its switch on while a rate is chosen (not Off).
struct Rated {
    float* percent; // its choice's (factor_rows::addRates): 0 when Off
    bool* follower;
};
std::vector<Rated> g_rated;

// Keeps each grouped switch as its row's switch, and each scale's as its factor says, ten times a second, on a thread
// of its own.
void followSwitches()
{
    if (g_followers.empty() && g_scaled.empty() && g_rated.empty())
        return;
    std::thread([] {
        for (;; Sleep(100)) {
            for (const auto& [leader, follower] : g_followers)
                std::atomic_ref(*follower).store(std::atomic_ref(*leader).load());
            for (const auto& [factor, follower, step] : g_scaled)
                std::atomic_ref(*follower).store(xm::offOne(std::atomic_ref(*factor).load(), step));
            for (const auto& [percent, follower] : g_rated)
                std::atomic_ref(*follower).store(std::atomic_ref(*percent).load() > 0.0f);
        }
    }).detach();
}

std::atomic<bool> g_worldPlayed{false}; // the world shown stays and is not the title's (watchWorld): the overlay waits for it

// The world the engine's game viewport shows, read from memory once a second on a thread of its own (no game function
// called, the holder left alone: Reader::viewportWorld): told to calls::worldSettled, so that a load is seen when it
// happens and not at the next blocking load's ask; and, with a title world ("MainMenu"), the title screen told to the
// menu for its logo.
void watchWorld(std::string titleWorld)
{
    std::thread([titleWorld = std::move(titleWorld)] {
        constexpr DWORD kLookEveryMs = 1000;
        constexpr DWORD kNoTableYetMs = 5000; // the object table not made yet: looked for again after this
        std::optional<xm::unreal::Reader> ue;
        xm::modules::TitleState title;
        for (;; Sleep(kLookEveryMs)) {
            if (!ue && !(ue = xm::unreal::attach(readGame, objects::loadedAt()))) {
                Sleep(kNoTableYetMs);
                continue;
            }
            const bool settled = calls::worldSettled(*ue);
            const std::uintptr_t world = ue->viewportWorld();
            if (world && !titleWorld.empty()) // none yet: nothing said
                title.tell(g_host, ue->nameOf(world) == titleWorld);
            g_worldPlayed = settled && !xm::modules::g_titleShown;
        }
    }).detach();
}

// The manifest's unavailable lines, checked every second on the holder's thread: greyed out with their reason while true.
void watchConditions()
{
    if (!g_manifest || g_manifest->conditions.empty())
        return;
    std::thread([] {
        std::vector<int> greyed(g_manifest->conditions.size(), -1); // unknown, then 0 or 1
        // One check waiting at most: the holder keeps requests during loads, and stops if the game is not Unreal.
        std::atomic<bool> queued = false;
        for (;; Sleep(1000))
            if (!queued.exchange(true))
                g_holder->run([&greyed, &queued](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                for (std::size_t i = 0; i < g_manifest->conditions.size() && objects::settled(*g_host, pawn); ++i) {
                    const xm::ManifestCondition& condition = g_manifest->conditions[i];
                    std::string value;
                    const xm::ManifestCommand probe{condition.label, condition.objectClass, condition.function, {}};
                    if (const std::string failed = commands::run(ue, probe, &value, pawn); !failed.empty()) {
                        if (greyed[i] != 0)
                            say("unavailable " + condition.label + ": " + failed); // logged once, then treated as false
                        value.clear();
                    }
                    const bool now = !value.empty() && value != "0" && value != xm::tr("No") && value != "-";
                    if (static_cast<int>(now) == greyed[i])
                        continue;
                    greyed[i] = now;
                    g_host->unavailable(condition.label.c_str(), now ? condition.reason.c_str() : nullptr);
                    if (const auto found = g_switchesByLabel.find(condition.label); now && found != g_switchesByLabel.end())
                        std::atomic_ref(*found->second).store(false);
                }
                queued = false;
            });
    }).detach();
}

// A show line's value as last read; asks a new read at most once a second (drawn each frame).
void shownValue(void* user, char* buffer, std::size_t size)
{
    static std::atomic<long long> asked = 0;
    if (const long long now = GetTickCount64(); now - asked.load() > 1000) {
        asked = now;
        readShown();
    }
    const std::size_t index = reinterpret_cast<std::uintptr_t>(user);
    const std::lock_guard lock(g_shownLock);
    std::snprintf(buffer, size, "%s", index < g_shown.size() ? g_shown[index].c_str() : "...");
}

// The game's speed, from the World page: the menu changes the choice on its thread, the holder reads it on its own.
float g_speed = xm::modules::kSpeedNormal;
// Free camera and photo mode, from the World page.
bool g_freeCamera = false;
bool g_fly = false;
bool g_freezeWorld = false;
bool g_hideInterface = false;

// What this game version lacks of the inventory, greyed out where the menu shows it.
void reportMissing(const std::vector<std::string>& features)
{
    for (const std::string& feature : features) {
        say("not available in this game version: " + feature);
        if (feature == "Add items") {
            g_host->unavailable("Add items", kMissing); // the page's entry
            g_host->unavailable("Add", kMissing);       // its command, and the inventory's
        } else if (feature == "Gold") {
            g_host->unavailable(g_goldLabel.c_str(), kMissing);
        } else if (feature == "Remove") {
            g_host->unavailable("Remove", kMissing);
        } // "Item pictures": tiles keep their letter, nothing to grey
    }
}

// Nothing to show yet (no game loaded, catalog being read): says so with the menu's spinner. False then.
bool ready(PwPage* page, const char* icon, const std::string& subtitle)
{
    const std::string status = g_inventory->status();
    g_host->decorate(page, icon, status.empty() ? subtitle.c_str() : "");
    if (!status.empty())
        g_host->loading(page, status.c_str());
    return status.empty();
}

// The pictures of the tiles on screen asked first (those of the first tiles as the page opens), then a few rows more:
// `before` is the list its last fill showed, `now` this one. Those still to come are said by a small spinner.
template <class Items>
void askPictures(PwPage* page, const Items& before, const Items& now)
{
    std::vector<std::uintptr_t> definitions;
    for (const std::size_t tile : objects::shownTiles(*g_host, page))
        if (tile < before.size())
            definitions.push_back(before[tile].definition);
    for (std::size_t i = 0, first = definitions.empty() ? std::min(objects::kShownTiles, now.size()) : 0; i < first; ++i)
        definitions.push_back(now[i].definition);
    if (const std::size_t left = g_inventory->wantIcons(definitions, true))
        g_host->loading(page, xm::later("Loading pictures {}/{}", definitions.size() - left, definitions.size()).c_str());
}

// An item's text in the grid: its details, then the game's description, a blank line between.
std::string described(const std::string& details, const std::string& description)
{
    return details.empty() || description.empty() ? details + description : details + "\n\n" + description;
}

void fillCarried(PwPage* page, void*)
{
    const auto before = std::exchange(g_carried, g_inventory->carried());
    if (!ready(page, "inventory", xm::later("Items carried: {}", g_carried.size())))
        return;
    g_inventory->refresh();
    if (!g_inventory->carriedRead()) {
        g_host->decorate(page, "inventory", "");
        g_host->loading(page, "Reading the items carried");
        return;
    }
    // Filed under their catalog category, found by title: the carried list does not say. Their details by definition.
    std::unordered_map<std::string, std::string> categories;
    std::unordered_map<std::uintptr_t, std::string> details;
    std::unordered_set<std::uintptr_t> unique;
    for (const auto& item : g_inventory->catalog()) {
        categories.emplace(item.title, item.category);
        details.emplace(item.definition, item.details);
        if (item.unique)
            unique.insert(item.definition);
    }
    for (const auto& item : g_carried) {
        const auto found = categories.find(item.title);
        // A unique item the game cannot take back: nothing to do with it, it is owned.
        const bool owned = !item.locked && unique.contains(item.definition) && !g_inventory->removable(item);
        g_host->tile(page, item.title.c_str(), found == categories.end() ? xm::tr("Other items") : found->second.c_str(),
                     xm::modules::tileCount(item.count).c_str(), item.locked ? xm::tr("KEPT") : owned ? xm::tr("OWNED") : "", item.locked || owned);
        g_host->image(page, reinterpret_cast<void*>(g_inventory->icon(item.definition)));
        const auto detail = details.find(item.definition);
        g_host->describe(page, described(detail == details.end() ? "" : detail->second, g_inventory->description(item.definition)).c_str());
    }
    askPictures(page, before, g_carried);
}

// More of the items carried: their catalog entry, found by definition (the same object in every model), or by title.
void addCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    const auto catalog = g_inventory->catalog();
    xm::modules::eachPicked(tiles, count, g_carried, [&](const auto& item) {
        auto found = std::ranges::find(catalog, item.definition, &xm::unreal::CatalogItem::definition);
        if (found == catalog.end())
            found = std::ranges::find(catalog, item.title, &xm::unreal::CatalogItem::title);
        if (found != catalog.end() && found->unique)
            g_host->notify(xm::trf("{} is unique: it is owned already", item.title).c_str());
        else if (found != catalog.end())
            g_inventory->add(*found, quantity);
        else
            g_host->notify(xm::trf("{} is not in the catalog: it cannot be added", item.title).c_str());
    });
}

void removeCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    xm::modules::eachPicked(tiles, count, g_carried, [&](const auto& item) { g_inventory->remove(item, quantity); });
}

void fillCatalog(PwPage* page, void*)
{
    const auto before = std::exchange(g_catalog, g_inventory->catalog());
    if (!ready(page, "add", xm::later("Items in the catalog: {}", g_catalog.size())))
        return;
    std::unordered_map<std::string, int> owned, titles;
    std::unordered_set<std::uintptr_t> carried; // by definition: two items may share a title
    for (const auto& item : g_inventory->carried()) {
        owned[item.title] += item.count;
        carried.insert(item.definition);
    }
    for (const auto& item : g_catalog)
        ++titles[item.title];
    for (const auto& item : g_catalog) {
        // Several items can share a title ("Scimitar"): the end of their tag tells them apart.
        const std::string label = titles[item.title] > 1 ? std::format("{} ({})", item.title, item.tag.substr(item.tag.rfind('.') + 1)) : item.title;
        const auto found = owned.find(item.title);
        // A unique item carried already: shown, not added again.
        const bool had = item.unique && carried.contains(item.definition);
        g_host->tile(page, label.c_str(), item.category.c_str(), xm::modules::tileCount(found == owned.end() ? 0 : found->second).c_str(),
                     had ? xm::tr("OWNED") : "", had);
        g_host->image(page, reinterpret_cast<void*>(g_inventory->icon(item.definition)));
        g_host->describe(page, described(item.details, g_inventory->description(item.definition)).c_str());
    }
    askPictures(page, before, g_catalog);
}

void addCatalog(void*, const size_t* tiles, size_t count, int quantity)
{
    xm::modules::eachPicked(tiles, count, g_catalog, [&](const auto& item) { g_inventory->add(item, item.unique ? 1 : quantity); }); // a unique item: one
}

// The World page, in every game whose functions can be called: the game's speed (Unreal's own), positions, and photo
// mode: the world almost stopped (the engine's pause would stop the free camera too), the camera free, the game's
// interface hidden.
void addWorldPage(const PwHost* host, const std::string& exe, int processEventSlot, std::optional<xm::ManifestMarker> marker,
                  bool inputSettingsKeys, bool lettersByPlace, bool enhancedLettersTyped)
{
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    rows::showWorld(world, true); // the values the manifest's world lines name, first
    xm::modules::addSpeedRow(host, world, &g_speed);
    g_switchesByLabel[xm::modules::kMenuPausesLabel] = &xm::modules::g_menuPauses;
    positions::MarkerSet isSet;
    if (marker && !marker->isSetFunction.empty())
        isSet = [check = xm::ManifestCommand{"", marker->isSetClass, marker->isSetFunction, marker->isSetArgs}](
                    const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            std::string result;
            // A bool comes back as the menu shows it.
            return commands::run(ue, check, &result, pawn).empty() && result == xm::tr("Yes");
        };
    positions::add(*host, *g_holder, world, xm::modules::gameFile("teleport", exe), std::move(marker),
                   std::move(isSet));
    rows::showWorld(world, false); // the manifest's world lines: buttons and switches
    host->toggle(world, "Free camera", &g_freeCamera);
    g_switchesByLabel["Free camera"] = &g_freeCamera;
    host->describe(world, "The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, crouch down, sprint faster), Page Up and Down zoom.");
    host->toggle(world, "Freeze the world", &g_freezeWorld);
    g_switchesByLabel["Freeze the world"] = &g_freezeWorld;
    host->describe(world, "Time almost stops; the free camera still moves. For photos.");
    host->toggle(world, "Hide the interface", &g_hideInterface);
    g_switchesByLabel["Hide the interface"] = &g_hideInterface;
    host->describe(world, "The game's own interface, given back as it was when switched off.");
    host->toggle(world, "Fly", &g_fly);
    g_switchesByLabel["Fly"] = &g_fly;
    host->describe(world, xm::modules::freecam::kFlyLine);
    camera::start({&g_freeCamera, &g_hideInterface, &g_fly}, processEventSlot,
                  {[] { return g_host->menuOpen(); }, [](bool hold) { g_host->holdInput(hold); },
                   [](long& dx, long& dy) { g_host->pointerMotion(&dx, &dy); }, host->window(), say,
                   [](const std::string& text) { g_host->notify(text.c_str()); }},
                  inputSettingsKeys, lettersByPlace, enhancedLettersTyped);
    g_holder->holdSpeed([] {
        const bool frozen = std::atomic_ref(g_freezeWorld).load(std::memory_order_relaxed);
        return frozen ? xm::modules::kSpeedPaused : xm::modules::speedWanted(g_host, g_speed);
    });
}

// The picture, on the menu's own page (Pausewand), in every Unreal game. Unreal's own fields, the same everywhere:
// cameras no longer keep their aspect ratio (the black bars), and the vertical view is kept, so a wider screen sees
// more to the sides; watched, as cutscenes make their cameras anew. Then the field of view.
void addPictureRows(const PwHost* host, const std::vector<xm::ManifestSet>& fovs)
{
    PwPage* own = xm::modules::menuPage(host);
    const std::string bars = "Remove black bars";
    sets::add(host,
              {{bars, "CameraComponent", "bConstrainAspectRatio", "false", true},
               {bars, "CameraComponent", "bOverrideAspectRatioAxisConstraint", "true", true}, // UE5
               {bars, "CameraComponent", "AspectRatioAxisConstraint", "0", true},             // AspectRatio_MaintainYFOV
               {bars, "PlayerCameraManager", "bDefaultConstrainAspectRatio", "false", true},
               {bars, "LocalPlayer", "AspectRatioAxisConstraint", "0", true}},
              own);
    host->describe(own, xm::modules::describedOr(bars, "For a wide screen: the picture fills it, in game and in cutscenes; the view widens instead of being cut."));
    fov::start(host, *g_holder, fovs, switchOf(host, own, bars, "")); // the row the lines above made
}

using xm::modules::astrayIn;

// The each lines, without those calling the executable's own code when its address is another build's.
std::vector<xm::ManifestEach> callableEaches(const xm::Manifest& manifest)
{
    std::vector<xm::ManifestEach> lines = manifest.eaches;
    const auto astray = astrayIn(manifest);
    const std::size_t left = std::erase_if(lines, [&](const xm::ManifestEach& line) {
        return line.native() && (astray(line.function) || std::ranges::any_of(line.onArgs, astray) ||
                                 (line.loot && std::ranges::any_of(line.loot->words, astray)));
    });
    if (left)
        say(std::format("{} each lines left out, their code's address in the executable made on another build", left));
    return lines;
}

// Tells whether a hold or choice line's value lies in the executable at an address that does not hold in the build running:
// it would lead to something else.
auto astrayValueIn(const xm::Manifest& manifest)
{
    return [astray = astrayIn(manifest)](const auto& value) {
        return value.inExe() && astray(std::format("{} {}", xm::kInExecutable, value.field)); // as its line writes it
    };
}

// The values that can be held: one with a maximum or a number. A scale's or a chosen rate's points to its factor, one per
// label: 1 (the game's own) or Off at first.
std::vector<xm::ManifestValue> heldValues(const xm::Manifest& manifest)
{
    static std::deque<float> factors; // the values point to them
    std::unordered_map<std::string, float*> factorOf;
    std::vector<xm::ManifestValue> values;
    const auto astray = astrayValueIn(manifest);
    int leftOut = 0;
    for (const xm::ManifestValue& value : manifest.values) {
        if (value.maxField.empty() && !value.constant)
            continue;
        if (astray(value)) {
            ++leftOut;
            continue;
        }
        values.push_back(value);
        if (!value.scale && value.regen.size() <= 1)
            continue;
        const auto [at, made] = factorOf.emplace(value.label, nullptr);
        if (made)
            at->second = &factors.emplace_back(value.scale ? 1.0f : 0.0f);
        values.back().source = at->second;
    }
    if (leftOut)
        say(std::format("{} hold lines left out, their addresses in the executable made on another build", leftOut));
    return values;
}

// The manifest's show and call lines, on the player's page.
void addCharacterLines(const PwHost* host, PwPage* page, const xm::Manifest& manifest)
{
    // The character's values and the game functions the manifest names: on this page too.
    if (manifest.processEventSlot >= 0 && (!manifest.shows.empty() || !manifest.calls.empty() || !manifest.conditions.empty())) {
        g_manifest = &manifest;
        for (std::size_t i = 0; i < g_manifest->shows.size(); ++i)
            host->info(page, g_manifest->shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
        std::unordered_set<std::string> buttons; // call lines with the same label: one button
        for (const xm::ManifestCommand& call : g_manifest->calls) {
            if (!buttons.insert(call.label).second)
                continue;
            host->action(page, call.label.c_str(), runCharacterCall, const_cast<xm::ManifestCommand*>(&call));
            host->describe(page, xm::modules::describedOr(call.label, xm::modules::kThroughFunction));
        }
    }
}

void addGoldRow(const PwHost* host, PwPage* page, const xm::Manifest& manifest)
{
    // Gold, through the inventory made in addInventory (before the menu can be opened): an amount, 1,000 at first, added
    // at each Enter; one typed instead is kept, in the player's files, for the next times. A negative one takes gold
    // away, when the game's function allows it.
    if (manifest.inventory && manifest.processEventSlot >= 0 && !manifest.inventory->gold.function.empty()) {
        g_goldLabel = xm::syntax::goldLabel(manifest.currency);
        xm::modules::addAmountRow(host, page, g_goldLabel.c_str(), xm::modules::gameFile("gold", manifest.exe), xm::modules::kFirstAmount,
                                  xm::syntax::goldHelp(manifest.currency), [](int count) { g_inventory->addGold(count); });
    }
}

// The switches the character lacks, greyed out; one found again after a load is given back.
void greyOutMissing(const std::vector<std::string>& labels)
{
    static std::vector<std::string> greyed;
    for (const std::string& switchLabel : greyed)
        g_host->unavailable(switchLabel.c_str(), nullptr);
    greyed.clear();
    for (const std::string& label : labels) {
        const auto text = g_switchTextOf.find(label); // as the switches are named
        greyed.push_back(text != g_switchTextOf.end() ? text->second : "Infinite " + label);
        say("not available in this game version: " + greyed.back());
        g_host->unavailable(greyed.back().c_str(), kMissing);
    }
}

// What +saved scales wrote in the fields the game saves, kept from one session to the next: a number a line, its row, the
// field's own and ours.
void rememberWritten(const PwHost* host)
{
    static const char* const kWrittenFile = "written.txt";
    std::vector<xm::unreal::Written> written;
    for (const std::string& line : xm::modules::storedLines(host, kWrittenFile)) {
        const std::vector<std::string> fields = xm::partsOf(line, '\t');
        if (fields.size() != 3)
            continue;
        const auto number = [](const std::string& text, float& out) {
            const auto [end, failed] = std::from_chars(text.data(), text.data() + text.size(), out);
            return failed == std::errc{} && end == text.data() + text.size() && std::isfinite(out);
        };
        xm::unreal::Written each{.label = fields[0]};
        if (number(fields[1], each.own) && number(fields[2], each.held))
            written.push_back(std::move(each));
    }
    g_holder->remember(std::move(written), [host](const std::vector<xm::unreal::Written>& now) {
        std::string text;
        for (const auto& [label, own, held] : now)
            text += std::format("{}\t{}\t{}\n", label, own, held);
        host->fileWrite(kWrittenFile, text.data(), text.size());
    });
}

// The Player page: a switch per value or effect the holder keeps, then the character's values and the game functions the
// manifest names (show and call lines). Switches the character lacks are greyed out, and given back once found.
PwPage* addPlayerPage(const PwHost* host, const xm::Manifest& manifest)
{
    const std::vector<xm::ManifestValue> values = heldValues(manifest);
    const auto effects = manifest.processEventSlot >= 0 ? manifest.effects : std::vector<xm::ManifestEffect>{};
    const auto switches = g_holder->replace(values, effects, manifest.processEventSlot);

    PwPage* page = xm::modules::playerPage(host, manifest.game, manifest.sections);
    // From the top: what the character has (show lines), what can be done once (call lines, gold), then the switches.
    addCharacterLines(host, page, manifest);
    addGoldRow(host, page, manifest);
    std::unordered_map<std::string, bool*> shown; // a switch's text -> the switch its row drives
    std::unordered_set<const float*> factorShown;
    for (std::size_t i = 0; i < switches.size(); ++i) {
        const bool value = i < values.size();
        if (value && values[i].scale) { // a factor's row, once per label; its switch follows it
            float* factor = const_cast<float*>(values[i].source);
            const xm::ManifestValue::Scale& scale = *values[i].scale;
            g_scaled.push_back({factor, switches[i], static_cast<float>(scale.step)});
            g_switchTextOf[values[i].label] = values[i].label; // a field missing: its factor's row is greyed out
            if (!factorShown.insert(factor).second)
                continue;
            if (scale.slider)
                factor_rows::addSlider(host, page, values[i].label, factor, scale.lowest, scale.highest, scale.step);
            else
                factor_rows::add(host, page, values[i].label, factor,
                                 scale.factors.empty() ? xm::modules::rangeFactors(scale.lowest, scale.highest, scale.step) : scale.factors);
            continue;
        }
        if (value && values[i].regen.size() > 1) { // a choice of rates, once per label; its switch follows it
            float* percent = const_cast<float*>(values[i].source);
            g_rated.push_back({percent, switches[i]});
            g_switchTextOf[values[i].label] = values[i].label;
            if (factorShown.insert(percent).second)
                factor_rows::addRates(host, page, values[i].label, percent, values[i].regen);
            continue;
        }
        const std::string& label = value ? values[i].label : effects[i - values.size()].label;
        // In English: the menu translates the phrase when it knows it ("Infinite Health": "Santé infinie"), and keeps the
        // player's choice under this name whatever the language.
        const std::string text = value ? values[i].switchText() : effects[i - values.size()].switchText();
        g_switchTextOf[label] = text;
        // Lines with the same text share the first one's row: their switches follow it.
        if (const auto first = shown.find(text); first != shown.end()) {
            g_followers.emplace_back(first->second, switches[i]);
            continue;
        }
        shown.emplace(text, switches[i]);
        host->toggle(page, text.c_str(), switches[i]);
        g_switchesByLabel[text] = switches[i]; // an unavailable line greys it out and turns it off
        const bool whole = value ? values[i].whole : effects[i - values.size()].whole;
        if (const char* described = xm::modules::describedOr(text, ""); *described)
            host->describe(page, described);
        else
            host->describe(page, (whole ? std::string(xm::modules::kGameKeepsLine)
                                  : value ? xm::later("Keeps {} at its maximum.", label)
                                          : xm::later("Removes {} as soon as it comes back.", label))
                                     .c_str());
    }
    followSwitches();
    g_holder->onMissing(greyOutMissing);
    return page;
}

// The game's version as it shows it: the project's version (GeneralProjectSettings.ProjectVersion, "1.2.0"), read once
// through the holder, for the menu's bottom right corner. Nothing when the project gives none.
void tellGameVersion(const PwHost* host)
{
    if (!PW_HAS(host, gameVersion))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t) {
        const std::uintptr_t settings = ue.defaultObject("GeneralProjectSettings");
        const std::int32_t at = settings ? ue.offsetOf(ue.classOf(settings), "ProjectVersion") : -1;
        std::uint8_t text[objects::kFStringBytes] = {};
        constexpr std::int32_t kLongest = 63;
        const std::string version = at >= 0 && g_host->read(settings + static_cast<std::uintptr_t>(at), text, sizeof(text))
                                        ? objects::stringOf(*g_host, text, kLongest)
                                        : std::string{};
        if (!version.empty()) {
            g_host->gameVersion(version.c_str());
            say("game version " + version);
        }
    });
}

// The last word with a digit of a text the game shows ("Some Game - 1.08": "1.08", "(v1.08)": "v1.08"); "" without
// one (a widget's placeholder, "Text Block", before the game fills it).
std::string versionIn(const std::string& shown)
{
    std::string last;
    std::istringstream words(shown);
    for (std::string word; words >> word;)
        if (std::ranges::any_of(word, [](char c) { return c >= '0' && c <= '9'; }))
            last = word;
    const auto edge = [](char c) { return !std::isalnum(static_cast<unsigned char>(c)); };
    while (!last.empty() && edge(last.back()))
        last.pop_back();
    while (!last.empty() && edge(last.front()))
        last.erase(0, 1);
    return last;
}

// The text of an object's FText or FString field, declared in its class `structure` or a parent; "" for another type.
std::string textField(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t structure, const std::string& name)
{
    const std::optional<xm::unreal::Field> found = objects::fieldOf(ue, structure, name);
    if (!found)
        return {};
    const std::uintptr_t address = object + static_cast<std::uintptr_t>(found->offset);
    if (found->type == "TextProperty")
        return objects::textOf(ue, *g_host, address);
    std::uint8_t text[objects::kFStringBytes] = {};
    if (found->type == "StrProperty" && g_host->read(address, text, sizeof(text)))
        return objects::stringOf(*g_host, text, 255);
    return {};
}

// The version a manifest's version line points at (a text of the game's main menu, made a moment after the game
// starts): looked for every kLookMs for kLookingMs, then told in place of the project's.
void tellShownVersion(const PwHost* host, const std::pair<std::string, std::string>& where)
{
    constexpr DWORD kLookMs = 3000;       // between two looks: a walk of the whole object table each
    constexpr DWORD kLookingMs = 120000;  // then given up: a game whose menu never shows it keeps the project's
    if (!PW_HAS(host, gameVersion))
        return;
    const std::size_t colon = where.first.find(':');
    const std::string objectClass = where.first.substr(0, colon);
    const std::string objectName = colon == std::string::npos ? std::string{} : where.first.substr(colon + 1);
    std::thread([objectClass, objectName, field = where.second] {
        auto told = std::make_shared<std::atomic<bool>>(false);
        auto waiting = std::make_shared<std::atomic<bool>>(false); // a look queued, not run yet (no character): not another
        for (DWORD waited = 0; waited < kLookingMs && !*told; waited += kLookMs) {
            Sleep(kLookMs);
            if (waiting->exchange(true))
                continue;
            g_holder->run([=](const xm::unreal::Reader& ue, std::uintptr_t) {
                ue.firstOfClass(objectClass, [&](std::uintptr_t object) {
                    // Not a default object, nor a widget blueprint's template (its widget tree's outer: the class).
                    if (*told || objects::isDefault(ue, object) || (!objectName.empty() && ue.nameOf(object) != objectName) ||
                        ue.isClass(ue.outerOf(ue.outerOf(object))))
                        return false;
                    const std::string shown = textField(ue, object, ue.classOf(object), field);
                    const std::string version = versionIn(shown);
                    if (version.empty())
                        return false;
                    g_host->gameVersion(version.c_str());
                    say(std::format("game version {} (shown: {})", version, shown));
                    *told = true;
                    return true;
                });
                *waiting = false;
            });
        }
    }).detach();
}

// The inventory pages (items carried, items to add), when the manifest has an inventory and game functions can be
// called. The gold action on the Player page uses it.
void addInventory(const PwHost* host, const xm::Manifest& manifest)
{
    if (manifest.inventory && manifest.processEventSlot < 0)
        say("inventory ignored: the manifest gives no processevent slot");
    if (manifest.inventory && manifest.processEventSlot >= 0) {
        g_inventory = new xm::unreal::Inventory(
            gameAccess(), [](const std::string& text) { g_host->notify(text.c_str()); },
            [&] {
                xm::ManifestInventory inventory = *manifest.inventory;
                inventory.currency = manifest.currency;
                return inventory;
            }(),
            manifest.processEventSlot);
        // A game that cannot take an item back (a listed catalog without a remove line): no Remove button.
        if (manifest.inventory->counts())
            xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, addCarried,
                                 manifest.inventory->takesBack() ? removeCarried : nullptr);
        xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, addCatalog);
        g_inventory->onMissing(reportMissing);
        g_inventory->onIcon([](std::uintptr_t texture) { g_host->keep(reinterpret_cast<void*>(texture)); });
        // The titles and descriptions read last time: the catalog is ready in a moment rather than half a minute.
        if (PW_HAS(g_host, fileWrite)) {
            static constexpr const char* kCache = "cache/inventory.txt";
            const std::optional<std::string> saved = xm::modules::stored(g_host, kCache);
            g_inventory->useCache(saved.value_or(""), [hadCache = saved.has_value()](const std::string& text) {
                // Cleared by the player since (the Pausewand page): the texts taken from it are not written back.
                if (!hadCache || xm::modules::stored(g_host, kCache))
                    g_host->fileWrite(kCache, text.data(), text.size());
            });
        }
        g_inventory->start();
    }
}

// The game's build compared with the manifest's. The one it was made on: whether its line names the public version, given
// to the menu. Another one (a game updated since), unless all it names in the executable was found there: said once,
// nothing turned off; what no longer works is greyed out as it is found missing.
bool tellBuild(const PwHost* host, const xm::Manifest& manifest)
{
    if (manifest.build.empty())
        return false;
    const std::string build = xm::exeBuild(xm::modules::executablePath());
    if (build != manifest.build || !manifest.lost.empty()) {
        if (build != manifest.build) // else said already, as it was read for this build
            say(std::format("game updated since its manifest: made on build {}, running {}", manifest.build, build));
        host->notify(xm::tr("This game was updated since its menu was made: what no longer works is greyed out"));
        return false;
    }
    if (manifest.buildVersion.empty() || !PW_HAS(host, gameVersion))
        return false;
    host->gameVersion(manifest.buildVersion.c_str());
    return true;
}

// The manifest's mark lines; when its address is another build's, a title read through a table of the executable is left out,
// and what is held no longer asked: the point is still marked, by its line's label. A line choosing by a name read there
// is left out whole: a later line marks what it would have.
std::vector<xm::ManifestDetect> detectsOf(const xm::Manifest& manifest)
{
    std::vector<xm::ManifestDetect> detects = manifest.detects;
    const auto unreadable = [astray = astrayIn(manifest)](const std::string& path) { return xm::numberedText(path) && astray(path); };
    for (xm::ManifestDetect& line : detects)
        if (unreadable(line.titlePath)) {
            line.titlePath.clear();
            line.held = false;
        }
    std::erase_if(detects, [&](const xm::ManifestDetect& line) {
        return std::ranges::any_of(line.conditions, [&](const auto& condition) { return unreadable(condition.path); });
    });
    return detects;
}

// The manifest's choice lines, without the rows that have one in the executable whose address is another build's: it
// would lead to something else, and a row is never set in part.
std::vector<xm::ManifestChoice> choicesOf(const xm::Manifest& manifest)
{
    std::vector<xm::ManifestChoice> choices = manifest.choices;
    const auto astray = astrayValueIn(manifest);
    std::set<std::string> rows; // left out whole
    for (const xm::ManifestChoice& choice : choices)
        if (astray(choice.set))
            rows.insert(choice.set.label);
    if (const std::size_t left = std::erase_if(choices, [&](const xm::ManifestChoice& choice) { return rows.contains(choice.set.label); }))
        say(std::format("{} choice lines left out, their rows' addresses in the executable made on another build", left));
    return choices;
}

// The hostiles line's native function; none when its address is another build's: it would call something else.
std::optional<xm::ManifestAttitude> attitudeOf(const xm::Manifest& manifest)
{
    if (!manifest.attitude || (xm::modules::onItsBuild(manifest) && !std::ranges::contains(manifest.lost, manifest.attitude->function)))
        return manifest.attitude;
    say("the hostiles line left out, its function's address made on another build");
    return std::nullopt;
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    const xm::Manifest* manifest = xm::modules::startModule(host, "", xm::modules::parseForThisBuild, xm::modules::anyManifest);
    if (!manifest)
        return false;
    calls::setWarn(say); // before the detour runs: a game call that does not come back is said in the log
    if (manifest->engine != "unreal5" && manifest->engine != "unreal4") { // the same reader works on 4.27 (seen in an RPG)
        say("manifest engine " + manifest->engine + " not handled by this module");
        return false;
    }
    if (manifest->processEventSlot < 0 && !manifest->effects.empty())
        say("effects ignored: the manifest gives no processevent slot");
    const bool versionGiven = tellBuild(host, *manifest); // a gameversion line, the version the game shows, still wins

    xm::unreal::Access access = gameAccess();
    access.loadClass = [](const xm::unreal::Reader& ue, const std::string& path) { return objects::loadAsset(ue, *g_host, path, true); };
    g_holder = new xm::unreal::Holder(std::move(access));
    rememberWritten(host);
    commands::start(*g_holder);
    const PwHost* gathering = rows::recorder(host); // the Player page's rows, shown in order below
    rows::picks(manifest->picks, runPicked, worldNow, manifest->drawn ? drawnAnother : nullptr);
    PwPage* page = addPlayerPage(gathering, *manifest);
    if (manifest->enemies)
        enemies::start(gathering, *g_holder, *manifest->enemies, manifest->hostiles,
                       {commands::objectOf, commands::argumentOf}, page);
    if (manifest->processEventSlot >= 0) {
        eaches::start(gathering, *g_holder, callableEaches(*manifest), commands::objectOf, page);
        sets::add(gathering, manifest->sets, page);
        sets::addChoices(gathering, choicesOf(*manifest), manifest->refreshes, page);
        weights::start(gathering, *g_holder, manifest->weights, commands::objectOf, page);
        tables::start(gathering, *g_holder, manifest->tableScales, page);
        literals::start(gathering, *g_holder, manifest->literals, page);
        stops::start(gathering, *g_holder, manifest->stops, page);
        blocks::start(gathering, *g_holder, manifest->blocks, page);
    }
    rows::show(page, manifest->order, manifest->world);
    if (manifest->artwork && manifest->processEventSlot >= 0)
        artwork::start(host, *g_holder, *manifest->artwork);
    if (manifest->processEventSlot >= 0) {
        addWorldPage(host, manifest->exe, manifest->processEventSlot, manifest->marker, manifest->moveKeysFromInputSettings,
                     manifest->moveKeysByPlace, manifest->moveKeysTyped);
        xm::modules::giveSections(host, host->page(host->root, "World"), manifest->sections);
        addPictureRows(host, manifest->fovs);
        if (manifest->eyes)
            firstperson::start(host, *g_holder, *manifest->eyes);
        sets::start(*g_holder); // the manifest's set lines and the picture's
        if (manifest->pinSpeed)
            g_holder->pinSpeed();
        // One list for both: the map takes a thing's line by its index in the overlay's.
        const std::vector<xm::ManifestDetect> detects = detectsOf(*manifest);
        unrealoverlay::start(host, *g_holder, detects, // its page after the World page
                       {.calls = {commands::objectOf, commands::argumentOf},
                        .catalog = [] { return g_inventory ? g_inventory->catalog() : std::vector<xm::unreal::CatalogItem>{}; },
                        // The game's list, read by the enemies module (an enemies line); without that line the test
                        // marks no one, rather than every character passing the line's conditions.
                        .hostile = manifest->hostiles ? unrealoverlay::Hostile(enemies::hostileTest) : unrealoverlay::Hostile{},
                        .attitude = attitudeOf(*manifest),
                        .marker = manifest->marker ? unrealoverlay::Marker(positions::markerPlace) : unrealoverlay::Marker{},
                        .missing = manifest->recipes && manifest->inventory ? unrealoverlay::Missing(missingIngredients) : unrealoverlay::Missing{},
                        .playing = [] { return g_worldPlayed.load(); },
                        .hideWithCursor = manifest->overlayHidesWithCursor,
                        .hideWhile = manifest->overlayHidesWhile,
                        .minimap = !manifest->worldMaps.empty()});
        worldmap::start(host, host->root, *g_holder, manifest->worldMaps, detects, // a tab of its own, below the Overlay's
                        [](std::uintptr_t definition) -> void* {
                            const std::uintptr_t icon = g_inventory ? g_inventory->icon(definition) : 0;
                            if (g_inventory && !icon)
                                g_inventory->wantIcons({definition}, false); // drawn now: loaded next
                            return reinterpret_cast<void*>(icon);
                        });
    }
    xm::modules::addStartPatches(host, manifest->startPatches);
    g_holder->start();
    watchConditions();
    watchWorld(manifest->titleWorld);
    if (manifest->processEventSlot >= 0) { // the holder runs requests only where game functions can be called
        if (!versionGiven)
            tellGameVersion(host);
        if (manifest->gameVersion) // the version the game shows, when it shows one, over the build line's
            tellShownVersion(host, *manifest->gameVersion);
    }

    addInventory(host, *manifest);
    if (manifest->processEventSlot >= 0)
        autoloot::add(host, callableEaches(*manifest), manifest->inventory, g_inventory, eaches::lootAround);
    // After the inventory pages: the Summon page last.
    if (!manifest->summons.empty() && manifest->processEventSlot < 0)
        say("summon lines ignored: the manifest gives no processevent slot");
    if (manifest->processEventSlot >= 0 && manifest->summoner && !manifest->summons.empty())
        summons::start(host, *g_holder, *manifest->summoner, manifest->unsummon, manifest->summons,
                       {{commands::objectOf, commands::argumentOf}, manifest->enemies ? summons::Kill(enemies::kill) : summons::Kill{},
                        manifest->enemies ? summons::Dead(enemies::dead) : summons::Dead{},
                        manifest->enemies && manifest->enemies->killOnce && !manifest->enemies->kill.empty()},
                       {manifest->summonTable, manifest->inventory ? manifest->inventory->iconPath : std::vector<std::int32_t>{}});
    return true;
}
