// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for games read through their memory (memory/manifest): values found from the executable's own
// code by signatures, then followed through pointers. The counterpart of the other engines' modules, for an engine
// with no names to read.

#include "core/detour.hpp"
#include "core/guarded.hpp"
#include "core/i18n.hpp"
#include "core/read_number.hpp"
#include "core/utf16_text.hpp"
#include "memory/manifest.hpp"
#include "memory/texts.hpp"
#include "../common/item_details.hpp"
#include "../common/executable_path.hpp"
#include "../common/grid_refresh.hpp"
#include "../common/page_rows.hpp"
#include "../common/pictures.hpp"
#include "../common/steam_addon.hpp"
#include "packed.hpp"
#include "cry/pak.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstring>
#include <format>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "catalog.hpp"
#include "game.hpp"
#include "world_map.hpp"

namespace catalog {
namespace {

using namespace game;
std::function<bool()> g_saveLoaded; // set once by addPages

// ---- Add items (messages, params, items and give lines): a catalog read from the game's own tables (its params) and
// texts (its FMG files) in memory, in the language it runs in, by the worker; items given by calling its function.

struct Item {
    std::string title, group, description;
    std::string weight, value; // weight= and value= as shown ("" without), labelled when shown: the menu's language
    std::optional<std::uint32_t> icon; // its picture's number in the game's icons (icon=), none without
    std::uint32_t id = 0; // the group's kind plus the row's id
    std::uint64_t row = 0;     // its row's id
    std::uintptr_t data = 0;   // its row's data (the game's tables stay where they are once loaded)
};
using Catalog = std::shared_ptr<const std::vector<Item>>;
using Names = std::shared_ptr<const std::unordered_map<std::uint32_t, Item>>; // every named row by item id, its group
                                                                               // its items line's if one keeps it
std::mutex g_itemsLock;
Catalog g_catalog;          // once read (under g_itemsLock)
Names g_names;              // read with it (under g_itemsLock)
Catalog g_catalogShown;     // what the page shows, in tile order (the render thread)
constexpr auto kCatalogRetry = std::chrono::seconds(5);



// Why the catalog is not read yet, said once each.
void sayCatalogWaits(const std::string& why)
{
    static std::set<std::string> said;
    if (said.insert(why).second)
        say("catalog not read yet: " + why);
}

// The game's texts by category (the messages line's table), each read once, for one reading of the catalog.
class GameTexts {
public:
    explicit GameTexts(std::uintptr_t table) : table_(table) {}

    const Texts& category(int n)
    {
        if (!read_.contains(n)) {
            const auto fmg = readPointer(table_ + static_cast<std::uintptr_t>(n) * sizeof(std::uintptr_t));
            read_[n] = fmg && *fmg ? readTexts(*fmg) : Texts{};
        }
        return read_[n];
    }

