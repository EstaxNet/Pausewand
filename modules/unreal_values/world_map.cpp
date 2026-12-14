// The Map tab of an Unreal game: each tile a texture loaded through the engine (objects::loadAsset, as the artwork
// line's; one already loaded comes back at once), kept from garbage collection, followed down to its Direct3D texture
// and handed to the menu; the character's place read once a second. With mapplaces, the places of a DataTable's rows,
// read once the world is in, gone to by the game's own travel (maptravel: an actor spawned with the row's name) or by
// K2_SetActorLocation (positions::goTo). The page is modules/common/map_page's.

#include "world_map.hpp"

#include "objects.hpp"
#include "positions.hpp"
#include "core/i18n.hpp"
#include "core/manifest.hpp"
#include "unreal/calls.hpp"
#include "unreal/holder.hpp"
#include "../common/map_page.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace worldmap {
namespace {

constexpr int kMostTries = 30;           // passes a loaded texture may take to get its Direct3D texture
constexpr std::size_t kLoadsPerPass = 12; // tiles loaded in one holder pass (about 20 a second): the game's frame first

const PwHost* g_host = nullptr;
xm::unreal::Holder* g_holder = nullptr;
xm::ManifestWorldMap g_line;

// A tile: asked, then loaded (its texture), then shown (its Direct3D texture); or none (no such texture).
struct Tile {
    enum class State { Unasked, Asked, Shown, None } state = State::Unasked;
    std::uintptr_t texture = 0, native = 0;
    int tries = 0;
};
std::mutex g_lock;                         // guards the tiles, the character's point and the queue below
std::vector<Tile> g_tiles;                 // by row from the top, then column
std::vector<std::size_t> g_waiting;        // tiles asked, not shown yet
std::optional<mappage::Point> g_player;    // where the character is on the picture
std::vector<mappage::Place> g_places;      // the mapplace rows found, their names in English (translated when shown)
std::vector<std::string> g_placeRows;      // each place's row name, for the game's own travel (maptravel)
bool g_placesRead = false;                 // the table read (the holder's thread only)
std::atomic<bool> g_passQueued = false;    // one tiles pass at a time

// The tile's texture path: {x} its column, {y} its row from the top.
std::string pathOf(int column, int row)
{
    std::string path = g_line.path;
    for (const auto& [field, value] : {std::pair{std::string("{x}"), column}, std::pair{std::string("{y}"), row}})
        for (std::size_t at = path.find(field); at != std::string::npos; at = path.find(field, at))
            path.replace(at, field.size(), std::to_string(value));
    return path;
}

// The holder's thread: a few waiting tiles loaded and followed down to Direct3D; asked again while some wait.
void tilesPass(const xm::unreal::Reader& ue)
{
    std::vector<std::size_t> waiting;
    {
        const std::lock_guard lock(g_lock);
        waiting = g_waiting;
    }
    std::size_t loads = 0;
    for (auto it = waiting.rbegin(); it != waiting.rend(); ++it) { // the newest first: what is on screen now
        const std::size_t index = *it;
        Tile tile;
        {
            const std::lock_guard lock(g_lock);
            tile = g_tiles[index];
        }
        const int column = static_cast<int>(index % g_line.columns), row = static_cast<int>(index / g_line.columns);
        if (!tile.texture) {
            if (loads >= kLoadsPerPass || !calls::worldSettled(ue))
                continue; // later: loadAsset refuses during a travel
            ++loads;
            const std::string path = pathOf(column, row);
            tile.texture = objects::loadAsset(ue, *g_host, path, false); // one already loaded comes back at once
            if (tile.texture)
                calls::keep(ue, tile.texture);
            else
                g_host->log(g_host, ("map: cannot load " + path).c_str());
        }
        if (tile.texture)
            tile.native = objects::nativeOf(*g_host, tile.texture, g_line.offsets);
        if (tile.native)
            g_host->keep(reinterpret_cast<void*>(tile.native));
        const bool done = !tile.texture || tile.native || ++tile.tries >= kMostTries;
        tile.state = tile.native ? Tile::State::Shown : done ? Tile::State::None : Tile::State::Asked;
        const std::lock_guard lock(g_lock);
        g_tiles[index] = tile;
        if (done)
            std::erase(g_waiting, index);
    }
}

// A tiles pass asked of the holder, unless one is waiting.
void askPass()
{
    if (g_passQueued.exchange(true))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t) {
        tilesPass(ue);
        g_passQueued = false;
        const std::lock_guard lock(g_lock);
        if (!g_waiting.empty())
            askPass();
    });
}

// A world place on the picture, in pixels from its bottom left.
mappage::Point pointOf(const std::array<double, 3>& place)
{
    const auto axis = [&](char name, int sign) { return sign * (name == 'X' ? place[0] : place[1]); };
    return {(axis(g_line.rightAxis, g_line.rightSign) - g_line.left) * g_line.scale,
            (axis(g_line.upAxis, g_line.upSign) - g_line.bottom) * g_line.scale};
}

