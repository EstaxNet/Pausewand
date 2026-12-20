#include "world_map.hpp"

#include "core/i18n.hpp"
#include "game.hpp"
#include "catalog.hpp"
#include "marks.hpp"
#include "packed.hpp"
#include "cry/pak.hpp"
#include "memory/archives.hpp"
#include "memory/mapfiles.hpp"
#include "../common/executable_path.hpp"
#include "../common/map_page.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <limits>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <map>
#include <unordered_map>
#include <vector>

namespace worldmap {
namespace {

using namespace game;
using Line = xm::memory::Manifest::WorldMap;

constexpr int kTileSide = 256;                           // a tile's pixels each way
// The n-th kind's colour (ABGR): hues a golden angle apart, so that each new one stands apart from all before it.
std::uint32_t kindColour(std::size_t n)
{
    constexpr double kGolden = 0.618033988749895;
    const double kSaturation = n % 2 ? 0.9 : 0.55, kValue = n % 3 == 2 ? 0.72 : 0.97; // neighbours apart in shade too
    const double hue = std::fmod(0.12 + kGolden * static_cast<double>(n), 1.0) * 6; // from gold
    const int sector = static_cast<int>(hue);
    const double f = hue - sector, p = kValue * (1 - kSaturation), q = kValue * (1 - kSaturation * f), t = kValue * (1 - kSaturation * (1 - f));
    const double rgb[6][3] = {{kValue, t, p}, {q, kValue, p}, {p, kValue, t}, {p, q, kValue}, {t, p, kValue}, {kValue, p, q}};
    const auto byte = [](double v) { return static_cast<std::uint32_t>(std::lround(v * 255)); };
    const auto& [r, g, b] = rgb[sector % 6];
    return 0xFF000000u | byte(b) << 16 | byte(g) << 8 | byte(r);
}
constexpr auto kPiecesEvery = std::chrono::seconds(2);   // the pieces obtained and the places read again
constexpr auto kCharacterEvery = std::chrono::milliseconds(100);
constexpr auto kIdle = std::chrono::milliseconds(50);    // the thread's wait when no tile is wanted
constexpr std::size_t kMostWanted = 96;                  // tiles waiting: the oldest let go (scrolled past)

using mappage::Point;


// A tile wanted: its picture's key, and what names it.
struct Wanted {
    std::string key;
    std::size_t level = 0;
    std::uint32_t x = 0, y = 0, mask = 0;
};

struct Map {
    const Line* line = nullptr;
    // Set by the thread once, before `masksRead`: read-only after (the render thread reads them then).
    std::unordered_map<std::uint32_t, std::uint32_t> masks;
    double width = 0, height = 0; // the finest level's tiles listed, in its pixels: the map's own extent
    std::atomic<bool> masksRead = false;
};

const PwHost* g_pageHost = nullptr;
Character g_character;
std::vector<std::unique_ptr<Map>> g_maps; // the layers, made before the page, never resized after

// Shared between the render thread and the map's thread, under g_lock.
std::mutex g_lock;
std::condition_variable g_wake;
std::deque<std::pair<std::size_t, Wanted>> g_wanted;               // by map index, the newest at the back
std::set<std::string> g_asked;                                      // wanted or being read: asked once
std::unordered_map<std::string, std::vector<std::uint8_t>> g_ready; // read, not a picture yet (the render thread makes it)
std::vector<std::uint32_t> g_obtained;                              // by map: the pieces' bits
std::vector<std::optional<Point>> g_player;                         // by layer: where the character is, when on it
std::optional<std::size_t> g_playerLayer;                           // the layer it is on
std::optional<std::pair<double, double>> g_playerHere;              // the character's raw world x, z (open world only): places nearby world points (enemies)
bool g_playerDirect = false;                                        // on that layer's own map (not through a conversion)
std::vector<std::vector<mappage::Place>> g_places;                  // by map: the +table marks' places
bool g_started = false;
std::map<std::uint32_t, std::uint32_t> g_foeRows; // the map's thread: each character row met in the map files, its AI's
std::vector<Foe> g_foes;                           // named, under g_lock
bool g_foesNamed = false;                          // under g_lock
std::optional<std::uint32_t> g_dungeonArea; // the character's area while it is in a dungeon (a map no line draws)
std::string g_dungeonName;                  // that dungeon's name (a site of grace's in it, else a region), "" none

Point pixelOf(const Line& line, double x, double z)
{
    return {(x - line.x) * line.scale, (z - line.z) * line.scale};
}

// ---- The map's thread: the archives, the masks, the tiles read; the pieces, the character and the places.

struct Reader {
    xm::memory::packed::Archives archives;
    std::filesystem::path folder;
    std::vector<std::unordered_map<std::string, xm::memory::archives::ContainedFile>> tiles; // by map: by name
};

void readMasks(Reader& reader, Map& map)
{
    const Line& line = *map.line;
    const auto bundleFile = reader.archives.read(line.masks);
    const auto bundle = bundleFile ? xm::memory::packed::unpack(reader.folder, *bundleFile) : std::nullopt;
    const auto files = bundle ? xm::memory::archives::containedFiles(*bundle) : std::nullopt;
    const auto* file = files && line.masksFile < files->size() ? &(*files)[line.masksFile] : nullptr;
    if (!file || file->offset + file->size > bundle->size()) {
        say("map " + line.label + ": " + line.masks + " not read");
        return;
    }
    map.masks = xm::memory::archives::tileMasks(
        std::string_view(reinterpret_cast<const char*>(bundle->data()) + file->offset, static_cast<std::size_t>(file->size)));
    say(std::format("map {}: {} tiles' masks", line.label, map.masks.size()));
}

std::unordered_map<std::string, xm::memory::archives::ContainedFile> tilesOf(Reader& reader, const Line& line)
{
    std::unordered_map<std::string, xm::memory::archives::ContainedFile> byName;
    const auto index = reader.archives.read(line.index);
    const auto files = index ? xm::memory::archives::containedFiles(*index) : std::nullopt;
    if (!files) {
        say("map " + line.label + ": " + line.index + " not read");
        return byName;
    }
    for (auto& file : *files)
        byName[file.name.substr(file.name.find_last_of("\\/") + 1)] = file;
    return byName;
}

// A tile's pixels (256 by 256, RGBA); empty when it cannot be read (a tile the map does not have: nothing there).
std::vector<std::uint8_t> readTile(const Reader& reader, std::size_t index, const Wanted& tile)
{
    const Line& line = *g_maps[index]->line;
    const auto found = reader.tiles[index].find(xm::memory::mapTileName(line.name, tile.level, tile.x, tile.y, tile.mask));
    if (found == reader.tiles[index].end())
        return {};
    const auto file = reader.archives.readPart(line.data, found->second.offset, found->second.size);
    const auto texture = file ? xm::memory::packed::unpack(reader.folder, *file) : std::nullopt;
    const auto dds = texture ? xm::memory::archives::firstTexture(*texture) : std::nullopt;
    if (!dds)
        return {};
    int width = 0, height = 0;
    std::string error;
    std::vector<std::uint8_t> rgba =
        xm::cry::decodeDds(std::string_view(reinterpret_cast<const char*>(dds->data()), dds->size()), width, height, error);
    return width == kTileSide && height == kTileSide ? rgba : std::vector<std::uint8_t>{};
}

// A mapframes row: a place in one map and the same place in another.
struct Conversion {
    std::uint32_t from = 0, to = 0;
    float fromAt[3] = {}, toAt[3] = {};
};

// The mapframes line's rows, once the game has its table (none without the line).
std::vector<Conversion> readConversions()
{
    std::vector<Conversion> conversions;
    const auto& line = g_manifest->mapFrames;
    const auto rows = line ? tableRows(line->table) : std::nullopt;
    if (!rows)
        return conversions;
    for (const auto& [id, data] : *rows) {
        Conversion row;
        std::uint8_t from[3] = {}, to[3] = {}; // the map byte, the tile's column and row, as an area int's high to low
        if (!readBytes(data + line->from, from, sizeof(from)) || !readBytes(data + line->to, to, sizeof(to)) ||
            !readBytes(data + line->fromPosition, row.fromAt, sizeof(row.fromAt)) || !readBytes(data + line->toPosition, row.toAt, sizeof(row.toAt)))
            continue;
        const auto areaOf = [](const std::uint8_t* bytes) {
            return std::uint32_t{bytes[0]} << kMapShift | std::uint32_t{bytes[1]} << kColumnShift | std::uint32_t{bytes[2]} << kRowShift;
        };
        row.from = areaOf(from), row.to = areaOf(to);
        conversions.push_back(row);
    }
    return conversions;
}

// A place in a worldmap line's frame: its map byte, x and z from the map's corner, y; and whether it was there already
// (no conversion crossed).
struct Framed {
    std::uint32_t frame = 0;
    double x = 0, y = 0, z = 0;
    bool direct = true;
};

// `place` turned into the frame of a worldmap line: as it is on a tiled frame (its tile's corner added), else through
// the mapframes rows, two hops at most; none when no row leads to one.
std::optional<Framed> framed(const Where& place, const std::vector<Conversion>& conversions, int hops = 0)
{
    constexpr int kMostHops = 2;
    const std::uint32_t map = place.area >> kMapShift;
    if (std::ranges::any_of(g_maps, [&](const auto& layer) { return layer->line->area == map; })) { // a frame itself
        // A tile of level L (the area's last byte: m60_XX_YY_01, _02) is 2^L tiles wide, its column and row counted in
        // its own size, its place around its middle: shifted by half its extra width from a first-level tile's.
        const double size = g_manifest->tile * static_cast<double>(1u << std::min(place.area & kByteMask, 4u));
        const double shift = (size - g_manifest->tile) / 2;
        return Framed{map, place.x + ((place.area >> kColumnShift) & kByteMask) * size + shift, place.y,
                      place.z + ((place.area >> kRowShift) & kByteMask) * size + shift, hops == 0};
    }
    if (hops >= kMostHops)
        return std::nullopt;
    const auto isFrame = [](std::uint32_t area) {
        return std::ranges::any_of(g_maps, [&](const auto& layer) { return layer->line->area == area >> kMapShift; });
    };
    for (const bool straight : {true, false}) // rows straight into a frame first, then those through another map
        for (const Conversion& row : conversions)
            if (row.from == (place.area & ~kByteMask) && isFrame(row.to) == straight) { // the part byte left out
                const Where there{row.to, row.toAt[0] + (place.x - row.fromAt[0]), row.toAt[1] + (place.y - row.fromAt[1]),
                                  row.toAt[2] + (place.z - row.fromAt[2])};
                if (auto found = framed(there, conversions, hops + 1))
                    return found;
            }
    return std::nullopt;
}

// The layer a place of map `original` shows on, once in frame `frame`: the one listing it in only=, else the one of
// that frame without only=.
std::optional<std::size_t> layerOf(std::uint32_t original, std::uint32_t frame)
{
    for (std::size_t i = 0; i < g_maps.size(); ++i)
        if (g_maps[i]->line->area == frame && std::ranges::contains(g_maps[i]->line->only, original))
            return i;
    for (std::size_t i = 0; i < g_maps.size(); ++i)
        if (g_maps[i]->line->area == frame && g_maps[i]->line->only.empty())
            return i;
    return std::nullopt;
}

// ---- The dungeon's plan: a layer past the worldmap lines' (dungeonLayer), shown while the character is in a dungeon
// (a map no line draws): that dungeon's places seen from above in its own frame, the character among them. The game
// draws no map of it: no walls, only the places. Never a teleport there (addPlace); the route guides there.

constexpr double kDungeonScale = 5; // first-level pixels a metre: a room is large enough to tell its things apart

std::size_t dungeonLayer()
{
    return g_maps.size();
}

// A dungeon: its map, column and row (the part left out).
std::uint32_t dungeonOf(std::uint32_t area)
{
    return area >> kRowShift;
}

// A dungeon's place as moves take it: its block's corner added (as Character::here's place is turned into the
// character's own, moveCharacter's frame), its map byte the frame.
Framed inDungeon(const Where& place)
{
    const double size = g_manifest->tile;
    return Framed{place.area >> kMapShift, place.x + ((place.area >> kColumnShift) & kByteMask) * size, place.y,
                  place.z + ((place.area >> kRowShift) & kByteMask) * size, true};
}

// `made` (its name, kind... set) added to the layers it shows on: its worldmap layer (framed), and the dungeon's plan
// when it lies in the character's dungeon.
void addPlace(std::vector<std::vector<mappage::Place>>& places, std::vector<std::vector<std::uint32_t>>& areas, mappage::Place made,
              const Where& where, const std::vector<Conversion>& conversions, const std::optional<std::uint32_t>& dungeon)
{
    const auto there = framed(where, conversions);
    if (const auto layer = there ? layerOf(where.area >> kMapShift, there->frame) : std::nullopt) {
        made.at = pixelOf(*g_maps[*layer]->line, there->x, there->z);
        made.x = there->x, made.y = there->y, made.z = there->z, made.direct = there->direct;
        places[*layer].push_back(made);
        areas[*layer].push_back(where.area);
    }
    if (dungeon && dungeonOf(where.area) == dungeonOf(*dungeon)) {
        const Framed plan = inDungeon(where);
        made.at = {plan.x * kDungeonScale, plan.z * kDungeonScale};
        // Not gone to: the character's place written in a dungeon, the game takes it for the open world's tile there (its
        // area changes, the dungeon unloads): seen 2026-12-14, the character in the dark.
        made.x = plan.x, made.y = plan.y, made.z = plan.z, made.direct = false;
        places[dungeonLayer()].push_back(std::move(made));
        areas[dungeonLayer()].push_back(where.area);
    }
}

// The treasures of every map file the treasurefiles lines name (the map's thread's): their map's area, the treasure, and
// once the lots are loaded, the mark taking it (none: no mark takes it, or not known yet).
struct MapTreasure {
    std::uint32_t area = 0;
    xm::memory::FileTreasure treasure;
    std::optional<marks::TreasureMark> mark;
    bool marked = false;                  // the mark looked for (the lots were loaded)
    std::optional<std::size_t> groupKind; // a catch-all mark's treasure: its item's items line's kind, once the catalog has it
    std::string picture;                  // its item's picture's key, once the catalog has it
};
std::vector<MapTreasure> g_treasures;
std::vector<std::optional<std::size_t>> g_kindOf;          // by mark line: its kind on the page (a +table or +treasure mark)
std::unordered_map<std::string, std::size_t> g_groupKinds; // by items line's label: its kind (a catch-all mark's treasures)

// The map files every treasurefiles line names, each its path and its map's area (none without a treasures or foes line).
std::vector<std::pair<std::string, std::uint32_t>> treasureFiles()
{
    std::vector<std::pair<std::string, std::uint32_t>> names;
    if (g_manifest->treasures || g_manifest->foes)
        for (const xm::memory::TreasureFiles& line : g_manifest->treasureFiles)
            std::ranges::move(xm::memory::treasureFileNames(line), std::back_inserter(names));
    return names;
}

// That map file's treasures added; false when the archives lack it.
bool readTreasures(const Reader& reader, const std::string& path, std::uint32_t area)
{
    const auto file = reader.archives.read(path);
    const auto unpacked = file ? xm::memory::packed::unpack(reader.folder, *file) : std::nullopt;
    if (!unpacked)
        return false;
    if (g_manifest->treasures)
        for (xm::memory::FileTreasure& treasure : xm::memory::fileTreasures(*unpacked, *g_manifest->treasures))
            g_treasures.push_back({area, std::move(treasure)});
    if (g_manifest->foes)
        for (const xm::memory::FileFoe& foe : xm::memory::fileFoes(*unpacked, *g_manifest->foes))
            g_foeRows.try_emplace(foe.npc, foe.think);
    return true;
}

// The characters met named (the foesummon line's names), one per name: its strongest row (a boss's own over a weaker
// one of its kind), a boss by that row's health, or by its weakest one's where a mod raised them all (its soldiers of late
// regions are as strong as a boss); false while the texts or the table are not there yet. The map's thread.
bool nameFoes()
{
    const xm::memory::FoeSummon& line = *g_manifest->foeSummon;
    const auto rows = tableRows(line.npcTable);
    if (!rows)
        return false;
    const std::unordered_map<std::uint64_t, std::uintptr_t> byId(rows->begin(), rows->end());
    std::uint64_t boss = line.boss; // the health a boss starts at: a mod that raises every health raises it as much
    if (const auto scale = byId.find(line.scaleRow); line.scaleLife && scale != byId.end())
        boss = boss * readAs<std::uint32_t>(scale->second + line.lifeAt).value_or(line.scaleLife) / line.scaleLife;
    struct Named {
        Foe foe;
        std::uint32_t most = 0, least = 0; // its rows' health
    };
    std::map<std::string, Named> byName;
    bool anyNamed = false;
    for (const auto& [npc, think] : g_foeRows) {
        const std::uint32_t model = npc / line.modelDivisor;
        const auto from = static_cast<std::int32_t>(line.nameBase + model * line.modelStep);
        std::string name = marks::firstText(line.nameCategory, from, from + static_cast<std::int32_t>(line.modelStep));
        const auto row = byId.find(npc);
        if (name.empty() || row == byId.end())
            continue;
        anyNamed = true;
        const std::uint32_t health = readAs<std::uint32_t>(row->second + line.lifeAt).value_or(0);
        Named& kept = byName.try_emplace(name, Foe{name, false, npc, think}, health, health).first->second;
        if (health > kept.most)
            kept.foe = {name, false, npc, think}, kept.most = health;
        kept.least = std::min(kept.least, health);
    }
    if (!anyNamed && !g_foeRows.empty())
        return false; // the texts not loaded yet (no character met: nothing to wait for)
    std::vector<Foe> named;
    for (auto& [name, each] : byName) {
        each.foe.boss = (boss > line.boss ? each.least : each.most) >= boss;
        named.push_back(std::move(each.foe));
    }
    const std::lock_guard lock(g_lock);
    g_foes = std::move(named);
    g_foesNamed = true;
    return true;
}

// The treasures not taken yet, as places on their layers (a mark's name, the treasures' colour).
// `areas` beside `places`: each place's area int (its map, tile or block, part), for its region.
void treasurePlaces(const std::vector<Conversion>& conversions, std::vector<std::vector<mappage::Place>>& places,
                    std::vector<std::vector<std::uint32_t>>& areas, const std::optional<std::uint32_t>& dungeon)
{
    for (MapTreasure& at : g_treasures) {
        if (!at.marked) {
            at.mark = marks::treasureMark(at.treasure.part, at.treasure.lot);
            // Asked again while none or unnamed: the lots, and the texts naming them, may come later.
            at.marked = at.mark && (!at.mark->name.empty() || !g_manifest->treasures->itemAt);
        }
        // As the overlay: a lot without a flag never says taken, so it is left out; taken, it is kept for the progress.
        const auto taken = at.mark && at.mark->flag != 0 ? marks::flagSet(at.mark->flag) : std::nullopt;
        if (!taken)
            continue; // no mark takes it, no flag, or its flag unread
        if (at.picture.empty() && at.mark->itemCategory >= 0)
            at.picture = catalog::itemPictureKey(at.mark->itemCategory, at.mark->itemId);
        if (!at.groupKind && at.mark->everyTreasure && at.mark->itemCategory >= 0) // its items line's kind, rather than "any"
            if (const auto kind = g_groupKinds.find(catalog::itemGroup(at.mark->itemCategory, at.mark->itemId)); kind != g_groupKinds.end())
                at.groupKind = kind->second;
        const auto& [x, y, z] = at.treasure.position;
        mappage::Place made{{}, 0, 0, 0, false, at.mark->name.empty() ? xm::tr(g_manifest->marks[at.mark->line].label.c_str()) : at.mark->name,
                            at.groupKind.value_or(g_kindOf[at.mark->line].value_or(0)), at.picture, true, *taken};
        addPlace(places, areas, std::move(made), {at.area, x, y, z}, conversions, dungeon);
    }
}

// Whether `map` is one a layer draws (its own, or one its only= lists: an underground), not a dungeon's.
bool layerMap(std::uint32_t map)
{
    return std::ranges::any_of(g_maps, [map](const auto& each) { return each->line->area == map || std::ranges::contains(each->line->only, map); });
}

// Each place's region: a row with its own (a site of grace, region=) keeps it; any other place gets the nearest one's
// on its layer, in a dungeon (a map no layer owns) one of that same dungeon (map and block), in the open world one of it.
void placeRegions(std::vector<std::vector<mappage::Place>>& places, const std::vector<std::vector<std::uint32_t>>& areas)
{
    constexpr unsigned kDungeonShift = kRowShift; // the map and its block: one dungeon
    for (std::size_t i = 0; i < places.size(); ++i) {
        std::vector<std::size_t> regions; // the places saying their region
        for (std::size_t k = 0; k < places[i].size(); ++k)
            if (!places[i][k].region.empty())
                regions.push_back(k);
        for (std::size_t k = 0; k < places[i].size(); ++k) {
            mappage::Place& place = places[i][k];
            if (!place.region.empty())
                continue;
            const bool dungeon = !layerMap(areas[i][k] >> kMapShift);
            double best = std::numeric_limits<double>::max();
            for (const std::size_t n : regions) {
                const bool sameWorld = dungeon ? (areas[i][n] >> kDungeonShift) == (areas[i][k] >> kDungeonShift) : layerMap(areas[i][n] >> kMapShift);
                const double distance = std::hypot(places[i][n].at.u - place.at.u, places[i][n].at.v - place.at.v);
                if (sameWorld && distance < best)
                    best = distance, place.region = places[i][n].region;
            }
        }
    }
}

// The pieces each layer's player has (their rows' event flags), the +table marks' places on it.
void readPieces(const std::vector<Conversion>& conversions)
{
    std::vector<std::uint32_t> obtained(g_maps.size(), 0);
    for (std::size_t i = 0; i < g_maps.size(); ++i) {
        const Line& line = *g_maps[i]->line;
        const auto rows = tableRows(line.table);
        if (!rows)
            continue;
        for (std::size_t bit = 0; bit < line.pieces.size(); ++bit) {
            const auto row = std::ranges::find(*rows, std::uint64_t{line.pieces[bit]}, &std::pair<std::uint64_t, std::uintptr_t>::first);
            const auto flag = row != rows->end() ? readAs<std::uint32_t>(row->second + line.flag) : std::nullopt;
            if (flag && marks::flagSet(*flag).value_or(false))
                obtained[i] |= 1u << bit;
        }
    }
    std::optional<std::uint32_t> dungeon;
    {
        const std::lock_guard lock(g_lock);
        dungeon = g_dungeonArea;
    }
    std::vector<std::vector<mappage::Place>> places(g_maps.size() + 1); // the dungeon's plan last
    std::vector<std::vector<std::uint32_t>> areas(g_maps.size() + 1);   // beside each place: its area int
    std::string dungeonName;
    for (const marks::TablePlace& place : marks::tablePlaces()) {
        mappage::Place made{{}, 0, 0, 0, false, place.name.empty() ? xm::tr(g_manifest->marks[place.line].label.c_str()) : place.name,
                            g_kindOf[place.line].value_or(0)};
        made.region = place.region;
        if (dungeon && dungeonOf(place.area) == dungeonOf(*dungeon) && dungeonName.empty())
            dungeonName = place.name; // its site of grace's name: the dungeon's, as the game says it there
        addPlace(places, areas, std::move(made), {place.area, place.x, place.y, place.z}, conversions, dungeon);
    }
    treasurePlaces(conversions, places, areas, dungeon);
    placeRegions(places, areas);
    if (dungeonName.empty() && !places[dungeonLayer()].empty())
        dungeonName = places[dungeonLayer()].front().region;
    // Uncovered: on a first-level tile the player's pieces draw (its mask meets them); a tile no piece draws (the sea)
    // shows from the start.
    for (std::size_t i = 0; i < g_maps.size(); ++i)
        for (mappage::Place& place : places[i]) {
            const auto x = static_cast<std::int64_t>(std::floor(place.at.u / kTileSide)), y = static_cast<std::int64_t>(std::floor(place.at.v / kTileSide));
            if (x < 0 || y < 0)
                continue;
            const auto mask = g_maps[i]->masks.find(xm::memory::archives::tileId({0, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y)}));
            place.uncovered = mask == g_maps[i]->masks.end() || (mask->second & obtained[i]) != 0;
        }
    const std::lock_guard lock(g_lock);
    g_obtained = std::move(obtained);
    g_places = std::move(places);
    g_dungeonName = std::move(dungeonName);
}

void readCharacter(const std::vector<Conversion>& conversions)
{
    const auto where = g_character.here();
    const auto there = where ? framed(*where, conversions) : std::nullopt;
    auto layer = there ? layerOf(where->area >> kMapShift, there->frame) : std::nullopt;
    std::vector<std::optional<Point>> player(g_maps.size() + 1);
    if (layer) // in a dungeon too: at its entrance on the open world's map
        player[*layer] = pixelOf(*g_maps[*layer]->line, there->x, there->z);
    std::optional<std::uint32_t> dungeon;
    if (where && !layerMap(where->area >> kMapShift)) { // in a dungeon: its plan is the character's layer
        dungeon = where->area;
        const Framed plan = inDungeon(*where);
        player[dungeonLayer()] = Point{plan.x * kDungeonScale, plan.z * kDungeonScale};
        layer = dungeonLayer();
    }
    const std::lock_guard lock(g_lock);
    g_player = std::move(player);
    g_playerLayer = layer;
    // The raw world x, z, to place nearby world points (enemies) relative to the character; open world only (a dungeon's
    // entities are in its own frame, and framed() is additive within one frame, so the raw delta * scale is exact there).
    g_playerHere = (!dungeon && where) ? std::optional{std::pair{where->x, where->z}} : std::nullopt;
    g_playerDirect = !dungeon && there && there->direct;
    g_dungeonArea = dungeon;
}

void run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // the game's frames first
    Reader reader;
    reader.folder = xm::modules::executablePath().parent_path();
    if (const std::string failed = reader.archives.open(reader.folder, g_manifest->archives); !failed.empty()) {
        say("map: " + failed);
        const std::lock_guard lock(g_lock);
        g_foesNamed = true; // none will come: the Summon page stops waiting for them
        return;
    }
    for (const auto& map : g_maps) {
        reader.tiles.push_back(tilesOf(reader, *map->line));
        readMasks(reader, *map);
        std::uint32_t columns = 0, rows = 0; // the finest level's highest column and row listed, plus one
        for (const auto& [id, mask] : map->masks)
            if (const auto tile = xm::memory::archives::tileOf(id); tile.level == 0)
                columns = std::max(columns, tile.x + 1), rows = std::max(rows, tile.y + 1);
        map->width = static_cast<double>(columns) * kTileSide, map->height = static_cast<double>(rows) * kTileSide;
        map->masksRead = true;
    }
    // The treasures' map files read one at a time when no tile is wanted: the map and the character first.
    const auto treasureNames = treasureFiles();
    std::size_t treasureFile = 0, treasureFilesRead = 0;
    bool foesNamed = false;
    auto foesTried = std::chrono::steady_clock::time_point{};
    auto piecesRead = std::chrono::steady_clock::time_point{}, characterRead = piecesRead;
    std::vector<Conversion> conversions; // read again until the game has the table
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (!g_maps.empty() && now - piecesRead >= kPiecesEvery) { // without worldmap lines, only the foes are read
            piecesRead = now;
            if (conversions.empty())
                conversions = readConversions();
            readPieces(conversions);
        }
        if (!g_maps.empty() && now - characterRead >= kCharacterEvery) {
            characterRead = now;
            readCharacter(conversions);
        }
        std::pair<std::size_t, Wanted> next;
        bool idle = false;
        {
            std::unique_lock lock(g_lock);
            if (g_wanted.empty() && treasureFile == treasureNames.size())
                g_wake.wait_for(lock, kIdle);
            idle = g_wanted.empty();
            if (!idle) {
                next = std::move(g_wanted.back()); // the newest: what is on screen now
                g_wanted.pop_back();
            }
        }
        if (idle) {
            if (treasureFile < treasureNames.size()) {
                const auto& [path, area] = treasureNames[treasureFile];
                treasureFilesRead += readTreasures(reader, path, area);
                if (++treasureFile == treasureNames.size())
                    say(std::format("map: {} treasures, {} characters in {} map files", g_treasures.size(), g_foeRows.size(), treasureFilesRead));
            } else if (g_manifest->foeSummon && !foesNamed && now - foesTried >= kPiecesEvery) {
                foesTried = now;
                foesNamed = nameFoes();
            }
            continue;
        }
        std::vector<std::uint8_t> rgba = readTile(reader, next.first, next.second);
        const std::lock_guard lock(g_lock);
        g_ready[next.second.key] = std::move(rgba); // empty: no such tile, asked no more
    }
}