    // The text of `id` in the first of these categories naming it; null when none does.
    const std::u16string* named(const std::vector<int>& from, std::uint64_t id)
    {
        for (const int n : from) {
            const Texts& texts = category(n);
            if (const auto found = texts.find(static_cast<std::int32_t>(id)); found != texts.end() && !xm::memory::unnamed(found->second))
                return &found->second;
        }
        return nullptr;
    }

private:
    std::uintptr_t table_;
    std::map<int, Texts> read_;
};

// A row's field as shown beside a tile (a weight with one decimal, a whole number else); "" without the field, unread
// or a negative int.
std::string fieldText(std::uintptr_t data, const std::optional<xm::memory::TableField>& field)
{
    using Width = xm::memory::TableField::Width;
    if (!field)
        return {};
    // A whole number read there; "" unread or below 0 (none: an item not sold).
    const auto whole = [&]<typename Number>() {
        const auto value = readAs<Number>(data + field->at);
        return value && *value >= 0 ? std::format("{}", *value) : std::string{};
    };
    switch (field->width) {
    case Width::Float: {
        const auto value = readAs<float>(data + field->at);
        return value ? std::format("{:.1f}", *value) : std::string{};
    }
    case Width::Int:
        return whole.operator()<std::int32_t>();
    case Width::U16:
        return whole.operator()<std::uint16_t>();
    default:
        return whole.operator()<std::uint8_t>();
    }
}

// A group's items among its table's rows: named, kept by its filters, a name once, none of `missing` (an add-on the player
// does not have; null: none). Every named row also goes to `names` (the Inventory page's), its group the first items line
// keeping it.
void addGroup(const xm::memory::ItemGroup& group, const ParamRows& rows, GameTexts& texts, const xm::memory::Manifest::AddOn* missing,
              std::vector<Item>& items, std::unordered_map<std::uint32_t, Item>& names)
{
    std::set<std::u16string> seen; // a name twice in a group: one tile
    for (const auto& [id, data] : rows) {
        const std::u16string* name = texts.named(group.names, id);
        if (!name)
            continue;
        Item item{.title = xm::narrowed(*name), .id = group.kind + static_cast<std::uint32_t>(id), .row = id, .data = data};
        if (group.icon)
            if (const auto icon = readAs<std::uint16_t>(data + *group.icon))
                item.icon = *icon;
        if (const std::u16string* caption = texts.named(group.captions, id))
            item.description = xm::narrowed(*caption);
        item.weight = fieldText(data, group.weight);
        item.value = fieldText(data, group.value);
        Item& known = names.try_emplace(item.id, item).first->second;
        // Filtered first: a row the filters leave out must not hide a kept one of the same name.
        if (!holds(group.filters, id, data))
            continue;
        if (known.group.empty())
            known.group = group.group; // a leveled one too: carried, it shows on the Inventory page
        if (missing && missing->has(item.id, item.icon))
            continue;
        if ((group.noLevels && xm::memory::leveled(*name)) || !seen.insert(*name).second)
            continue;
        item.group = group.group;
        items.push_back(std::move(item));
    }
}

// The catalog from the game's tables and texts; none while they are not there yet (why said once).
std::optional<std::pair<std::vector<Item>, std::unordered_map<std::uint32_t, Item>>> readCatalog()
{
    const xm::memory::Manifest& manifest = *g_manifest;
    const auto where = addressOf(*manifest.messages);
    const auto table = where ? readPointer(*where) : std::nullopt;
    const auto params = addressOf(*manifest.params);
    if (!table || !*table || !params) {
        sayCatalogWaits(!params ? "the params line's place is not there" : "the messages line's place is not there");
        return std::nullopt;
    }
    GameTexts texts(*table);
    const bool hasAddOn = manifest.addOn && xm::modules::steamAddOnInstalled(manifest.addOn->app);
    const xm::memory::Manifest::AddOn* missing = manifest.addOn && !hasAddOn ? &*manifest.addOn : nullptr;
    std::vector<Item> items;
    std::unordered_map<std::uint32_t, Item> names;
    for (const xm::memory::ItemGroup& group : manifest.items) {
        const auto rows = tableRows(*params, group.table);
        if (!rows) {
            sayCatalogWaits("no table " + group.table + " among the params");
            return std::nullopt; // the tables not loaded yet
        }
        if (texts.category(group.names.front()).empty()) {
            sayCatalogWaits(std::format("no texts in category {}", group.names.front()));
            return std::nullopt;
        }
        addGroup(group, *rows, texts, missing, items, names);
    }
    if (manifest.addOn)
        say(std::format("the add-on {} {}", manifest.addOn->app, hasAddOn ? "is installed: its items offered" : "is not there: its items left out"));
    return std::pair{std::move(items), std::move(names)};
}

void readPictures(Catalog catalog, Names names); // the items' pictures, below: started once the catalog is read

void readCatalogLater()
{
    static std::chrono::steady_clock::time_point next;
    if (!g_manifest->catalog() || std::chrono::steady_clock::now() < next)
        return;
    {
        std::lock_guard lock(g_itemsLock);
        if (g_catalog)
            return;
    }
    next = std::chrono::steady_clock::now() + kCatalogRetry;
    if (auto read = readCatalog()) {
        say(std::format("catalog: {} items ({} named in all)", read->first.size(), read->second.size()));
        std::lock_guard lock(g_itemsLock);
        g_catalog = std::make_shared<const std::vector<Item>>(std::move(read->first));
        g_names = std::make_shared<const std::unordered_map<std::uint32_t, Item>>(std::move(read->second));
        if (g_manifest->pictures)
            std::thread(readPictures, g_catalog, g_names).detach(); // long: thousands of textures
    }
}

// ---- The items' pictures (archives and pictures lines): read from the game's own archives on a thread of their
// own, once the catalog is read, each its texture made small; handed to the menu as tiles show them.

xm::modules::pictures::Store g_pictures;

// An icon's picture's key in the store and the menu.
std::string iconKey(std::uint32_t icon)
{
    return std::format("icon{}", icon);
}

// An item's picture's key, "" without one.
std::string pictureKey(const Item& item)
{
    return item.icon ? iconKey(*item.icon) : std::string();
}
constexpr int kPictureSize = 128; // pixels each way: thousands of them held

using Contained = std::unordered_map<std::string, const xm::memory::archives::ContainedFile*>; // by name, no folder

// A container's files by their names less any folder.
Contained byFileName(const std::vector<xm::memory::archives::ContainedFile>& files)
{
    Contained byName;
    for (const auto& file : files)
        byName[file.name.substr(file.name.find_last_of("\\/") + 1)] = &file;
    return byName;
}

// Icon `icon`'s picture from the container the pictures line names: its compressed texture unpacked, decoded and made
// small; empty with `error` when it cannot be.
std::vector<std::uint8_t> decodeIcon(const xm::memory::packed::Archives& archives, const std::filesystem::path& folder,
                                     const Contained& byName, std::uint32_t icon, int& width, int& height, std::string& error)
{
    const xm::memory::Manifest::Pictures& line = *g_manifest->pictures;
    const auto found = byName.find(xm::memory::pictureName(line.name, icon));
    if (found == byName.end()) {
        error = "not in " + line.index;
        return {};
    }
    std::vector<std::uint8_t> rgba =
        xm::memory::packed::pixels(folder, archives.readPart(line.data, found->second->offset, found->second->size), width, height, error);
    xm::modules::pictures::shrink(rgba, width, height, kPictureSize);
    return rgba;
}

// The decoded picture of each icon the catalog uses, and those of the foes pictures lines (items the catalog may leave
// out), from the container the pictures line names.
void readPictures(Catalog catalog, Names names)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // the game's frames first
    const xm::memory::Manifest::Pictures& line = *g_manifest->pictures;
    const std::filesystem::path folder = xm::modules::executablePath().parent_path();
    xm::memory::packed::Archives archives;
    if (const std::string failed = archives.open(folder, g_manifest->archives, g_manifest->addOnArchive); !failed.empty()) {
        say("pictures: " + failed);
        return;
    }
    const auto index = archives.read(line.index);
    const auto contained = index ? xm::memory::archives::containedFiles(*index) : std::nullopt;
    if (!contained) {
        say("pictures: " + line.index + " not read");
        return;
    }
    const Contained byName = byFileName(*contained);
    std::set<std::uint32_t> icons;
    for (const Item& item : *catalog)
        if (item.icon)
            icons.insert(*item.icon);
    for (const auto& [id, item] : *names)
        if (item.icon && std::ranges::contains(g_manifest->foePictures, item.row, &std::pair<std::uint32_t, std::uint32_t>::second))
            icons.insert(*item.icon);
    g_pictures.expect(icons.size());
    for (const std::uint32_t icon : icons) {
        std::string error;
        int width = 0, height = 0;
        std::vector<std::uint8_t> rgba = decodeIcon(archives, folder, byName, icon, width, height, error);
        g_pictures.add(iconKey(icon), std::move(rgba), width, height, error);
    }
    say("pictures: " + g_pictures.tally());
}

// An item's tile: its name, group, `count` ("" without), explanation and picture.
void showItem(PwPage* page, const Item& item, const std::string& count)
{
    const char* group = item.group.empty() ? nullptr : xm::tr(item.group.c_str());
    g_host->tile(page, item.title.c_str(), group, count.c_str(), "", false);
    const std::string details = xm::modules::itemDetails(item.weight, item.value, item.description);
    if (!details.empty())
        g_host->describe(page, details.c_str());
    g_pictures.show(g_host, page, pictureKey(item));
}

constexpr const char* kReadingCatalog = "Reading the catalog"; // a grid's loading line until the catalog is read

// The catalog as read so far (shared, not copied); null before.
Catalog currentCatalog()
{
    std::lock_guard lock(g_itemsLock);
    return g_catalog;
}

void fillCatalog(PwPage* page, void*)
{
    g_catalogShown = currentCatalog();
    if (!g_catalogShown) {
        xm::modules::showReading(g_host, page, "add", kReadingCatalog);
        return;
    }
    g_host->decorate(page, "add", xm::later("Items in the catalog: {}", g_catalogShown->size()).c_str());
    for (const Item& item : *g_catalogShown)
        showItem(page, item, "");
    g_pictures.loading(g_host, page);
}

std::optional<std::uint64_t> heldQuantity(std::uint32_t id); // with the inventory page's reading, below

// The game's function giving an item (give line): (manager, request, a word it writes, 0).
struct GiveRequest {
    std::uint32_t one = 1;
    std::uint32_t item = 0;
    std::uint32_t quantity = 0;
    std::int32_t durability = -1;
    std::int32_t gem = -1;
};
using GiveFunction = void (*)(void* manager, GiveRequest* request, std::uint32_t* out, std::uint32_t zero);

// `n` of `item` given through the game's function, said on screen.
void giveOne(GiveFunction function, void* manager, const Item& item, std::uint32_t n)
{
    GiveRequest request{.item = item.id, .quantity = n};
    const std::string named = n > 1 ? std::format("{} x{}", item.title, n) : item.title;
    // The game's function says nothing back: what is carried and stored, before and after, tells a refusal (its
    // limit, said on screen by the game) from a give; only on the game's thread, where the give is done when the
    // call returns (from the worker the game may finish it later).
    const auto before = tickHooked() ? heldQuantity(item.id) : std::nullopt;
    std::uint32_t out = 0;
    const bool called = xm::guarded([&] { function(manager, &request, &out, 0); });
    const auto after = called && before ? heldQuantity(item.id) : std::nullopt;
    if (called && before && after && *after == *before) {
        say(std::format("give: the game refused {:08X} x{} (its limit)", item.id, n));
        g_host->notify(xm::trf("Could not add {}", named).c_str());
    } else if (called && before && after && *after > *before && *after - *before < n) {
        const std::uint64_t given = *after - *before; // the rest past the game's limit, said on screen by the game
        say(std::format("give: the game took {} of {:08X} x{} (its limit)", given, item.id, n));
        g_host->notify(xm::trf("Added {}", given > 1 ? std::format("{} x{}", item.title, given) : item.title).c_str());
    } else if (called) {
        g_host->notify(xm::trf("Added {}", named).c_str());
    } else {
        say(std::format("give: the game's function failed on {:08X}", item.id));
        g_host->notify(xm::trf("Could not add {}", named).c_str());
    }
}

// The tiles picked (render thread), given by the worker: the game's function is never called from the menu's thread.
// `n` of each item given through the game's function, said on screen: on the game's thread with a tick line, else the
// worker's (never during a frame).
void giveNow(const std::vector<Item>& picked, std::uint32_t n)
{
    const auto give = gameFunction(g_manifest->giveFunction, *g_manifest->giveManager);
    if (!give || !g_saveLoaded()) {
        xm::modules::sayNoSave();
        return;
    }
    for (const Item& item : picked)
        giveOne(reinterpret_cast<GiveFunction>(give->code), give->object, item, n);
}

// A grid's Add (render thread): the items of the tiles picked, `itemAt` naming each, given on the game's thread.
template <typename ItemAt>
void giveTiles(const size_t* tiles, size_t count, int quantity, ItemAt itemAt)
{
    std::vector<Item> picked;
    for (size_t i = 0; i < count; ++i)
        if (const Item* item = itemAt(tiles[i]))
            picked.push_back(*item);
    const auto n = static_cast<std::uint32_t>(std::max(quantity, 1));
    onGameThread([picked = std::move(picked), n] { giveNow(picked, n); });
}

// The Add items page's Add.
void giveItems(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(tiles, count, quantity, [](size_t tile) {
        return g_catalogShown && tile < g_catalogShown->size() ? &(*g_catalogShown)[tile] : nullptr;
    });
}

void addCatalog(const PwHost* host)
{
    xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, giveItems);
}

