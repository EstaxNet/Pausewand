#include "world_map.hpp"

#include "core/i18n.hpp"
#include "game.hpp"
#include "marks.hpp"
#include "packed.hpp"
#include "cry/pak.hpp"
#include "memory/archives.hpp"
#include "../common/executable_path.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace worldmap {
namespace {

using namespace game;
using Line = xm::memory::Manifest::WorldMap;

constexpr int kTileSide = 256;                           // a tile's pixels each way
constexpr auto kPiecesEvery = std::chrono::seconds(2);   // the pieces obtained and the places read again
constexpr auto kCharacterEvery = std::chrono::milliseconds(100);
constexpr auto kIdle = std::chrono::milliseconds(50);    // the thread's wait when no tile is wanted
constexpr std::size_t kMostWanted = 96;                  // tiles waiting: the oldest let go (scrolled past)
constexpr float kPanStep = 0.15f;                        // of the shown width, per arrow press
constexpr double kZoomStep = 1.25;                       // per + or - press, or wheel notch
constexpr double kLeastZoom = 0.04, kMostZoom = 2.0;     // screen pixels per first-level pixel
constexpr double kFirstZoom = 0.25;
constexpr std::uint32_t kLand = 0xFF2A2A2A;              // under the tiles not drawn yet
constexpr std::uint32_t kPlayerColour = 0xFF3CC8FF, kGraceColour = 0xFF7FD8F0, kOutline = 0xFF000000;
constexpr float kPlayerRadius = 7, kGraceRadius = 3.5f, kOutlineWidth = 2;
constexpr float kPickRadius = 10;     // a click this near a place (menu pixels) picks it
constexpr float kPickedRing = 8;      // the picked place's ring
constexpr std::uint32_t kPickedColour = 0xFFFFFFFF;

struct Point {
    double u = 0, v = 0; // first-level pixels from the bottom left
};

// A +table mark's place on a map: where it is drawn, where it is in the world, and its mark line.
struct Place {
    Point at;
    Where world;
    std::size_t line = 0;
};

// A tile wanted: its picture's key, and what names it.
struct Wanted {
    std::string key;
    std::size_t level = 0;
    std::uint32_t x = 0, y = 0, mask = 0;
};

struct Map {
    const Line* line = nullptr;
    std::string mapByte; // the line's area, as Where gives it
    // Set by the thread once, before `masksRead`: read-only after (the render thread reads them then).
    std::unordered_map<std::uint32_t, std::uint32_t> masks;
    std::atomic<bool> masksRead = false;
    // The view: the render thread's.
    Point centre;
    double zoom = kFirstZoom;
    float shownWidth = 0; // the canvas's width at its last draw: an arrow moves by a share of it
    bool centred = false; // on the character, once it was known
    std::optional<Place> picked; // the place clicked once: clicked again, the character goes there
};

const PwHost* g_pageHost = nullptr;
Character g_character;
std::vector<std::unique_ptr<Map>> g_maps; // made before the pages, never resized after

// Shared between the render thread and the map's thread, under g_lock.
std::mutex g_lock;
std::condition_variable g_wake;
std::deque<std::pair<std::size_t, Wanted>> g_wanted;               // by map index, the newest at the back
std::set<std::string> g_asked;                                      // wanted or being read: asked once
std::unordered_map<std::string, std::vector<std::uint8_t>> g_ready; // read, not a picture yet (the render thread makes it)
std::vector<std::uint32_t> g_obtained;                              // by map: the pieces' bits
std::vector<std::optional<Point>> g_player;                         // by map: where the character is, when on it
std::vector<std::vector<Place>> g_places;                           // by map: the +table marks' places
bool g_started = false;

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

// The pieces each map's player has (their rows' event flags), the sites of grace on it.
void readPieces()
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
    std::vector<std::vector<Place>> places(g_maps.size());
    for (const marks::TablePlace& place : marks::tablePlaces())
        for (std::size_t i = 0; i < g_maps.size(); ++i)
            if (place.map == g_maps[i]->line->area)
                places[i].push_back({pixelOf(*g_maps[i]->line, place.x, place.z), {g_maps[i]->mapByte, place.x, place.y, place.z}, place.line});
    const std::lock_guard lock(g_lock);
    g_obtained = std::move(obtained);
    g_places = std::move(places);
}

void readCharacter()
{
    const auto where = g_character.here();
    std::vector<std::optional<Point>> player(g_maps.size());
    for (std::size_t i = 0; i < g_maps.size(); ++i)
        if (where && where->map == g_maps[i]->mapByte)
            player[i] = pixelOf(*g_maps[i]->line, where->x, where->z);
    const std::lock_guard lock(g_lock);
    g_player = std::move(player);
}

