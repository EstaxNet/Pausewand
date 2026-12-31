// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "marks.hpp"

#include "free_camera.hpp"
#include "game.hpp"
#include "core/i18n.hpp"
#include "core/utf16_text.hpp"
#include "../common/overlay.hpp"
#include "../common/page_rows.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <unordered_map>
#include <thread>
#include <vector>

namespace marks {
namespace {

using namespace game;

constexpr auto kViewEvery = std::chrono::milliseconds(8); // the view read again: about once a frame
constexpr std::uint64_t kMostCharacters = 4096;           // a longer list is no list: a wrong place
constexpr std::size_t kAxes = 3;

// A point of the game's axes in the page's (z up, right-handed): with +yup, y and z swapped (the game's y up, its axes
// left-handed: swapping two turns them right-handed).
void toPage(const float* game, double* page)
{
    const bool yUp = g_manifest->camera->yUp;
    page[0] = game[0];
    page[1] = yUp ? game[2] : game[1];
    page[2] = yUp ? game[1] : game[2];
}

// The camera as the game keeps it: its matrix (right, up, forward, place: four rows of four floats) and vertical field
// of view in radians.
struct GameCamera {
    static constexpr std::size_t kFloats = 16, kUpRow = 4, kForwardRow = 8, kPlaceRow = 12; // the rows, in floats
    float matrix[kFloats] = {};
    float fov = 0;
};

// The camera now; none when it cannot be read or is no camera (a loading screen).
std::optional<GameCamera> readCamera()
{
    const xm::memory::Camera& line = *g_manifest->camera;
    const auto at = addressOf(line.place);
    GameCamera camera;
    if (!at || !readBytes(*at + line.matrix, camera.matrix, sizeof(camera.matrix)) || !readBytes(*at + line.fov, &camera.fov, sizeof(camera.fov)) ||
        !std::ranges::all_of(camera.matrix, [](float value) { return std::isfinite(value); }) || !(camera.fov > 0) || !std::isfinite(camera.fov))
        return std::nullopt;
    freecamera::placeInto(camera.matrix + GameCamera::kPlaceRow); // the view shown, while the free camera is on
    return camera;
}

std::optional<overlay::View> view(std::string& error)
{
    // A plain memory read: paced here, else the view's thread spins.
    std::this_thread::sleep_for(kViewEvery);
    const auto camera = readCamera();
    if (!camera) {
        error = "camera line: the game's camera could not be read";
        return std::nullopt;
    }
    overlay::View out{};
    toPage(camera->matrix + GameCamera::kPlaceRow, out.place);
    toPage(camera->matrix + GameCamera::kForwardRow, out.ahead);
    toPage(camera->matrix + GameCamera::kUpRow, out.up);
    out.fov = camera->fov;
    return out;
}

// ---- The characters line's lists: each entry a character's pointer first, then what the hops reach from it.

struct Entries {
    std::uintptr_t begin = 0, end = 0;
    std::uint32_t size = 0; // of one entry
};

// The entries now of the list this mark reads (friends= for a +friend one); none when it cannot be read or is no list.
std::optional<Entries> entries(const xm::memory::MarkLine& mark)
{
    const xm::memory::Characters& line = *g_manifest->characters;
    const xm::memory::CharacterList& read = mark.ally && line.friends ? *line.friends : line.list;
    const auto list = addressOf(read.place);
    const auto begin = list ? readPointer(*list) : std::nullopt;
    const auto end = list ? readPointer(*list + sizeof(std::uintptr_t)) : std::nullopt;
    if (!begin || !end || *end < *begin || (*end - *begin) / read.entry > kMostCharacters)
        return std::nullopt;
    return Entries{*begin, *end, read.entry};
}

// Calls `each(entry)` for every entry of the list.
template <typename Each>
void eachEntry(const Entries& list, Each each)
{
    for (std::uintptr_t entry = list.begin; entry + list.size <= list.end; entry += list.size)
        each(entry);
}

using Point3 = std::array<float, kAxes>;

// Where an entry's character's place is kept; none when a pointer leads nowhere.
std::optional<std::uintptr_t> placeKept(std::uintptr_t entry)
{
    return xm::memory::follow(entry, g_manifest->characters->position, readPointer);
}

// The place kept there, in the game's axes; none when unread.
std::optional<Point3> placeAt(std::uintptr_t address)
{
    Point3 place{};
    return readBytes(address, place.data(), sizeof(place)) ? std::optional(place) : std::nullopt;
}

// An entry's character's place, in the game's axes; none when unread.
std::optional<Point3> placeOf(std::uintptr_t entry)
{
    const auto at = placeKept(entry);
    return at ? placeAt(*at) : std::nullopt;
}

// Where an entry's character's health lies; none without health lines or when unreachable.
std::optional<std::uintptr_t> healthAt(std::uintptr_t entry)
{
    const xm::memory::Characters& line = *g_manifest->characters;
    return line.health.hops.empty() ? std::nullopt : xm::memory::follow(entry, line.health, readPointer);
}

template <typename A, typename B>
double metresBetween(const A& a, const B& b)
{
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

// Whether a character holds every filter's value (byte@ or u16@ in the character itself).
bool kept(std::uintptr_t character, const xm::memory::MarkLine& mark)
{
    return holds(mark.filters, 0, character);
}

// Names by the character's row id, read once each (the overlay's points thread); a category's texts once.
std::mutex g_namesLock;
std::map<std::int32_t, std::string> g_names;       // under g_namesLock
std::optional<Texts> g_nameTexts;                  // under g_namesLock
std::optional<ParamRows> g_nameRows;               // under g_namesLock: the name line's table, once the game has it
std::unordered_map<std::uint64_t, std::uintptr_t> g_rowData; // under g_namesLock: row id to its data

// The name line's table rows and texts, read once each the game has them (under g_namesLock); false until both are.
bool nameSources(const xm::memory::CharacterName& line)
{
    if (!g_nameRows) {
        auto rows = tableRows(line.table);
        if (!rows || rows->empty())
            return false; // the tables not loaded yet: asked again
        for (const auto& [row, data] : *rows)
            g_rowData[row] = data;
        g_nameRows = std::move(rows);
    }
    if (!g_nameTexts) {
        Texts read = categoryTexts(line.category);
        if (read.empty())
            return false; // the texts not loaded yet: asked again, as the catalog does
        g_nameTexts = std::move(read);
    }
    return true;
}

// A character's name (characters line's name=), "" when it has none (the game names its bosses and people, not every
// foe) or it cannot be read yet.
std::string nameOf(std::uintptr_t character)
{
    const auto& line = g_manifest->characters->name;
    const auto id = line ? readAs<std::int32_t>(character + line->at) : std::nullopt;
    if (!id)
        return {};
    std::lock_guard lock(g_namesLock);
    if (const auto known = g_names.find(*id); known != g_names.end())
        return known->second;
    if (!nameSources(*line))
        return {};
    std::string name;
    if (const auto data = g_rowData.find(static_cast<std::uint64_t>(*id)); data != g_rowData.end())
        if (const auto text = readAs<std::int32_t>(data->second + line->rowAt); text && *text > 0)
            if (const auto found = g_nameTexts->find(*text); found != g_nameTexts->end() && !xm::memory::unnamed(found->second))
                name = xm::narrowed(found->second);
    g_names[*id] = name;
    return name;
}

// A character's health bar (its health over its most, 0 to 1); none without health lines or when unread.
std::optional<float> healthOf(std::uintptr_t entry)
{
    const auto health = healthAt(entry);
    const auto most = health ? xm::memory::follow(entry, g_manifest->characters->most, readPointer) : std::nullopt;
    std::int32_t now = 0, full = 0;
    if (!most || !readBytes(*health, &now, sizeof(now)) || !readBytes(*most, &full, sizeof(full)) || full <= 0)
        return std::nullopt;
    return std::clamp(static_cast<float>(now) / static_cast<float>(full), 0.0f, 1.0f);
}

// A character's posture bar (what is left before it staggers, over its most); none without one (an animal: below 0).
std::optional<float> postureOf(std::uintptr_t entry)
{
    const xm::memory::Place& line = g_manifest->characters->posture;
    const auto at = line.hops.empty() ? std::nullopt : xm::memory::follow(entry, line, readPointer);
    std::array<float, 2> posture{}; // now, then its most
    if (!at || !readBytes(*at, posture.data(), sizeof(posture)) || !(posture[1] > 0))
        return std::nullopt;
    return std::clamp(posture[0] / posture[1], 0.0f, 1.0f);
}

// ---- The assets line's objects (asset marks): every map's objects whose name an asset mark asks for, read again every
// kAssetsEvery (maps load and unload as the character goes); placed in the character's frame at each view.

constexpr auto kAssetsEvery = std::chrono::seconds(2);
constexpr std::size_t kMostMaps = 1024;          // more nodes is no tree of maps: a wrong place
constexpr std::uint64_t kMostObjects = 1 << 16;  // a longer list is no map's objects
constexpr std::size_t kNameChars = 32;           // an object's name read up to there (a prefix is shorter)
// An MSVC std::map's node: its children, a byte saying the head node, then its key (a map's int) and value (a pointer).
constexpr std::uint32_t kNodeLeft = 0, kNodeParent = 8, kNodeRight = 0x10, kNodeIsHead = 0x19, kNodeKey = 0x20, kNodeValue = 0x28;
struct Asset {
    std::uint32_t map = 0; // the area int of the map holding it
    Point3 local{};        // in that map's frame
    std::uintptr_t id = 0;
    std::uintptr_t data = 0; // a +table mark's row: its data
    std::string name = {};   // a +gather mark's: what it gives, in the game's language; a rows= mark's row's
    catalog::LotItem item = {}; // a thing to gather: its lot's first item
    std::optional<bool> done = {}; // a rows= mark's row: whether its flag is set, none when it does not read
};
std::mutex g_assetsLock;
std::vector<std::vector<Asset>> g_assets;           // under g_assetsLock: by mark line (empty for a characters' mark)
std::chrono::steady_clock::time_point g_assetsRead; // under g_assetsLock

// An object's name, read as ASCII from its UTF-16 (the names are plain); "" when unread.
std::string nameAt(std::uintptr_t at)
{
    std::array<char16_t, kNameChars> wide{};
    if (!readBytes(at, wide.data(), sizeof(wide)))
        return {};
    std::string name;
    for (const char16_t c : wide) {
        if (c == 0)
            break;
        name += static_cast<char>(c);
    }
    return name;
}

// ---- Treasures (treasures and eventflags lines): each map's file found back from one of its parts, its treasure
// events read once (the part each names, its lot's taken flag); a flag read again at each reading of the objects.

constexpr std::size_t kMostFileBack = 8 << 20;   // a map's file starts within that much before its parts
constexpr std::size_t kPage = 0x1000;            // read back page by page
constexpr std::uint32_t kListCount = 4, kListEntries = 0x10; // a file's list: its count plus one, then the entries
constexpr std::size_t kMostLists = 16;           // a file with more lists is no map's file
constexpr std::uint32_t kInHolder = 1, kOwnBlock = 2; // a flag block's descriptor: in the blocks' array, or its own
constexpr std::uint32_t kBlockAt = 8;            // in a descriptor: the array's index, or the block's pointer
constexpr unsigned kBitsInByte = 8, kHighBit = 7; // a block's flags: the highest bit of a byte first
constexpr std::size_t kMostTreeDepth = 64;       // a deeper search is no tree of flag blocks

struct Treasure {
    std::uint32_t flag = 0;  // its lot's taken flag (0: none)
    std::uintptr_t lot = 0;  // its lot's row
};
struct MapFile {
    std::uintptr_t from = 0;                              // the part it was looked for from (none found: not again)
    std::uintptr_t at = 0;                                // its magic
    std::unordered_map<std::uintptr_t, Treasure> taken;   // by the treasure's part
};
std::unordered_map<std::uint32_t, MapFile> g_mapFiles;  // under g_assetsLock: by map
std::unordered_map<std::uint64_t, std::uintptr_t> g_lots; // under g_assetsLock: the lots' rows, once the game has them

// The lots' rows read, once the game has them (under g_assetsLock); false until then: asked again.
bool lotsRead()
{
    if (g_lots.empty())
        if (const auto rows = tableRows(g_manifest->treasures->table))
            for (const auto& [id, data] : *rows)
                g_lots[id] = data;
    return !g_lots.empty();
}

// A file list's entries (its pointers made by the game); none when unread.
std::optional<std::vector<std::uintptr_t>> listEntries(std::uintptr_t list)
{
    const auto count = readAs<std::int32_t>(list + kListCount);
    if (!count || *count < 1 || static_cast<std::uint64_t>(*count) > kMostObjects)
        return std::nullopt;
    std::vector<std::uintptr_t> entries(static_cast<std::size_t>(*count - 1));
    if (!entries.empty() && !readBytes(list + kListEntries, entries.data(), entries.size() * sizeof(std::uintptr_t)))
        return std::nullopt;
    return entries;
}

// The file's lists, each one's entries, up to the one asked; none when they do not read.
std::optional<std::vector<std::vector<std::uintptr_t>>> fileLists(std::uintptr_t file, std::size_t upTo)
{
    const xm::memory::Treasures& line = *g_manifest->treasures;
    std::vector<std::vector<std::uintptr_t>> lists;
    std::uintptr_t list = file + line.lists;
    while (lists.size() <= upTo && lists.size() < kMostLists) {
        auto entries = list ? listEntries(list) : std::nullopt;
        if (!entries)
            return std::nullopt;
        const auto next = readPointer(list + kListEntries + entries->size() * sizeof(std::uintptr_t));
        lists.push_back(std::move(*entries));
        list = next.value_or(0);
    }
    return lists.size() > upTo ? std::optional(std::move(lists)) : std::nullopt;
}

// Whether a map file's magic lies there.
bool magicAt(std::uintptr_t at)
{
    const std::string& magic = g_manifest->treasures->magic;
    std::string read(magic.size(), '\0');
    return readBytes(at, read.data(), read.size()) && read == magic;
}

// The map's file holding that part: the magic nearest before it whose parts list has it; 0 when none.
std::uintptr_t fileOf(std::uintptr_t part)
{
    const xm::memory::Treasures& line = *g_manifest->treasures;
    std::array<char, kPage> page{};
    for (std::uintptr_t start = part & ~(kPage - 1); start + kMostFileBack > part && start >= kPage; start -= kPage) {
        if (!readBytes(start, page.data(), page.size()))
            return 0;
        const std::string_view text(page.data(), page.size());
        for (std::size_t at = text.rfind(line.magic); at != std::string_view::npos; at = at ? text.rfind(line.magic, at - 1) : std::string_view::npos) {
            const std::uintptr_t file = start + at;
            if (file > part)
                continue;
            const auto lists = fileLists(file, line.parts);
            if (lists && std::ranges::find((*lists)[line.parts], part) != (*lists)[line.parts].end())
                return file;
        }
    }
    return 0;
}

// The file's treasures: each part a treasure event names, its lot's row and taken flag.
std::unordered_map<std::uintptr_t, Treasure> treasuresIn(std::uintptr_t file)
{
    const xm::memory::Treasures& line = *g_manifest->treasures;
    std::unordered_map<std::uintptr_t, Treasure> taken;
    const auto lists = fileLists(file, std::max(line.events, line.parts));
    if (!lists)
        return taken;
    const auto& parts = (*lists)[line.parts];
    for (const std::uintptr_t event : (*lists)[line.events]) {
        if (readAs<std::uint32_t>(event + line.kindAt) != line.kind)
            continue;
        const auto data = readPointer(event + line.data);
        const auto index = data && *data ? readAs<std::int32_t>(*data + line.part) : std::nullopt;
        const auto lot = data && *data ? readAs<std::int32_t>(*data + line.lot) : std::nullopt;
        if (!index || !lot || *index < 0 || static_cast<std::size_t>(*index) >= parts.size())
            continue;
        const auto row = g_lots.find(static_cast<std::uint64_t>(*lot));
        if (row == g_lots.end())
            continue; // no lot: nothing to mark
        const auto flag = readAs<std::uint32_t>(row->second + line.flag);
        taken[parts[static_cast<std::size_t>(*index)]] = {flag.value_or(0), row->second};
    }
    return taken;
}

// The flag block a descriptor gives: one of the blocks' array (by its index), or its own; none when unread.
std::optional<std::uintptr_t> blockOf(std::uintptr_t descriptor, std::uintptr_t blocks, std::uint32_t size)
{
    const auto mode = readAs<std::uint32_t>(descriptor);
    if (mode == kInHolder) {
        const auto index = readAs<std::uint32_t>(descriptor + kBlockAt);
        return index ? std::optional(blocks + static_cast<std::uintptr_t>(*index) * size) : std::nullopt;
    }
    return mode == kOwnBlock ? readPointer(descriptor + kBlockAt) : std::nullopt;
}

// Whether that event flag is set; none when it does not read (the manager or its block not there).
std::optional<bool> eventFlag(std::uint32_t flag)
{
    const xm::memory::EventFlags& line = *g_manifest->eventFlags;
    const auto manager = addressOf(line.place);
    const auto divisor = manager ? readAs<std::uint32_t>(*manager + line.divisor) : std::nullopt;
    const auto size = manager ? readAs<std::uint32_t>(*manager + line.size) : std::nullopt;
    const auto blocks = manager ? readPointer(*manager + line.blocks) : std::nullopt;
    const auto head = manager ? readPointer(*manager + line.tree) : std::nullopt;
    if (!divisor || *divisor == 0 || !size || !blocks || !head || !*head)
        return std::nullopt;
    const std::uint32_t key = flag / *divisor, rest = flag % *divisor;
    auto node = readPointer(*head + kNodeParent);
    for (std::size_t depth = 0; node && *node && depth < kMostTreeDepth; ++depth) {
        if (readAs<std::uint8_t>(*node + kNodeIsHead).value_or(1) != 0)
            return std::nullopt;
        const auto nodeKey = readAs<std::uint32_t>(*node + kNodeKey);
        if (!nodeKey)
            return std::nullopt;
        if (*nodeKey != key) {
            node = readPointer(*node + (key < *nodeKey ? kNodeLeft : kNodeRight));
            continue;
        }
        const auto block = blockOf(*node + kNodeValue, *blocks, *size);
        const auto byte = block && *block ? readAs<std::uint8_t>(*block + rest / kBitsInByte) : std::nullopt;
        if (!byte)
            return std::nullopt;
        return (*byte >> (kHighBit - rest % kBitsInByte) & 1u) != 0;
    }
    return std::nullopt;
}

// The map's treasures not taken yet, each part's lot row; empty without a treasures line or before its file and lots
// are read.
std::unordered_map<std::uintptr_t, std::uintptr_t> treasuresLeft(std::uint32_t map, std::uintptr_t anyPart)
{
    std::unordered_map<std::uintptr_t, std::uintptr_t> left;
    if (!g_manifest->treasures || !g_manifest->eventFlags || !lotsRead())
        return left; // without the flags, none is known not to be taken
    MapFile& file = g_mapFiles[map];
    // The same map's file while its first part stays (a map loaded again has new parts) and its magic is still there.
    const bool still = file.from == anyPart && (!file.at || magicAt(file.at));
    if (!still) {
        file.from = anyPart;
        file.at = fileOf(anyPart);
        file.taken = file.at ? treasuresIn(file.at) : decltype(file.taken){};
    }
    for (const auto& [part, treasure] : file.taken)
        if (treasure.flag != 0 && eventFlag(treasure.flag) == false)
            left.emplace(part, treasure.lot);
    return left;
}

// Whether the object's model's name starts with one of the mark's prefixes.
bool named(const xm::memory::MarkLine& mark, const std::string& name)
{
    const std::string_view model = xm::memory::modelName(name);
    return std::ranges::any_of(mark.assets, [&](const std::string& prefix) { return model.starts_with(prefix); });
}

// A text category's texts (the messages line's table), kept once the game has them; any thread (a kept one never
// changes nor moves).
const Texts& keptTexts(int category)
{
    static std::mutex lock;
    static std::unordered_map<int, Texts> kept;
    const std::lock_guard guard(lock);
    if (const auto found = kept.find(category); found != kept.end())
        return found->second;
    Texts read = categoryTexts(category);
    static const Texts kNone;
    if (read.empty())
        return kNone; // not loaded yet: asked again next time
    return kept.emplace(category, std::move(read)).first->second;
}

// A lot's first item: its id, its kind's text category and its name there (the treasures line's names=); left unnamed
// when not. An item the texts lack under its id is looked for without its upgrade level (the id rounded down to 100),
// then its affinity (10000): a weapon's lot gives a variant.
void nameLot(std::uintptr_t row, TreasureMark& mark)
{
    const xm::memory::Treasures& line = *g_manifest->treasures;
    const auto id = line.itemAt ? readAs<std::int32_t>(row + *line.itemAt) : std::nullopt;
    const auto kind = line.itemAt ? readAs<std::uint8_t>(row + line.itemKindAt) : std::nullopt;
    const auto category = kind ? std::ranges::find(line.itemTexts, std::uint32_t{*kind}, &std::pair<std::uint32_t, int>::first) : line.itemTexts.end();
    if (!id || *id <= 0 || category == line.itemTexts.end())
        return;
    mark.item = {category->second, *id};
    const Texts& texts = keptTexts(category->second);
    for (const std::int32_t tried : itemIdsTried(*id))
        if (const auto found = texts.find(tried); found != texts.end() && !xm::memory::unnamed(found->second)) {
            mark.name = xm::narrowed(found->second);
            return;
        }
}

// What each model of the objects' table gives when gathered (the assets line's gather=), named, by its row; empty until
// the game has the tables and texts. The game's models giving an unnamed item: none is placed for the player.
std::unordered_map<std::uint64_t, TreasureMark> g_gatherings; // under g_assetsLock

// They are read, unless they were (under g_assetsLock): asked once a reading of the objects, it goes through whole tables.
void readGatherings()
{
    if (!g_gatherings.empty() || !lotsRead())
        return;
    const auto rows = tableRows(g_manifest->assets->gatherTable);
    for (const auto& [id, data] : rows ? *rows : ParamRows{}) {
        const auto lot = readAs<std::int32_t>(data + g_manifest->assets->gatherLot);
        const auto row = lot && *lot > 0 ? g_lots.find(static_cast<std::uint64_t>(*lot)) : g_lots.end();
        TreasureMark given;
        if (row != g_lots.end())
            nameLot(row->second, given);
        if (!given.name.empty())
            g_gatherings.emplace(id, std::move(given));
    }
}

// What `object`, so named, gives when gathered; null when it gives nothing, or no more.
const TreasureMark* gatheringOf(const std::string& name, std::uintptr_t object)
{
    if (g_gatherings.empty())
        return nullptr; // no +gather mark, or not read yet
    const auto model = xm::memory::modelRow(name);
    const auto found = model ? g_gatherings.find(*model) : g_gatherings.end();
    return found != g_gatherings.end() && toGather(object) ? &found->second : nullptr;
}

// One map's objects, each one an asset mark asks for added to its line's list, and each treasure not taken to the
// first +treasure mark taking it.
void readMapObjects(std::uint32_t map, std::uintptr_t value, std::vector<std::vector<Asset>>& out)
{
    const xm::memory::Assets& line = *g_manifest->assets;
    const auto begin = readPointer(value + line.list), end = readPointer(value + line.list + sizeof(std::uintptr_t));
    if (!begin || !end || *end <= *begin || (*end - *begin) / sizeof(std::uintptr_t) > kMostObjects)
        return;
    const auto first = readPointer(*begin);
    const auto firstPart = first && *first ? readPointer(*first + line.part) : std::nullopt;
    const auto left = firstPart && *firstPart ? treasuresLeft(map, *firstPart) : std::unordered_map<std::uintptr_t, std::uintptr_t>{};
    for (std::uintptr_t at = *begin; at < *end; at += sizeof(std::uintptr_t)) {
        const auto object = readPointer(at);
        const auto part = object && *object ? readPointer(*object + line.part) : std::nullopt;
        const auto text = part && *part ? readPointer(*part) : std::nullopt;
        const std::string name = text && *text ? nameAt(*text) : std::string{};
        if (name.empty())
            continue;
        const auto treasure = left.find(*part); // its lot's row when it is a treasure not taken
        const TreasureMark* gathering = gatheringOf(name, *object);
        bool given = false; // a treasure goes to one mark only, a thing to gather too
        for (std::size_t i = 0; i < g_manifest->marks.size(); ++i) {
            const xm::memory::MarkLine& mark = g_manifest->marks[i];
            // An asset mark takes every object of its names; a treasure mark a treasure not given yet, of its names or
            // (none written) of any, whose lot's row holds the mark's filters; a gather mark a thing to gather the same way.
            const bool once = mark.treasure || mark.gather;
            if (once ? given || !(mark.assets.empty() || named(mark, name)) : !named(mark, name))
                continue;
            if (mark.treasure && (treasure == left.end() || !kept(treasure->second, mark)))
                continue;
            if (mark.gather && !gathering)
                continue;
            given = given || once;
            Asset asset{map, {}, *object};
            if (mark.gather) {
                asset.name = gathering->name;
                asset.item = gathering->item;
            }
            if (readBytes(*part + line.position, asset.local.data(), sizeof(asset.local)))
                out[i].push_back(asset);
        }
    }
}

// The text of that id in the first of the categories that has it, "" when none does (or they are not loaded yet).
std::string textOf(const std::vector<int>& categories, std::int32_t id)
{
    for (const int category : categories) {
        const Texts& texts = keptTexts(category);
        const auto found = texts.find(id);
        if (found != texts.end() && !xm::memory::unnamed(found->second))
            return xm::narrowed(found->second);
    }
    return {};
}

// A +table mark's places: each row its filters keep (rows=: those listed alone), at its map (the map, the tile's column
// and row: three bytes) and position (three floats); the rows' id as theirs.
void readTablePlaces(std::size_t line, std::vector<Asset>& out)
{
    const xm::memory::MarkLine& mark = g_manifest->marks[line];
    const auto rows = tableRows(mark.table->name);
    if (!rows)
        return;
    for (const auto& [id, data] : *rows) {
        std::uint8_t map[3] = {}; // the map, the tile's column and row
        Asset asset;
        if (!holds(mark.filters, id, data) || !readBytes(data + mark.table->map, map, sizeof(map)) ||
            !readBytes(data + mark.table->position, asset.local.data(), sizeof(asset.local)))
            continue;
        asset.map = areaOf(map);
        asset.id = static_cast<std::uintptr_t>(id);
        asset.data = data;
        if (mark.table->listed()) {
            const auto& listed = mark.table->rows;
            const auto row = std::ranges::find(listed, id, &xm::memory::MarkLine::Table::Row::id);
            if (row == listed.end())
                continue;
            asset.name = textOf(mark.table->rowsCategories, row->text);
            asset.done = eventFlag(row->flag);
        }
        out.push_back(std::move(asset));
    }
}

// Every map of the tree walked (an MSVC std::map: from its head node, the head marking each end), then the +table marks'
// rows.
std::vector<std::vector<Asset>> readAssets()
{
    std::vector<std::vector<Asset>> out(g_manifest->marks.size());
    for (std::size_t i = 0; i < g_manifest->marks.size(); ++i)
        if (const auto& table = g_manifest->marks[i].table; table && !table->landmark) {
            readTablePlaces(i, out[i]);
            if (table->listed()) // as the treasures: only what is known to be left
                std::erase_if(out[i], [](const Asset& row) { return row.done != false; });
        }
    if (!g_manifest->assets)
        return out;
    if (std::ranges::any_of(g_manifest->marks, &xm::memory::MarkLine::gather))
        readGatherings();
    const auto tree = addressOf(g_manifest->assets->tree);
    const auto head = tree ? readPointer(*tree) : std::nullopt;
    const auto root = head && *head ? readPointer(*head + kNodeParent) : std::nullopt;
    if (!root)
        return out;
    std::vector<std::uintptr_t> pending{*root};
    for (std::size_t seen = 0; !pending.empty() && seen < kMostMaps; ++seen) {
        const std::uintptr_t node = pending.back();
        pending.pop_back();
        const auto isHead = node ? readAs<std::uint8_t>(node + kNodeIsHead) : std::nullopt;
        if (!isHead || *isHead != 0)
            continue;
        const auto map = readAs<std::uint32_t>(node + kNodeKey);
        const auto value = readPointer(node + kNodeValue);
        if (map && value && *value)
            readMapObjects(*map, *value, out);
        for (const std::uint32_t child : {kNodeLeft, kNodeRight})
            if (const auto next = readPointer(node + child); next && *next)
                pending.push_back(*next);
    }
    return out;
}

// A tile's frame turned into its map's.
Point3 fromCorner(std::uint32_t map, const Point3& local)
{
    return Point3{local[0] + static_cast<float>(tileStart(columnOf(map), map, g_manifest->tile)), local[1],
                  local[2] + static_cast<float>(tileStart(rowOf(map), map, g_manifest->tile))};
}

// A map's frame turned into the area's (its tile's start added, of any level); none when it is another map, or no tile
// (another version of a map) other than the character's own.
std::optional<Point3> inArea(std::uint32_t map, const Point3& local, std::uint32_t characterMap)
{
    const bool sameMap = (map >> kMapShift) == (characterMap >> kMapShift);
    const bool bothTiles = (map & kByteMask) <= kMostTileLevel && (characterMap & kByteMask) <= kMostTileLevel;
    if (map != characterMap && !(sameMap && bothTiles))
        return std::nullopt;
    return fromCorner(map, local);
}

// The overlay's point for a thing of mark line `line` at `place` (the game's axes); none past `range` metres of `eye`.
std::optional<overlay::Point> pointWithin(const Point3& place, const double* eye, double range, std::size_t line, std::uintptr_t id)
{
    double page[kAxes];
    toPage(place.data(), page);
    if (metresBetween(page, eye) > range)
        return std::nullopt;
    overlay::Point point;
    point.x = page[0], point.y = page[1], point.z = page[2];
    point.id = std::format("{:x}", id);
    point.line = line;
    return point;
}

// The asset marks' objects, read again when the last reading is old (under g_assetsLock).
const std::vector<std::vector<Asset>>& currentAssets()
{
    if (g_assets.empty() || std::chrono::steady_clock::now() - g_assetsRead > kAssetsEvery) {
        g_assets = readAssets();
        g_assetsRead = std::chrono::steady_clock::now();
    }
    return g_assets;
}

// The asset mark's objects within range, placed in the character's frame: its position plus how far each lies from
// where it stands in the area's frame.
bool assetPoints(std::size_t line, double range, const double* eye, std::vector<overlay::Point>& found, std::string& error)
{
    std::vector<Asset> assets;
    {
        std::lock_guard lock(g_assetsLock);
        assets = currentAssets()[line];
    }
    const auto position = addressOf(*g_manifest->position);
    const auto own = standing();
    Point3 moved{};
    if (!own || !position || !readBytes(*position, moved.data(), sizeof(moved))) {
        error = "assets: where the character stands could not be read";
        return false;
    }
    for (const Asset& asset : assets) {
        const auto at = inArea(asset.map, asset.local, own->area);
        if (!at)
            continue;
        Point3 place{};
        for (std::size_t i = 0; i < kAxes; ++i)
            place[i] = moved[i] + ((*at)[i] - own->at[i]);
        if (auto point = pointWithin(place, eye, range, line, asset.id)) {
            point->bar = -1.0f;
            point->title = asset.name;
            found.push_back(std::move(*point));
        }
    }
    return true;
}

std::function<std::vector<std::array<double, 3>>()> g_markers; // the map's markers (start)

bool points(std::size_t line, double range, int, std::vector<overlay::Point>& found, std::string& error)
{
    if (line == g_manifest->marks.size()) { // the map's markers
        for (const auto& [x, y, z] : g_markers())
            found.push_back(overlay::mapMarkerPoint(x, y, z, line));
        return true;
    }
    const xm::memory::MarkLine& mark = g_manifest->marks[line];
    const auto camera = readCamera();
    if (!camera) {
        error = "camera line: the camera could not be read";
        return false;
    }
    double eye[kAxes];
    toPage(camera->matrix + GameCamera::kPlaceRow, eye);
    if (mark.objects())
        return assetPoints(line, range, eye, found, error);
    const auto list = entries(mark);
    if (!list) {
        error = "characters line: the list could not be read";
        return false;
    }
    eachEntry(*list, [&](std::uintptr_t entry) {
        const auto character = readPointer(entry);
        const auto place = character && *character && kept(*character, mark) ? placeOf(entry) : std::nullopt;
        if (!place)
            return;
        auto point = pointWithin(*place, eye, range, line, *character);
        if (!point)
            return;
        point->placeAt = placeKept(entry).value_or(0);
        point->title = nameOf(*character);
        using Named = xm::memory::MarkLine::Named;
        if ((mark.named == Named::Named && point->title.empty()) || (mark.named == Named::Unnamed && !point->title.empty()))
            return; // +named / +unnamed: by the name the game gives it
        point->hostile = mark.hostile;
        const auto health = mark.any() ? healthOf(entry) : std::nullopt;
        if (health && *health <= 0)
            return; // dead
        if (health && mark.hostile) { // the bars are an enemy's alone
            point->bar = *health;
            point->posture = postureOf(entry).value_or(-1.0f);
        }
        found.push_back(std::move(*point));
    });
    return true;
}

using xm::modules::kKillRange;

// On the game's thread: the kill line's characters within kKillRange of the player get no health left.
void killNearby()
{
    const auto mark = std::ranges::find(g_manifest->marks, g_manifest->kill, &xm::memory::MarkLine::label);
    const auto player = addressOf(*g_manifest->position);
    const auto list = entries(*mark);
    Point3 centre{};
    if (!player || !readBytes(*player, centre.data(), sizeof(centre)) || !list) {
        xm::modules::sayNoSave();
        return;
    }
    int killed = 0;
    eachEntry(*list, [&](std::uintptr_t entry) {
        const auto character = readPointer(entry);
        const auto place = character && *character && kept(*character, *mark) ? placeOf(entry) : std::nullopt;
        const auto health = place ? healthAt(entry) : std::nullopt;
        std::int32_t now = 0;
        if (!health || !readBytes(*health, &now, sizeof(now)) || now <= 0 || metresBetween(*place, centre) > kKillRange)
            return;
        const std::int32_t none = 0;
        if (writeBytes(*health, &none, sizeof(none)))
            ++killed;
    });
    say(std::format("kill: {} characters of {} within {} m", killed, mark->label, kKillRange));
    g_host->notify(xm::trf("Characters killed nearby: {}", killed).c_str());
}

} // namespace

std::optional<bool> flagSet(std::uint32_t flag)
{
    return g_manifest->eventFlags ? eventFlag(flag) : std::nullopt;
}

std::optional<Standing> standing()
{
    const auto area = valueAt(*g_manifest->area, xm::memory::Kind::Int);
    const auto located = addressOf(*g_manifest->located);
    Point3 here{};
    if (!area || !located || !readBytes(*located, here.data(), sizeof(here)))
        return std::nullopt;
    return Standing{*area, *inArea(*area, here, *area)}; // its own map is always in the area's frame
}

std::optional<double> metresFrom(const Standing& own, std::uint32_t map, const Point3& local)
{
    const auto at = inArea(map, local, own.area);
    return at ? std::optional(metresBetween(*at, own.at)) : std::nullopt;
}

bool toGather(std::uintptr_t object)
{
    const auto state = readAs<std::uint8_t>(object + g_manifest->assets->gatheredAt);
    return state && (*state & g_manifest->assets->gatheredBit) == 0;
}

std::vector<Plant> plantsNear(double range)
{
    std::vector<Plant> found;
    const auto own = standing();
    if (!own)
        return found;
    std::lock_guard lock(g_assetsLock);
    const auto& assets = currentAssets();
    for (std::size_t i = 0; i < assets.size(); ++i) {
        if (!g_manifest->marks[i].gather)
            continue;
        for (const Asset& asset : assets[i])
            if (const auto metres = metresFrom(*own, asset.map, asset.local); metres && *metres <= range)
                found.push_back({asset.id, asset.item});
    }
    return found;
}

std::optional<TreasureMark> treasureMark(const std::string& part, std::uint32_t lot)
{
    if (!g_manifest->treasures)
        return std::nullopt;
    std::uintptr_t row = 0;
    {
        std::lock_guard lock(g_assetsLock);
        lotsRead();
        const auto found = g_lots.find(lot);
        if (found == g_lots.end())
            return std::nullopt;
        row = found->second;
    }
    for (std::size_t i = 0; i < g_manifest->marks.size(); ++i) {
        const xm::memory::MarkLine& mark = g_manifest->marks[i];
        if (mark.treasure && (mark.assets.empty() || named(mark, part)) && kept(row, mark)) {
            TreasureMark found{i, readAs<std::uint32_t>(row + g_manifest->treasures->flag).value_or(0)};
            found.everyTreasure = mark.assets.empty() && mark.filters.empty();
            nameLot(row, found);
            return found;
        }
    }
    return std::nullopt;
}

std::string firstText(int category, std::int32_t from, std::int32_t to)
{
    const Texts& texts = keptTexts(category);
    for (auto found = texts.lower_bound(from); found != texts.end() && found->first < to; ++found)
        if (!xm::memory::unnamed(found->second))
            return xm::narrowed(found->second);
    return {};
}

std::array<double, 3> onPage(const std::array<float, 3>& game)
{
    std::array<double, 3> page{};
    toPage(game.data(), page.data());
    return page;
}

std::vector<TablePlace> tablePlaces()
{
    std::vector<TablePlace> places;
    for (std::size_t line = 0; line < g_manifest->marks.size(); ++line) {
        const auto& table = g_manifest->marks[line].table;
        if (!table)
            continue;
        std::vector<Asset> rows;
        readTablePlaces(line, rows);
        // A row's text (its name=, its region=): "" without, or unnamed.
        const auto textAt = [](const Asset& row, const std::optional<std::uint32_t>& at, const std::vector<int>& categories) {
            const auto id = at ? readAs<std::int32_t>(row.data + *at) : std::nullopt;
            return id ? textOf(categories, *id) : std::string();
        };
        for (const Asset& row : rows) {
            if (table->listed() && !row.done)
                continue; // its flag does not read
            std::string name = table->listed() ? row.name : textAt(row, table->nameAt, table->nameCategories);
            if (table->landmark && name.empty())
                continue; // a landmark is its name
            places.push_back({line, row.map, row.local[0], row.local[1], row.local[2], std::move(name),
                              textAt(row, table->regionAt, table->regionCategories), row.done.value_or(false)});
        }
    }
    return places;
}

void addKill(const PwHost* host, PwPage* page)
{
    host->action(page, "Kill nearby enemies", [](void*) { onGameThread(killNearby); }, nullptr);
    host->describe(page, xm::tr(xm::modules::kKillNearbyLine));
}

void start(const PwHost* host, std::function<bool()> ready, std::function<std::vector<std::array<double, 3>>()> markers)
{
    g_markers = std::move(markers);
    overlay::Source source;
    for (const xm::memory::MarkLine& mark : g_manifest->marks) {
        source.marks.push_back(overlay::markOfLine(mark));
        source.marks.back().mapOnly = mark.table && mark.table->landmark;
    }
    if (g_manifest->mapMarker)
        source.marks.push_back(overlay::mapMarkerMark());
    source.view = view;
    source.points = points;
    source.placeNow = [](std::uintptr_t address) -> std::optional<overlay::Place> {
        const auto place = placeAt(address);
        return place ? std::optional(onPage(*place)) : std::nullopt;
    };
    source.ready = std::move(ready);
    source.widest = [] { return g_manifest->camera && !g_fullWidth ? g_manifest->camera->widest : 0; };
    source.minimap = !g_manifest->worldMaps.empty();
    if (!g_manifest->overlayHides.empty())
        source.hides = [] { // the game's map, its menus: nothing over them
            return std::ranges::any_of(g_manifest->overlayHides, [](const xm::memory::Manifest::OverlayHide& line) {
                const auto byte = valueAt(line.place, xm::memory::Kind::Byte);
                return byte && (*byte >> line.bit & 1u) != 0;
            });
        };
    overlay::start(host, std::move(source));
}

} // namespace marks