// ---- Summon (summon, summonkeep and unsummon lines): the items of a summon line's group summoned by writing the game's
// own request on its thread; what the game would undo (summonkeep) written again after its function each time; Remove
// writes the unsummon line's fields.

struct Summonable {
    Item item;
    const xm::memory::Summon* line = nullptr;
    std::optional<worldmap::Foe> foe; // a foe of the maps (foesummon), summoned through `item`, the line's ash
};
std::vector<Summonable> g_summonShown;            // what the page shows, in tile order (the render thread)
// The last summon: read each frame by summonkeep on the game's thread, written by a summon there too.
struct Summoned {
    std::atomic<std::uintptr_t> place{0}; // its place: summonkeep acts only on it
    std::atomic<std::uint64_t> row{0};    // its item's row id ({id})
    std::atomic<std::uintptr_t> data{0};  // its item's row data ({row@<hex>})
    std::atomic<bool> out{false};         // asked for, not removed since: cleared while another is written
    std::string title;                    // for Remove's notice (under g_itemsLock)
};
Summoned g_summoned;

// A field's value for an item (row id and data): none when its row cannot be read.
std::optional<std::uint32_t> fieldValue(const xm::memory::SummonField& field, std::uint64_t row, std::uintptr_t data)
{
    using Source = xm::memory::SummonField::Source;
    switch (field.source) {
    case Source::Id:
        return static_cast<std::uint32_t>(row);
    case Source::RowInt:
        return readAs<std::uint32_t>(data + field.rowAt);
    default:
        return field.number;
    }
}