void run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // the game's frames first
    Reader reader;
    reader.folder = xm::modules::executablePath().parent_path();
    if (const std::string failed = reader.archives.open(reader.folder, g_manifest->archives); !failed.empty()) {
        say("map: " + failed);
        return;
    }
    for (const auto& map : g_maps) {
        reader.tiles.push_back(tilesOf(reader, *map->line));
        readMasks(reader, *map);
        map->masksRead = true;
    }
    auto piecesRead = std::chrono::steady_clock::time_point{}, characterRead = piecesRead;
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now - piecesRead >= kPiecesEvery) {
            piecesRead = now;
            readPieces();
        }
        if (now - characterRead >= kCharacterEvery) {
            characterRead = now;
            readCharacter();
        }
        std::pair<std::size_t, Wanted> next;
        {
            std::unique_lock lock(g_lock);
            if (g_wanted.empty())
                g_wake.wait_for(lock, kIdle);
            if (g_wanted.empty())
                continue;
            next = std::move(g_wanted.back()); // the newest: what is on screen now
            g_wanted.pop_back();
        }
        std::vector<std::uint8_t> rgba = readTile(reader, next.first, next.second);
        const std::lock_guard lock(g_lock);
        g_ready[next.second.key] = std::move(rgba); // empty: no such tile, asked no more
    }
}

// ---- The page: the render thread's.

