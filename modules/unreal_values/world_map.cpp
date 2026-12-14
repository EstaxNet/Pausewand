// The Map tab of an Unreal game: each tile a texture loaded through the engine (objects::loadAsset, as the artwork
// line's; one already loaded comes back at once), kept from garbage collection, followed down to its Direct3D texture
// and handed to the menu; the character's place read once a second. The page is modules/common/map_page's.

#include "world_map.hpp"

#include "objects.hpp"
#include "core/manifest.hpp"
#include "unreal/calls.hpp"
#include "unreal/holder.hpp"
#include "../common/map_page.hpp"

#include <pausewand.h>

#include <array>
#include <atomic>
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
    if (g_player)
        now.playerLayer = 0;
    now.places = {{}};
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
    source.go = [](std::size_t, const mappage::Place&) {}; // no places on it yet
    mappage::add(host, root, line.label, std::move(source));
}

} // namespace worldmap