// A field's bytes: a value, or the position line's three floats moved.
struct FieldBytes {
    std::uint8_t bytes[3 * sizeof(float)] = {}; // a position's three floats at most
    std::size_t size = 0;
};

// A field's bytes for an item (row id and data); none when they cannot be read.
std::optional<FieldBytes> fieldBytes(const xm::memory::SummonField& field, std::uint64_t row, std::uintptr_t data)
{
    FieldBytes out;
    if (field.source == xm::memory::SummonField::Source::Position) {
        const auto at = addressOf(*g_manifest->position);
        float position[3] = {};
        if (!at || !readBytes(*at, position, sizeof(position)))
            return std::nullopt;
        for (std::size_t axis = 0; axis < std::size(position); ++axis)
            position[axis] += field.moved[axis];
        std::memcpy(out.bytes, position, sizeof(position));
        out.size = sizeof(position);
        return out;
    }
    const auto value = fieldValue(field, row, data);
    if (!value)
        return std::nullopt;
    std::memcpy(out.bytes, &*value, sizeof(*value));
    out.size = xm::memory::sizeOf(field.kind);
    return out;
}

// A field written at `place`; false when it cannot be.
bool writeField(std::uintptr_t place, const xm::memory::SummonField& field, std::uint64_t row, std::uintptr_t data)
{
    const auto bytes = fieldBytes(field, row, data);
    return bytes && writeBytes(place + field.at, bytes->bytes, bytes->size);
}

// On the game's thread: the item summoned through its line's fields, written in their order once every one is read (no
// request half written).
void summonNow(const Item& item, const xm::memory::Summon& line)
{
    const auto place = addressOf(line.place);
    if (!place || !g_saveLoaded()) {
        xm::modules::sayNoSave();
        return;
    }
    const auto refuse = [&](std::uint32_t at, std::string_view what) {
        say(std::format("summon: field {:X} of {} not {}", at, item.title, what));
        g_host->notify(xm::trf("{} cannot be summoned", item.title).c_str());
    };
    std::vector<FieldBytes> values;
    for (const xm::memory::SummonField& field : line.fields) {
        const auto bytes = fieldBytes(field, item.row, item.data);
        if (!bytes)
            return refuse(field.at, "read");
        values.push_back(*bytes);
    }
    g_summoned.out = false; // the keep leaves the place alone while the request changes
    for (std::size_t i = 0; i < values.size(); ++i)
        if (!writeBytes(*place + line.fields[i].at, values[i].bytes, values[i].size))
            return refuse(line.fields[i].at, "written");
    g_summoned.place = *place;
    g_summoned.row = item.row;
    g_summoned.data = item.data;
    g_summoned.out = true;
    {
        std::lock_guard lock(g_itemsLock);
        g_summoned.title = item.title;
    }
    g_host->notify(xm::trf("Summoned: {}", item.title).c_str());
}