// ---- The page's source: the render thread's.

// The tile's picture: made from what the thread read, or asked for; null while it is not there, `pending` set then
// unless the map has no such tile.
void* tilePicture(std::size_t index, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending)
{
    if (index == dungeonLayer())
        return nullptr; // the dungeon's plan: no picture, the places alone
    Map& map = *g_maps[index];
    // A coarser level's tile starting beyond the finest level's extent: the game's files have some (a column right of
    // the map at the coarsest level), its own map never shows them.
    if (const auto& at = map.line->levels[level]; level > 0 && map.width > 0 &&
        ((x * kTileSide - at.du) / at.scale >= map.width || (y * kTileSide - at.dv) / at.scale >= map.height))
        return nullptr;
    std::uint32_t obtained = 0;
    {
        const std::lock_guard lock(g_lock);
        obtained = index < g_obtained.size() ? g_obtained[index] : 0;
    }
    const auto mask = map.masks.find(xm::memory::archives::tileId({static_cast<std::uint32_t>(level), x, y}));
    const std::uint32_t bits = mask != map.masks.end() ? obtained & mask->second : 0;
    const std::string key = std::format("map{}:{}:{}:{}:{:x}", index, level, x, y, bits);
    if (void* made = g_pageHost->picture(key.c_str(), nullptr, 0, 0))
        return made;
    const std::lock_guard lock(g_lock);
    if (const auto ready = g_ready.find(key); ready != g_ready.end()) {
        void* made = ready->second.empty() ? nullptr : g_pageHost->picture(key.c_str(), ready->second.data(), kTileSide, kTileSide);
        if (made)
            g_ready.erase(ready); // its pixels are the host's now; an empty one stays: no such tile
        return made;
    }
    pending = true;
    if (g_asked.insert(key).second) {
        g_wanted.emplace_back(index, Wanted{key, level, x, y, bits});
        if (g_wanted.size() > kMostWanted) {
            g_asked.erase(g_wanted.front().second.key);
            g_wanted.pop_front();
        }
        g_wake.notify_one();
    }
    return nullptr;
}