// A row's place: its field an FTransform (its translation after the rotation's quaternion) or an FVector, of floats
// (UE4) or doubles (UE5).
std::optional<std::array<double, 3>> placeIn(std::uintptr_t row, const xm::unreal::Field& field)
{
    struct Layout {
        std::int32_t size, translation;
        bool doubles;
    };
    constexpr Layout kLayouts[] = {{48, 16, false}, {96, 32, true}, {12, 0, false}, {24, 0, true}};
    for (const Layout& layout : kLayouts) {
        if (field.size != layout.size)
            continue;
        std::array<double, 3> place{};
        for (std::size_t i = 0; i < 3; ++i) {
            const std::uintptr_t at = row + field.offset + layout.translation + i * (layout.doubles ? 8 : 4);
            if (layout.doubles) {
                if (!g_host->read(at, &place[i], 8))
                    return std::nullopt;
            } else {
                float f = 0;
                if (!g_host->read(at, &f, 4))
                    return std::nullopt;
                place[i] = f;
            }
        }
        return place;
    }
    return std::nullopt;
}

// The holder's thread, once the world is in: the mapplace rows of the mapplaces table, with their place. Said once
// in the log when the table or its field cannot be read.
void readPlaces(const xm::unreal::Reader& ue)
{
    g_placesRead = true;
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, g_line.placesTable, false);
    const std::uintptr_t structAt = table ? objects::fieldAddress(ue, *g_host, table, "RowStruct") : 0;
    std::uintptr_t rowStruct = 0;
    if (structAt)
        g_host->read(structAt, &rowStruct, sizeof rowStruct);
    const auto field = rowStruct ? objects::fieldOf(ue, rowStruct, g_line.placesField) : std::nullopt;
    // Only a place's structures: another of the same size (an FRotator, an FText) would give places anywhere.
    const std::string kind = field && field->type == "StructProperty" && field->structure ? ue.nameOf(field->structure) : "";
    if (kind != "Transform" && kind != "Vector") {
        g_host->log(g_host, ("map: no Transform or Vector field " + g_line.placesField + " in the rows of " + g_line.placesTable).c_str());
        return;
    }
    std::vector<mappage::Place> places;
    std::vector<std::string> rows;
    for (const objects::TableRow& row : objects::tableRows(ue, *g_host, table)) {
        const auto shown = std::ranges::find(g_line.places, row.name, &std::pair<std::string, std::string>::first);
        const auto place = shown == g_line.places.end() ? std::nullopt : placeIn(row.row, *field);
        if (place) {
            places.push_back({pointOf(*place), (*place)[0], (*place)[1], (*place)[2], true, shown->second});
            rows.push_back(row.name);
        }
    }
    g_host->log(g_host, std::format("map: {} places of {}", places.size(), g_line.places.size()).c_str());
    const std::lock_guard lock(g_lock);
    g_places = std::move(places);
    g_placeRows = std::move(rows);
}

// Calls `name` on `object` with calls::fillParams' words; the object it returns, 1 when it returns none, 0 on failure
// or a null object returned (said in `why`). The holder's thread.
std::uintptr_t callOn(const xm::unreal::Reader& ue, std::uintptr_t object, const char* name, const std::vector<std::string>& args,
                      std::string& why)
{
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0;
    if (!function) {
        why = std::format("{} not found", name);
        return 0;
    }
    const auto read = [](std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); };
    std::vector<std::uint8_t> params;
    why = calls::fillParams(ue, read, function, args, params);
    if (why.empty())
        why = calls::call(object, function, params.data());
    if (!why.empty()) {
        why = std::format("{}: {}", name, why);
        return 0;
    }
    for (const xm::unreal::Field& f : ue.fields(function))
        if (f.flags & xm::unreal::kReturnParm && f.size == 8) {
            std::uintptr_t returned = 0;
            std::memcpy(&returned, params.data() + f.offset, 8);
            if (!returned)
                why = std::format("{} returned none", name);
            return returned;
        }
    return 1;
}

