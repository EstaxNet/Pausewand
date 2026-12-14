// The Map tab of a REDengine 3 game: each layer's tiles (<prefix>level<L>\tile<x>x<y>.jpg, 2^L each way, y up) read
// from the texture cache by the shared loader; the character's place asked of the module's worker a few times a second,
// placed on the world's square (its size centred on the origin); the places of each world's map pins (its fast travel
// points), read once on the map's thread, named in the game's texts, gone to by the teleport line within the world.

#include "world_map.hpp"

#include "red3/files.hpp"
#include "red3/manifest.hpp"
#include "../common/executable_path.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"

#include <pausewand.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <format>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace worldmap {
namespace {

using xm::modules::besideExecutable;

using Line = xm::red3::WorldMap;

constexpr auto kCharacterEvery = std::chrono::milliseconds(250);

const PwHost* g_host = nullptr;
Character g_character;
const std::vector<Line>* g_lines = nullptr; // the manifest's, alive as long as the game
std::optional<maptiles::Loader> g_loader;

std::mutex g_lock;                                              // guards the character's point and the places
std::optional<std::pair<std::size_t, mappage::Point>> g_player; // its layer and point
std::vector<std::vector<mappage::Place>> g_places;              // by layer
bool g_started = false;                                         // the render thread's
std::atomic<bool> g_askedWhere = false;                         // a character read waiting on the worker

// The first level's side in pixels: the most detailed level's tiles.
double sideOf(const Line& line)
{
    return std::ldexp(static_cast<double>(line.tile), line.highest);
}

mappage::Point pointOf(const Line& line, double x, double y)
{
    const double side = sideOf(line);
    return {(x / line.size + 0.5) * side, (y / line.size + 0.5) * side};
}

// A tile's pixels for the loader (its thread): the layer's textures indexed the first time.
std::vector<std::uint8_t> readTile(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y)
{
    static std::vector<std::optional<std::unordered_map<std::string, xm::red3::Texture>>> indexes(g_lines->size()); // the loader's thread
    const Line& line = (*g_lines)[layer];
    if (!indexes[layer])
        indexes[layer] = xm::red3::textureIndex(besideExecutable(line.cache), line.prefix);
    const int l = line.highest - static_cast<int>(level); // the page's level 0 is the most detailed
    const auto found = indexes[layer]->find(std::format("level{}\\tile{}x{}.jpg", l, x, y));
    if (found == indexes[layer]->end())
        return {};
    std::string error;
    return xm::red3::texturePixels(besideExecutable(line.cache), found->second, error);
}

// A layer's places: its pins of a travel kind, named by their text (the entity's name without one).
std::vector<mappage::Place> readPlaces(const Line& line, const std::unordered_map<std::uint32_t, std::string>& texts)
{
    std::vector<mappage::Place> places;
    if (line.pinsFile.empty())
        return places;
    const auto files = xm::red3::bundleFiles(besideExecutable(line.pinsBundle), line.pinsFile, "");
    const auto file = std::ranges::find_if(files, [&](const auto& named) { return named.first == line.pinsFile; });
    if (file == files.end()) {
        g_host->log(g_host, ("map: no " + line.pinsFile + " in " + line.pinsBundle).c_str());
        return places;
    }
    for (const xm::red3::MapPin& pin : xm::red3::mapPins(file->second)) {
        if (std::ranges::find(line.travel, pin.type) == line.travel.end())
            continue;
        const auto text = texts.find(xm::red3::keyHash(line.names + pin.name));
        places.push_back({pointOf(line, pin.x, pin.y), pin.x, pin.y, pin.z, true, text != texts.end() ? text->second : pin.name});
    }
    return places;
}

// The places of every layer, then the character's place asked of the module's worker a few times a second.
void run()
{
    std::vector<std::vector<mappage::Place>> places;
    const auto texts = g_character.texts();
    for (const Line& line : *g_lines)
        places.push_back(readPlaces(line, texts));
    {
        const std::lock_guard lock(g_lock);
        g_places = std::move(places);
    }
    for (;; std::this_thread::sleep_for(kCharacterEvery)) {
        if (g_askedWhere.exchange(true))
            continue;
        g_character.onWorker([] {
            const auto where = g_character.here();
            std::optional<std::pair<std::size_t, mappage::Point>> player;
            for (std::size_t i = 0; where && i < g_lines->size(); ++i)
                if ((*g_lines)[i].world == where->world)
                    player = std::pair(i, pointOf((*g_lines)[i], where->x, where->y));
            const std::lock_guard lock(g_lock);
            g_player = player;
            g_askedWhere = false;
        });
    }
}

mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    if (!g_started) {
        g_started = true;
        std::thread(run).detach();
    }
    mappage::Snapshot now;
    now.player.assign(g_lines->size(), std::nullopt);
    now.places = g_places;
    now.places.resize(g_lines->size());
    if (g_player) {
        now.player[g_player->first] = g_player->second;
        now.playerLayer = g_player->first;
        now.playerDirect = true;
    }
    return now;
}

void go(std::size_t layer, const mappage::Place& place)
{
    const Where target{(*g_lines)[layer].world, place.x, place.y, place.z};
    const std::string name = place.name;
    g_character.onWorker([target, name] {
        std::string why;
        mappage::sayGone(name, g_character.go(target, why));
    });
}

} // namespace

void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::red3::WorldMap>& lines)
{
    if (lines.empty())
        return;
    g_host = host;
    g_character = std::move(character);
    g_lines = &lines;
    g_loader.emplace(host, "red3map", lines.front().tile, lines.front().tile,
                     [](std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t) {
                         return readTile(layer, level, x, y);
                     });
    mappage::Source source;
    for (const Line& line : lines) {
        mappage::Layer layer{line.label, {}, line.tile, line.tile};
        for (int l = line.highest; l >= line.lowest; --l) // the most detailed first, each next half the size
            layer.levels.push_back({std::ldexp(1.0, l - line.highest), 0, 0});
        source.layers.push_back(std::move(layer));
    }
    source.tile = [](std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending) {
        const Line& line = (*g_lines)[layer];
        const std::uint32_t count = 1u << (line.highest - static_cast<int>(level));
        return x < count && y < count ? g_loader->tile(layer, level, x, y, 0, pending) : nullptr;
    };
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t layer) {
        const double half = sideOf((*g_lines)[layer]) / 2;
        return mappage::Point{half, half};
    };
    source.snapshot = snapshot;
    source.go = go;
    source.kinds = {{"Travel points", 0xFF7FD8F0, true, "pin"}}; // its places, one kind: a legend line hiding them, drawn as such
    source.unreachable = "No teleport to another world: only within the one the character is in";
    mappage::add(host, root, "Map", std::move(source)); // the layers are the worlds, the tab is the map
}

} // namespace worldmap