// A value as a field of that kind holds it (a byte: its low 8 bits).
std::uint32_t asKind(std::uint32_t value, xm::memory::Kind kind)
{
    constexpr std::uint32_t kByteBits = 0xFF;
    return kind == xm::memory::Kind::Byte ? value & kByteBits : value;
}

// After the summonkeep line's function (the game's thread): its fields written again where its first argument is the
// last summon's place and every while field holds.
void keepSummon(void* first)
{
    const auto place = reinterpret_cast<std::uintptr_t>(first);
    if (!g_summoned.out.load(std::memory_order_relaxed) || place == 0 || place != g_summoned.place.load(std::memory_order_relaxed))
        return;
    const xm::memory::SummonKeep& keep = *g_manifest->summonKeep;
    const std::uint64_t row = g_summoned.row.load(std::memory_order_relaxed);
    const std::uintptr_t data = g_summoned.data.load(std::memory_order_relaxed);
    for (const xm::memory::SummonField& condition : keep.conditions) {
        std::uint32_t now = 0;
        const auto wanted = fieldValue(condition, row, data);
        if (!wanted || !readBytes(place + condition.at, &now, xm::memory::sizeOf(condition.kind)) || now != asKind(*wanted, condition.kind))
            return;
    }
    for (const xm::memory::SummonField& field : keep.fields)
        writeField(place, field, row, data);
}

// ---- Foes (foes and foesummon lines): a character of the maps summoned through a spirit's own summon, its ash's row
// holding the foe's character and AI for the summon; hostile as the game made it, or an ally (the World page's switch).

bool g_foesAllied = false; // the switch: written by the menu, read on the game's thread (through atomic_ref)
constexpr auto kFoeLoads = std::chrono::seconds(10); // of the game running: the ash's row given back after it, the foe made by then

// What a foe's summon changed, given back on the game's thread (its own fields' values before).
struct FoeChange {
    std::uintptr_t buddy = 0, npc = 0; // the ash's row, the foe's character row (0: its team left alone)
    std::uint32_t buddyNpc = 0, buddyThink = 0;
    std::uint8_t team = 0;
};
std::optional<FoeChange> g_foeChange; // the game's thread only
std::uint64_t g_foeSummons = 0;      // the game's thread only: counted, so that an older giving back does nothing

void giveFoeBack()
{
    if (!g_foeChange)
        return;
    const xm::memory::FoeSummon& line = *g_manifest->foeSummon;
    writeBytes(g_foeChange->buddy + line.buddyNpc, &g_foeChange->buddyNpc, sizeof(std::uint32_t));
    writeBytes(g_foeChange->buddy + line.buddyThink, &g_foeChange->buddyThink, sizeof(std::uint32_t));
    if (g_foeChange->npc)
        writeBytes(g_foeChange->npc + line.teamAt, &g_foeChange->team, 1);
    g_foeChange.reset();
}

// A table's row by id; none when unread.
std::optional<std::uintptr_t> rowOf(const std::string& table, std::uint64_t id)
{
    const auto rows = tableRows(table);
    if (!rows)
        return std::nullopt;
    const auto found = std::ranges::find(*rows, id, &std::pair<std::uint64_t, std::uintptr_t>::first);
    return found != rows->end() ? std::optional(found->second) : std::nullopt;
}

// On the game's thread: the ash's row made the foe's (its team an ally's when asked), the ash summoned as the foe, the
// row given back once the game made it.
void summonFoe(const Summonable& through)
{
    const xm::memory::FoeSummon& line = *g_manifest->foeSummon;
    giveFoeBack(); // an earlier summon's change, if still there
    const auto buddy = rowOf(line.buddyTable, line.buddy), npc = rowOf(line.npcTable, through.foe->npc);
    const auto buddyNpc = buddy ? readAs<std::uint32_t>(*buddy + line.buddyNpc) : std::nullopt;
    const auto buddyThink = buddy ? readAs<std::uint32_t>(*buddy + line.buddyThink) : std::nullopt;
    const auto team = npc ? readAs<std::uint8_t>(*npc + line.teamAt) : std::nullopt;
    if (!buddyNpc || !buddyThink || !team) {
        say(std::format("foesummon: the rows of {} not read", through.foe->name));
        g_host->notify(xm::trf("{} cannot be summoned", through.foe->name).c_str());
        return;
    }
    const bool ally = std::atomic_ref(g_foesAllied).load();
    g_foeChange = FoeChange{*buddy, ally ? *npc : 0, *buddyNpc, *buddyThink, *team};
    writeBytes(*buddy + line.buddyNpc, &through.foe->npc, sizeof(std::uint32_t));
    writeBytes(*buddy + line.buddyThink, &through.foe->think, sizeof(std::uint32_t));
    if (ally) {
        const auto allyTeam = static_cast<std::uint8_t>(line.ally);
        writeBytes(*npc + line.teamAt, &allyTeam, 1);
    }
    Item item = through.item;
    item.title = through.foe->name;
    summonNow(item, *through.line);
    const std::uint64_t summon = ++g_foeSummons;
    std::thread([summon] {
        constexpr auto kStep = std::chrono::milliseconds(100);
        for (auto ran = kStep * 0; ran < kFoeLoads;) { // paused by the open menu, the game makes nothing
            std::this_thread::sleep_for(kStep);
            if (!g_paused)
                ran += kStep;
        }
        onGameThread([summon] {
            if (summon == g_foeSummons)
                giveFoeBack();
        }, NotTaken::Keep); // after a load too: the row would stay the foe's
    }).detach();
}