// The middle of the coarsest level's tiles listed in the masks, in first-level pixels.
Point middleOf(const Map& map)
{
    const std::size_t coarsest = map.line->levels.size() - 1;
    std::uint32_t most = 0; // the highest column or row listed
    for (const auto& [id, mask] : map.masks)
        if (const auto tile = xm::memory::archives::tileOf(id); tile.level == coarsest)
            most = std::max({most, tile.x, tile.y});
    const auto& level = map.line->levels[coarsest];
    const double side = (most + 1) * kTileSide; // in the coarsest level's pixels
    return {(side / 2 - level.du) / level.scale, (side / 2 - level.dv) / level.scale};
}

// The map's thread, started the first time. Under g_lock.
void startOnce()
{
    if (!g_started) {
        g_started = true;
        std::thread(run).detach();
    }
}

// What the page shows now; the map's thread started the first time.
mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    startOnce();
    std::vector<std::string> names(g_maps.size() + 1);
    names[dungeonLayer()] = g_dungeonName;
    return {g_player, g_playerLayer, g_playerDirect, g_places, std::move(names)};
}

// A place clicked twice: the character moved there on the worker, in the layer's map.
// The map a layer's places are moved in: its line's, the dungeon's the character is in for the plan; none out of it.
std::optional<std::uint32_t> mapOf(std::size_t layer)
{
    if (layer < g_maps.size())
        return g_maps[layer]->line->area;
    const std::lock_guard lock(g_lock);
    return g_dungeonArea ? std::optional(*g_dungeonArea >> kMapShift) : std::nullopt;
}