// The game's own travel to a place's row (maptravel), as its map's buttons do it: an actor of the travel class spawned,
// its string field set to the row's name before it begins; the actor loads the place's levels, then moves the character
// there. "" once spawned, or why not. The holder's thread.
std::string travel(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::string& row)
{
    const std::uintptr_t actorClass = g_line.travelClass.starts_with('/') ? objects::loadAsset(ue, *g_host, g_line.travelClass, true)
                                                                          : ue.findClass(g_line.travelClass);
    const std::uintptr_t statics = objects::defaultOf(ue, *g_host, ue.findClass("GameplayStatics"));
    const std::uintptr_t system = objects::defaultOf(ue, *g_host, ue.findClass("KismetSystemLibrary"));
    if (!actorClass || !statics || !system)
        return actorClass ? "no GameplayStatics or KismetSystemLibrary" : "no class " + g_line.travelClass;
    // An identity transform as the spawn's parameter takes it: rotation (0, 0, 0, 1), translation, scale (1, 1, 1),
    // each four floats (Unreal 4) or doubles (Unreal 5).
    std::int32_t size = 0;
    for (const xm::unreal::Field& f : ue.fields(calls::findFunction(ue, ue.classOf(statics), "BeginDeferredActorSpawnFromClass")))
        if (f.name == "SpawnTransform")
            size = f.size;
    if (size != 48 && size != 96)
        return std::format("a spawn transform of {} bytes", size);
    std::string transform = "hex:";
    for (const double value : {0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0}) {
        std::uint8_t bytes[8] = {};
        const float narrow = static_cast<float>(value);
        size == 96 ? std::memcpy(bytes, &value, 8) : std::memcpy(bytes, &narrow, 4);
        for (int i = 0; i < size / 12; ++i)
            transform += std::format("{:02X}", bytes[i]);
    }
    std::string why;
    constexpr const char* kClassDefault = "0"; // the collision handling the game's own map buttons give (its class's)
    const std::uintptr_t actor = callOn(ue, statics, "BeginDeferredActorSpawnFromClass",
                                        {std::format("{:X}", pawn), std::format("{:X}", actorClass), transform, kClassDefault}, why);
    if (!actor)
        return why;
    if (!callOn(ue, system, "SetStringPropertyByName", {std::format("{:X}", actor), "name:" + g_line.travelField, "text:" + row}, why) ||
        !callOn(ue, statics, "FinishSpawningActor", {std::format("{:X}", actor), transform}, why)) {
        std::string ignored;
        callOn(ue, actor, "K2_DestroyActor", {}, ignored); // not left half made
        return why;
    }
    return {};
}

// A place clicked twice: the game's own travel there (maptravel), else the character moved there at once, on the
// holder's thread.
void go(std::size_t, const mappage::Place& place)
{
    std::string row;
    {
        const std::lock_guard lock(g_lock);
        for (std::size_t i = 0; i < g_places.size() && i < g_placeRows.size(); ++i)
            if (g_places[i].x == place.x && g_places[i].y == place.y && g_places[i].z == place.z)
                row = g_placeRows[i];
    }
    // The game's travel loads the place's levels, the game held meanwhile (seen up to 50 s for a far place): the menu,
    // open over it, would show a game seemingly frozen. Closed, as the game's own map closes.
    const bool travelling = !g_line.travelClass.empty() && !row.empty();
    if (travelling)
        g_host->play("x");
    g_holder->run([at = std::array{place.x, place.y, place.z}, name = place.name, row, travelling](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        std::string why;
        bool gone = false;
        if (travelling) {
            why = positions::leaving(ue, pawn, at, [&] { return travel(ue, pawn, row); });
            gone = why.empty();
        } else {
            gone = positions::goTo(ue, pawn, at, why);
        }
        if (!gone)
            g_host->log(g_host, ("map: teleport to " + name + ": " + why).c_str());
        mappage::sayGone(name, gone);
    });
}

// ---- The page's source: the render thread's.

void* tile(std::size_t, std::size_t, std::uint32_t x, std::uint32_t y, bool& pending)
{
    if (x >= static_cast<std::uint32_t>(g_line.columns) || y >= static_cast<std::uint32_t>(g_line.rows))
        return nullptr;
    const std::size_t index = (g_line.rows - 1 - y) * g_line.columns + x; // the page's rows go up, the textures' down
    const std::lock_guard lock(g_lock);
    Tile& asked = g_tiles[index];
    if (asked.state == Tile::State::Shown)
        return reinterpret_cast<void*>(asked.native);
    if (asked.state == Tile::State::None)
        return nullptr;
    pending = true;
    if (asked.state == Tile::State::Unasked) {
        asked.state = Tile::State::Asked;
        g_waiting.push_back(index);
        askPass();
    }
    return nullptr;
}

mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    mappage::Snapshot now;
    now.player = {g_player};
    if (g_player) {
        now.playerLayer = 0;
        now.playerDirect = true; // one map, no dungeon frames
    }
    now.places = {g_places};
    for (mappage::Place& place : now.places[0])
        place.name = xm::tr(place.name.c_str()); // the language chosen now: the player may change it
    return now;
}

} // namespace

void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const xm::ManifestWorldMap& line)
{
    g_host = host;
    g_holder = &holder;
    g_line = line;
    g_tiles.assign(static_cast<std::size_t>(line.columns) * line.rows, Tile{});
    objects::everySecond(holder, [](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (!g_placesRead && !g_line.placesTable.empty() && calls::worldSettled(ue))
            readPlaces(ue);
        const auto place = objects::placeOf(ue, *g_host, pawn);
        const bool set = place && ((*place)[0] != 0 || (*place)[1] != 0 || (*place)[2] != 0); // all 0: the character not placed yet
        const std::lock_guard lock(g_lock);
        g_player = set ? std::optional(pointOf(*place)) : std::nullopt;
    });
    mappage::Source source;
    source.layers = {{line.label, {{1, 0, 0}}, line.tile, line.tile}};
    source.tile = tile;
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t) {
        return mappage::Point{g_line.columns * g_line.tile / 2.0, g_line.rows * g_line.tile / 2.0};
    };
    source.snapshot = snapshot;
    source.go = go;
    mappage::add(host, root, line.label, std::move(source));
}

} // namespace worldmap