// The foes as tiles: through the ash the foesummon line names (its item and summon line among `shown`), in its groups;
// false while they are still read (the map files, their names).
bool addFoes(std::vector<Summonable>& shown)
{
    const xm::memory::FoeSummon& line = *g_manifest->foeSummon;
    auto ash = shown.end();
    for (const std::uint32_t row : line.ashes)
        if (ash == shown.end())
            ash = std::ranges::find(shown, row, [](const Summonable& each) { return each.item.row; });
    if (ash == shown.end())
        return true; // no ash to go through: nothing to wait for
    const Summonable through = *ash;
    Names named; // every item the game names: one the items lines leave out still has its picture
    {
        const std::lock_guard lock(g_itemsLock);
        named = g_names;
    }
    // A foe's picture: the icon of the item the foepictures lines give its model (an item of the ash's kind), else none.
    const auto pictureOf = [&](const worldmap::Foe& foe) -> std::optional<std::uint32_t> {
        const std::uint32_t model = foe.npc / line.modelDivisor;
        const auto given = std::ranges::find(g_manifest->foePictures, model, &std::pair<std::uint32_t, std::uint32_t>::first);
        if (given == g_manifest->foePictures.end() || !named)
            return std::nullopt;
        const auto item = named->find(given->second + through.item.id - static_cast<std::uint32_t>(through.item.row)); // the ash's kind
        return item != named->end() ? item->second.icon : std::nullopt;
    };
    bool complete = false;
    for (const worldmap::Foe& foe : worldmap::foes(complete)) {
        Summonable summonable = through;
        summonable.item.title = foe.name;
        summonable.item.group = foe.boss ? line.bosses : line.enemies;
        summonable.item.description.clear();
        summonable.item.weight.clear(); // the ash's, not the foe's
        summonable.item.value.clear();
        summonable.item.icon = pictureOf(foe); // the game's own picture of it, else its initial
        summonable.foe = foe;
        shown.push_back(std::move(summonable));
    }
    return complete;
}

void fillSummons(PwPage* page, void*)
{
    g_summonShown.clear();
    const Catalog catalog = currentCatalog();
    g_host->decorate(page, "summon", "");
    if (!catalog) {
        g_host->loading(page, kReadingCatalog);
        return;
    }
    for (const Item& item : *catalog)
        for (const xm::memory::Summon& line : g_manifest->summons)
            if (item.group == line.group)
                g_summonShown.push_back({item, &line});
    const bool foesRead = !g_manifest->foeSummon || addFoes(g_summonShown);
    for (const Summonable& summonable : g_summonShown)
        showItem(page, summonable.item, "");
    g_pictures.loading(g_host, page);
    if (!foesRead) // the spirits shown meanwhile; the grid filled again each second, the line gone with the foes there
        g_host->loading(page, "Reading the bosses and enemies");
}

// The page's Enter (render thread): the first tile picked summoned (the game keeps one at a time).
void summonTiles(void*, const size_t* tiles, size_t count, int)
{
    if (count == 0 || tiles[0] >= g_summonShown.size())
        return;
    const Summonable picked = g_summonShown[tiles[0]];
    if (picked.foe)
        onGameThread([picked] { summonFoe(picked); });
    else // a spirit always its own, a friend: the ash a foe's summon borrowed given back first
        onGameThread([picked] {
            giveFoeBack();
            summonNow(picked.item, *picked.line);
        });
}

// On the game's thread: the unsummon line's fields written; the summon said removed only when they all are, and once.
void unsummonNow()
{
    const xm::memory::Unsummon& line = *g_manifest->unsummon;
    const auto place = addressOf(line.place);
    if (!place || !g_saveLoaded()) {
        xm::modules::sayNoSave();
        return;
    }
    bool written = true;
    for (const xm::memory::SummonField& field : line.fields)
        written = writeField(*place, field, g_summoned.row.load(), g_summoned.data.load()) && written;
    std::string title;
    {
        std::lock_guard lock(g_itemsLock);
        title = g_summoned.title;
    }
    if (!written) {
        say("unsummon: a field not written");
        g_host->notify(xm::trf("Could not remove {}", title).c_str());
        return;
    }
    if (g_summoned.out.exchange(false) && !title.empty())
        g_host->notify(xm::trf("Removed {}", title).c_str());
}

// The page's Remove.
void unsummonTiles(void*, const size_t*, size_t, int)
{
    onGameThread(unsummonNow);
}

void addSummons(const PwHost* host)
{
    xm::modules::addGrid(host, "Summon", "Summon", "summon", fillSummons, summonTiles, g_manifest->unsummon ? unsummonTiles : nullptr);
    if (g_manifest->foeSummon) {
        PwPage* world = host->page(host->root, "World");
        host->toggle(world, "Summoned foes fight at your side", &g_foesAllied);
        host->describe(world, "The bosses and enemies of the Summon page come as allies; off, they come to fight you.");
    }
}