void go(std::size_t layer, const mappage::Place& place)
{
    const auto map = mapOf(layer);
    if (!map)
        return;
    const Where target{*map << kMapShift, place.x, place.y, place.z};
    const std::string name = place.name;
    g_character.onWorker([target, name] {
        std::string why;
        mappage::sayGone(name, g_character.go(target, why));
    });
}

} // namespace

std::vector<Foe> foes(bool& complete)
{
    const std::lock_guard lock(g_lock);
    startOnce(); // without a Map tab too: the thread then reads the map files' foes alone
    complete = g_foesNamed;
    return g_foes;
}

void add(const PwHost* host, PwPage* parent, Character character)
{
    if (g_manifest->worldMaps.empty())
        return;
    g_pageHost = host;
    g_character = std::move(character);
    mappage::Source source;
    for (const Line& line : g_manifest->worldMaps) {
        auto map = std::make_unique<Map>();
        map->line = &line;
        g_maps.push_back(std::move(map));
        mappage::Layer layer{line.label, {}, kTileSide, kTileSide};
        for (const auto& level : line.levels)
            layer.levels.push_back({level.scale, level.du, level.dv});
        source.layers.push_back(std::move(layer));
    }
    // A kind per mark line placing things on the map (its sites of grace, its treasures' categories), in its order.
    g_kindOf.assign(g_manifest->marks.size(), std::nullopt);
    for (std::size_t i = 0; i < g_manifest->marks.size(); ++i) {
        const xm::memory::MarkLine& mark = g_manifest->marks[i];
        const bool placed = mark.table || (mark.treasure && !g_manifest->treasureFiles.empty());
        if (!placed)
            continue;
        g_kindOf[i] = source.kinds.size();
        source.kinds.push_back({mark.label, kindColour(source.kinds.size()), mark.table.has_value(), mark.icon, // a table's rows: travel points
                                mark.table ? "Travel" : "Treasures", !mark.table}); // treasures say when they are taken
    }
    // Then a kind per items line, for the treasures a catch-all mark takes (its item's line: crafting materials...).
    for (const xm::memory::ItemGroup& group : g_manifest->treasureFiles.empty() ? std::vector<xm::memory::ItemGroup>{} : g_manifest->items)
        if (g_groupKinds.try_emplace(group.group, source.kinds.size()).second)
            source.kinds.push_back({group.group, kindColour(source.kinds.size()), false, group.mapIcon.empty() ? "bag" : group.mapIcon, "Items", true});
    source.picture = catalog::itemPicture;
    source.uncovers = true; // the pieces of the map the player has
    source.tile = tilePicture;
    source.layers.push_back({"Dungeon", {{1, 0, 0}}, kTileSide, kTileSide, true, 1.0}); // dungeonLayer(): only while in one
    source.ready = [](std::size_t index) { return index == dungeonLayer() || g_maps[index]->masksRead.load(); };
    source.middle = [](std::size_t index) { return index == dungeonLayer() ? Point{} : middleOf(*g_maps[index]); };
    source.snapshot = snapshot;
    source.playerNow = []() -> std::optional<mappage::Here> { // the minimap's: no places copied, one lock for a consistent frame
        const std::lock_guard lock(g_lock);
        startOnce();
        if (!g_playerLayer || *g_playerLayer >= g_player.size() || !g_player[*g_playerLayer])
            return std::nullopt;
        mappage::Here here{*g_playerLayer, *g_player[*g_playerLayer], 0, 0, 0};
        if (*g_playerLayer < g_maps.size() && g_playerHere) { // open world: nearby world points (enemies) can be placed
            here.worldX = g_playerHere->first;
            here.worldZ = g_playerHere->second;
            here.scale = g_maps[*g_playerLayer]->line->scale;
        }
        return here;
    };
    source.go = go;
    source.guide = [](std::size_t layer, const mappage::Place& place) -> std::optional<std::array<double, 3>> {
        const auto map = mapOf(layer);
        if (!map)
            return std::nullopt;
        if (layer == dungeonLayer()) { // a stop of another dungeon's plan (its map byte may be this one's): no way to it
            const std::lock_guard lock(g_lock);
            if (layer >= g_places.size() || std::ranges::none_of(g_places[layer], [&](const mappage::Place& p) { return p.x == place.x && p.z == place.z; }))
                return std::nullopt;
        }
        return g_character.seen(Where{*map << kMapShift, place.x, place.y, place.z});
    };
    mappage::add(host, parent, g_maps.front()->line->label, std::move(source)); // the first layer names it
}

} // namespace worldmap