// The tile's picture: made from what the thread read, or asked for; null while it is not there, `pending` set then
// unless the map has no such tile.
void* tilePicture(std::size_t index, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t obtained, bool& pending)
{
    Map& map = *g_maps[index];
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

// The finest level the zoom needs: the coarsest one still at least one tile pixel per screen pixel.
std::size_t levelFor(const Line& line, double zoom)
{
    std::size_t level = 0;
    for (std::size_t k = 0; k < line.levels.size(); ++k)
        if (line.levels[k].scale >= zoom)
            level = k;
    return level;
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

struct View {
    float width, height;
    const Map& map;
    float x(double u) const { return width / 2 + static_cast<float>((u - map.centre.u) * map.zoom); }
    float y(double v) const { return height / 2 - static_cast<float>((v - map.centre.v) * map.zoom); } // v up
};

// The tiles of a level the view shows; false while one is still being read.
bool drawLevel(PwCanvas* canvas, std::size_t index, const View& view, std::size_t level, std::uint32_t obtained)
{
    const Map& map = *g_maps[index];
    const Line::Level& at = map.line->levels[level];
    // The level's pixels and the first level's: level = scale × first + (du, dv).
    const auto firstU = [&](double levelU) { return (levelU - at.du) / at.scale; };
    const auto firstV = [&](double levelV) { return (levelV - at.dv) / at.scale; };
    const double halfWidth = view.width / 2 / map.zoom, halfHeight = view.height / 2 / map.zoom;
    const double left = (map.centre.u - halfWidth) * at.scale + at.du, right = (map.centre.u + halfWidth) * at.scale + at.du;
    const double bottom = (map.centre.v - halfHeight) * at.scale + at.dv, top = (map.centre.v + halfHeight) * at.scale + at.dv;
    bool whole = true;
    for (int y = std::max(0, static_cast<int>(std::floor(bottom / kTileSide))); y <= static_cast<int>(std::floor(top / kTileSide)); ++y)
        for (int x = std::max(0, static_cast<int>(std::floor(left / kTileSide))); x <= static_cast<int>(std::floor(right / kTileSide)); ++x) {
            bool pending = false;
            void* picture = tilePicture(index, level, x, y, obtained, pending);
            const float x0 = view.x(firstU(x * kTileSide)), x1 = view.x(firstU((x + 1) * kTileSide));
            const float y0 = view.y(firstV((y + 1) * kTileSide)), y1 = view.y(firstV(y * kTileSide));
            if (pending || (picture && !g_pageHost->drawImage(canvas, picture, x0, y0, x1, y1, 0, 0, 1, 1, 0xFFFFFFFF)))
                whole = false;
        }
    return whole;
}

// While the map is read: the menu's own loading view over it.
void drawLoading(PwCanvas* canvas)
{
    if (PW_HAS(g_pageHost, drawLoading))
        g_pageHost->drawLoading(canvas, xm::tr("Loading the map"));
}

// A click at (x, y) on the canvas: the place nearest within `radius` picked, or, already picked, the character sent
// there (on the worker) when it stands on this map; a click elsewhere drops the pick.
void pick(Map& map, const View& view, const std::vector<Place>& places, float x, float y, float radius, bool onThisMap)
{
    const Place* nearest = nullptr;
    float best = radius;
    for (const Place& place : places)
        if (const float distance = std::hypot(view.x(place.at.u) - x, view.y(place.at.v) - y); distance <= best) {
            best = distance;
            nearest = &place;
        }
    if (!nearest) {
        map.picked.reset();
        return;
    }
    const bool again = map.picked && map.picked->world.x == nearest->world.x && map.picked->world.z == nearest->world.z;
    if (!again) {
        map.picked = *nearest;
        g_pageHost->notify(xm::tr("Click it again to teleport there"));
        return;
    }
    map.picked.reset();
    const Where target = nearest->world;
    const std::string name = g_manifest->marks[nearest->line].label;
    if (!onThisMap) { // its coordinates are this map's: from another, the move would be wrong
        g_pageHost->notify(xm::trf("{} is on another map ({})", xm::tr(name.c_str()), map.mapByte).c_str());
        return;
    }
    g_character.onWorker([target, name] {
        std::string why;
        if (g_character.go(target, why))
            g_pageHost->notify(xm::trf("Teleported: {}", xm::tr(name.c_str())).c_str());
        else
            g_pageHost->notify(xm::trf("Could not go to {}", xm::tr(name.c_str())).c_str());
    });
}

void draw(PwCanvas* canvas, void* user)
{
    const std::size_t index = reinterpret_cast<std::size_t>(user);
    Map& map = *g_maps[index];
    float width = 0, height = 0, scale = 1;
    g_pageHost->canvasInfo(canvas, &width, &height, &scale);
    map.shownWidth = width;
    float pointerX = 0, pointerY = 0;
    int clicks = 0, wheel = 0;
    g_pageHost->canvasPointer(canvas, &pointerX, &pointerY, &clicks, &wheel);
    map.zoom = std::clamp(map.zoom * std::pow(kZoomStep, wheel), kLeastZoom, kMostZoom);
    std::uint32_t obtained = 0;
    std::optional<Point> player;
    std::vector<Place> places;
    {
        const std::lock_guard lock(g_lock);
        if (!g_started) {
            g_started = true;
            std::thread(run).detach();
        }
        obtained = index < g_obtained.size() ? g_obtained[index] : 0;
        player = index < g_player.size() ? g_player[index] : std::nullopt;
        places = index < g_places.size() ? g_places[index] : std::vector<Place>{};
    }
    g_pageHost->drawRect(canvas, 0, 0, width, height, kLand, 0, 0);
    if (!map.masksRead) {
        drawLoading(canvas);
        return;
    }
    if (!map.centred) { // on the character, else the map's middle until it is known
        map.centre = player.value_or(middleOf(map));
        map.centred = player.has_value();
    }
    const View view{width, height, map};
    const std::size_t level = levelFor(*map.line, map.zoom), coarsest = map.line->levels.size() - 1;
    if (level != coarsest) // under the finer tiles while they are read
        drawLevel(canvas, index, view, coarsest, obtained);
    const bool whole = drawLevel(canvas, index, view, level, obtained);
    for (const Place& place : places)
        g_pageHost->drawCircle(canvas, view.x(place.at.u), view.y(place.at.v), kGraceRadius * scale, kGraceColour, 0);
    if (clicks & 1)
        pick(map, view, places, pointerX, pointerY, kPickRadius * scale, player.has_value());
    if (map.picked)
        g_pageHost->drawCircle(canvas, view.x(map.picked->at.u), view.y(map.picked->at.v), kPickedRing * scale, kPickedColour, kOutlineWidth * scale);
    if (player) {
        g_pageHost->drawCircle(canvas, view.x(player->u), view.y(player->v), (kPlayerRadius + kOutlineWidth) * scale, kOutline, 0);
        g_pageHost->drawCircle(canvas, view.x(player->u), view.y(player->v), kPlayerRadius * scale, kPlayerColour, 0);
    }
    if (!whole)
        drawLoading(canvas);
}

void nav(int key, void* user)
{
    Map& map = *g_maps[reinterpret_cast<std::size_t>(user)];
    const double step = kPanStep * map.shownWidth / map.zoom;
    switch (key) {
    case PW_NAV_LEFT: map.centre.u -= step; break;
    case PW_NAV_RIGHT: map.centre.u += step; break;
    case PW_NAV_UP: map.centre.v += step; break;
    case PW_NAV_DOWN: map.centre.v -= step; break;
    case PW_NAV_MORE: map.zoom = std::min(map.zoom * kZoomStep, kMostZoom); break;
    case PW_NAV_LESS: map.zoom = std::max(map.zoom / kZoomStep, kLeastZoom); break;
    case PW_NAV_SELECT: { // back to the character
        const std::lock_guard lock(g_lock);
        const std::size_t index = reinterpret_cast<std::size_t>(user);
        if (index < g_player.size() && g_player[index])
            map.centre = *g_player[index];
        break;
    }
    default: break;
    }
}

} // namespace

void add(const PwHost* host, PwPage* parent, Character character)
{
    if (g_manifest->worldMaps.empty() || !PW_HAS(host, canvasPage))
        return;
    g_pageHost = host;
    g_character = std::move(character);
    for (const Line& line : g_manifest->worldMaps) {
        auto map = std::make_unique<Map>();
        map->line = &line;
        map->mapByte = std::format("{:02X}", line.area);
        g_maps.push_back(std::move(map));
    }
    for (std::size_t i = 0; i < g_maps.size(); ++i)
        if (PwPage* page = host->canvasPage(parent, g_maps[i]->line->label.c_str(), draw, nav, reinterpret_cast<void*>(i)))
            host->decorate(page, "map", "");
}

} // namespace worldmap