// ---- Inventory (inventory and inventorycount lines): what the character carries among what the catalog offers (key
// items and empty hands left out), read by the worker while the page is open, named from every row the catalog read
// (an upgraded weapon too); more of each given as on the Add items page.

struct Held {
    Item item;
    std::uint32_t count = 0;
};
std::vector<Held> g_carried;                        // as last read (under g_itemsLock)
bool g_carriedRead = false;                         // read once at least (under g_itemsLock)
std::vector<Held> g_carriedShown;                   // what the page shows, in tile order (the render thread)
xm::modules::GridRefresh g_carriedRefresh;          // read again while the page is open
constexpr std::uint32_t kMostEntries = 20000;       // more is no inventory: a wrong count
constexpr std::uint32_t kNoItem = 0xFFFFFFFF;       // an empty entry's item

// The kind added to an item's row id: the largest of the items lines' not above it.
std::uint32_t kindUnder(std::uint32_t id)
{
    std::uint32_t kind = 0;
    for (const xm::memory::ItemGroup& group : g_manifest->items)
        if (group.kind <= id)
            kind = std::max(kind, group.kind);
    return kind;
}

// An item carried, named: its id among the named rows, else the one `levels` below it with its level ("Dague +3"); its
// group the items line keeping it, none when none does.
std::optional<Item> carriedItem(const std::unordered_map<std::uint32_t, Item>& names, std::uint32_t id, std::uint32_t levels)
{
    if (const auto found = names.find(id); found != names.end())
        return found->second;
    if (!levels)
        return std::nullopt;
    const std::uint32_t level = (id - kindUnder(id)) % levels; // it counts in the row's id, not the kind added to it
    const auto found = names.find(id - level);
    if (found == names.end())
        return std::nullopt;
    Item item = found->second;
    item.title += std::format(" +{}", level);
    item.id = id;
    return item;
}

// An entry of the game's list.
struct Entry {
    std::uint32_t id = 0, quantity = 0;
};

// The entries of a list laid out as the inventory line says (the inventory's, or the storage's): each its id and
// quantity, the empty ones left out; none when the game has no list there.
std::optional<std::vector<Entry>> entriesOf(const xm::memory::Place& entriesPlace, const xm::memory::Place& countPlace)
{
    const xm::memory::Manifest::Inventory& line = *g_manifest->inventory;
    const auto count = valueAt(countPlace, xm::memory::Kind::Int);
    const auto at = addressOf(entriesPlace);
    const auto entries = at ? readPointer(*at) : std::nullopt;
    if (!count || !entries || !*entries || *count > kMostEntries)
        return std::nullopt;
    std::vector<std::uint8_t> data(static_cast<std::size_t>(*count) * line.size);
    if (!data.empty() && !readBytes(*entries, data.data(), data.size()))
        return std::nullopt;
    std::vector<Entry> read;
    for (std::size_t k = 0; k < *count; ++k) {
        std::uint32_t id = 0, quantity = 0;
        std::memcpy(&id, data.data() + k * line.size + line.item, sizeof(id));
        std::memcpy(&quantity, data.data() + k * line.size + line.quantity, sizeof(quantity));
        if (id != 0 && id != kNoItem && quantity != 0)
            read.push_back({id, quantity});
    }
    return read;
}

// How many of item `id` the character carries and stores; none without the inventory and storage lines, or before the
// game has them.
std::optional<std::uint64_t> heldQuantity(std::uint32_t id)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    if (!manifest.inventory || !manifest.storage)
        return std::nullopt;
    const auto carried = entriesOf(manifest.inventory->entries, *manifest.inventoryCount);
    const auto stored = entriesOf(*manifest.storage, *manifest.storageCount);
    if (!carried || !stored)
        return std::nullopt;
    std::uint64_t total = 0;
    for (const std::vector<Entry>* list : {&*carried, &*stored})
        for (const Entry& entry : *list)
            if (entry.id == id)
                total += entry.quantity;
    return total;
}

// The entries carried, named; none while they cannot be read.
std::optional<std::vector<Held>> readEntries(const std::unordered_map<std::uint32_t, Item>& names)
{
    const auto entries = entriesOf(g_manifest->inventory->entries, *g_manifest->inventoryCount);
    if (!entries)
        return std::nullopt;
    std::vector<Held> held;
    for (const Entry& entry : *entries)
        // Only what the catalog offers: no key item to give more of, no empty hand ("Unarmed").
        if (auto item = carriedItem(names, entry.id, g_manifest->inventory->levels); item && !item->group.empty())
            held.push_back({std::move(*item), entry.quantity});
    return held;
}

void readCarried()
{
    if (!g_manifest->inventory || !g_carriedRefresh.due())
        return;
    g_carriedRefresh.read();
    Names names;
    {
        std::lock_guard lock(g_itemsLock);
        names = g_names;
    }
    if (!names)
        return; // named from the catalog's reading
    auto held = readEntries(*names);
    std::lock_guard lock(g_itemsLock);
    if (held)
        g_carried = std::move(*held);
    g_carriedRead = g_carriedRead || held.has_value();
}

void fillCarried(PwPage* page, void*)
{
    g_carriedRefresh.ask();
    {
        std::lock_guard lock(g_itemsLock);
        if (!g_carriedRead) {
            xm::modules::showReading(g_host, page, "inventory", "Reading the items carried");
            return;
        }
        g_carriedShown = g_carried;
    }
    g_host->decorate(page, "inventory", xm::later("Items carried: {}", g_carriedShown.size()).c_str());
    for (const Held& held : g_carriedShown)
        showItem(page, held.item, xm::modules::tileCount(held.count));
}

// The Inventory page's Add: more of the items picked.
void giveCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(tiles, count, quantity, [](size_t tile) { return tile < g_carriedShown.size() ? &g_carriedShown[tile].item : nullptr; });
}

void addInventory(const PwHost* host)
{
    xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, giveCarried);
}

} // namespace

void addPages(const PwHost* host, std::function<bool()> saveLoaded)
{
    g_saveLoaded = std::move(saveLoaded);
    if (g_manifest->inventory)
        addInventory(host);
    if (g_manifest->catalog())
        addCatalog(host);
    if (!g_manifest->summons.empty())
        addSummons(host);
}

void hookSummonKeep()
{
    if (!g_manifest->summonKeep)
        return;
    const std::string& name = g_manifest->summonKeep->function;
    const std::uintptr_t code = baseNamed(name);
    const std::string failed = code ? xm::detour::callAfter(code, keepSummon) : "its signature was not found";
    say(failed.empty() ? "summonkeep " + name + " detoured" : "summonkeep " + name + " not detoured (summons not kept): " + failed);
}

// The items named, null before the catalog is read.
Names currentNames()
{
    std::lock_guard lock(g_itemsLock);
    return g_names;
}

// That kind's item named by its row's id (without its upgrade level, then its affinity, as a lot gives it); null when no
// line names it.
const Item* rowNamed(const Names& names, std::uint32_t kind, std::int32_t id)
{
    if (id > 0)
        for (const std::int32_t tried : itemIdsTried(id))
            if (const auto found = names->find(kind + static_cast<std::uint32_t>(tried)); found != names->end())
                return &found->second;
    return nullptr;
}

// That item of a lot among `names`; null when no line names it or before the catalog is read.
const Item* itemNamed(const Names& names, const LotItem& wanted)
{
    if (names)
        for (const xm::memory::ItemGroup& group : g_manifest->items)
            if (!group.names.empty() && group.names.front() == wanted.category)
                if (const Item* item = rowNamed(names, group.kind, wanted.id))
                    return item;
    return nullptr;
}

// A field's text (fieldText) as a number; none for "".
std::optional<float> fieldNumber(const std::string& text)
{
    float value = 0;
    return xm::readNumber(text, value) ? std::optional(value) : std::nullopt;
}

// An item's group; a variant's (an infused weapon: named, but left out by its line's id%) is its plain row's.
std::string groupOf(const Names& names, const Item& item)
{
    if (!item.group.empty())
        return item.group;
    const Item* plain = rowNamed(names, item.id - static_cast<std::uint32_t>(item.row), static_cast<std::int32_t>(item.row - item.row % kAffinityIds));
    const auto line = plain ? std::ranges::find(g_manifest->items, plain->group, &xm::memory::ItemGroup::group) : g_manifest->items.end();
    const bool byId = line != g_manifest->items.end() &&
                      std::ranges::contains(line->filters, xm::memory::ItemFilter::Field::IdModulo, &xm::memory::ItemFilter::field);
    return byId ? plain->group : std::string{};
}

Known knownOf(const Names& names, const Item& item)
{
    return {item.id, groupOf(names, item), fieldNumber(item.value), fieldNumber(item.weight)};
}

// That item among `names`, its id its kind and row; null when no line names it.
const Item* itemNumbered(const Names& names, std::uint32_t item)
{
    const std::uint32_t kind = kindUnder(item);
    return names ? rowNamed(names, kind, static_cast<std::int32_t>(item - kind)) : nullptr;
}

std::optional<Known> known(std::uint32_t item)
{
    const Names names = currentNames();
    const Item* found = itemNumbered(names, item);
    return found ? std::optional(knownOf(names, *found)) : std::nullopt;
}

std::optional<Known> known(const LotItem& item)
{
    const Names names = currentNames();
    const Item* found = itemNamed(names, item);
    return found ? std::optional(knownOf(names, *found)) : std::nullopt;
}

std::optional<std::map<std::uint32_t, int>> carriedCounts()
{
    const auto entries = g_manifest->inventory ? entriesOf(g_manifest->inventory->entries, *g_manifest->inventoryCount) : std::nullopt;
    if (!entries)
        return std::nullopt;
    std::map<std::uint32_t, int> counts;
    const Names names = currentNames();
    for (const Entry& entry : *entries) {
        const Item* item = itemNumbered(names, entry.id);
        counts[item ? item->id : entry.id] += static_cast<int>(entry.quantity);
    }
    return counts;
}

bool isRead()
{
    return currentNames() != nullptr;
}

std::string itemPictureKey(const LotItem& item)
{
    const Names names = currentNames();
    const Item* found = itemNamed(names, item);
    return found ? pictureKey(*found) : std::string();
}

void* itemPicture(const std::string& key)
{
    return g_pictures.picture(g_host, key);
}

std::string itemGroup(const LotItem& item)
{
    const Names names = currentNames();
    const Item* found = itemNamed(names, item);
    return found ? found->group : std::string();
}

void pass()
{
    readCatalogLater();
    readCarried();
}

} // namespace catalog
