// The Map tab of a REDengine 3 game: each layer's tiles (<prefix>level<L>\tile<x>x<y>.jpg, 2^L each way, y up) read
// from the texture cache by the shared loader; the character's place asked of the module's worker a few times a second,
// placed on the world's square (its size centred on the origin); the places of each world's map pins (its fast travel
// points, and the kinds the map pin lines show), read once on the map's thread, named in the game's texts, gone to by the
// teleport line within the world; which of them are known and done, read every few seconds while the map is shown.

#include "world_map.hpp"

#include "red3/files.hpp"
#include "core/i18n.hpp"
#include "red3/manifest.hpp"
#include "red3/objects.hpp"
#include "../common/executable_path.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"

#include <pausewand.h>

#include <array>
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
constexpr auto kStatesEvery = std::chrono::seconds(5);        // the pins' states read again

const PwHost* g_host = nullptr;
Character g_character;
const std::vector<Line>* g_lines = nullptr; // the manifest's, alive as long as the game
const xm::red3::MapPins* g_pins = nullptr; // the map pins line, null without one
std::optional<maptiles::Loader> g_loader;

std::mutex g_lock;                                              // guards the character's point and the places
std::optional<std::pair<std::size_t, mappage::Point>> g_player; // its layer and point
std::vector<std::vector<mappage::Place>> g_places;              // by layer
bool g_started = false; // the map's thread, at the page's first frame or a kept route's first guidance; under g_lock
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

// A layer's places: its pins of a travel kind, named by their text, then those of the map pin lines' kinds, named by
// their kind's (the game has no name for each); the pin's own name last. `entities`: each place's pin's name.
std::vector<mappage::Place> readPlaces(const Line& line, const std::unordered_map<std::uint32_t, std::string>& texts,
                                       std::vector<std::string>& entities)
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
        std::size_t kind = 0; // the travel points', then each map pin line's
        std::string name = pin.name;
        if (!std::ranges::contains(line.travel, pin.type)) {
            const auto shown = g_pins ? std::ranges::find_if(g_pins->kinds, [&](const auto& k) { return std::ranges::contains(k.types, pin.type); })
                                      : std::vector<xm::red3::MapPins::Kind>::const_iterator{};
            if (!g_pins || shown == g_pins->kinds.end())
                continue;
            kind = 1 + static_cast<std::size_t>(shown - g_pins->kinds.begin());
            name = xm::tr(shown->label.c_str());
        }
        const auto text = texts.find(xm::red3::keyHash(line.names + (kind ? pin.type : pin.name)));
        mappage::Place place{pointOf(line, pin.x, pin.y), pin.x, pin.y, pin.z, true, text != texts.end() ? text->second : name};
        place.kind = kind;
        places.push_back(std::move(place));
        entities.push_back(pin.name);
    }
    return places;
}

// Which places the player knows and has done, as the game's map manager says now; kept as they were when it cannot be read.
void readStates(const std::vector<std::vector<std::string>>& entities)
{
    static std::string said; // a method not found: said once
    std::string why;
    const auto known = xm::red3::objects::systemNames(g_pins->system, g_pins->known, why);
    const auto done = known ? xm::red3::objects::systemNames(g_pins->system, g_pins->done, why) : std::nullopt;
    if (!why.empty() && why != said)
        g_character.say("map pins: " + (said = why));
    if (!known || !done)
        return;
    const std::lock_guard lock(g_lock);
    for (std::size_t layer = 0; layer < entities.size(); ++layer)
        for (std::size_t i = 0; i < entities[layer].size(); ++i) {
            mappage::Place& place = g_places[layer][i];
            place.uncovered = known->contains(entities[layer][i]);
            place.taken = place.kind && g_pins->kinds[place.kind - 1].ends && done->contains(entities[layer][i]);
        }
}

// The places of every layer, then the character's place asked of the module's worker a few times a second.
void run()
{
    std::vector<std::vector<mappage::Place>> places;
    std::vector<std::vector<std::string>> entities(g_lines->size());
    const auto texts = g_character.texts();
    for (std::size_t i = 0; i < g_lines->size(); ++i)
        places.push_back(readPlaces((*g_lines)[i], texts, entities[i]));
    {
        const std::lock_guard lock(g_lock);
        g_places = std::move(places);
    }
    std::chrono::steady_clock::time_point statesAt;
    for (;; std::this_thread::sleep_for(kCharacterEvery)) {
        const auto now = std::chrono::steady_clock::now();
        if (g_pins && now - statesAt >= kStatesEvery && mappage::shownNow()) {
            readStates(entities);
            statesAt = now;
        }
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

// Starts the map's thread the first time. Under g_lock.
void startOnce()
{
    if (g_started)
        return;
    g_started = true;
    std::thread(run).detach();
}

mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    startOnce();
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

// Where the overlay sees a stop of the route: its own place, while the character is in its world.
std::optional<std::array<double, 3>> guide(std::size_t layer, const mappage::Place& place)
{
    const std::lock_guard lock(g_lock);
    startOnce(); // a route kept from before guides without the map opened
    if (!g_player || g_player->first != layer)
        return std::nullopt;
    return std::array{place.x, place.y, place.z};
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

void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::red3::WorldMap>& lines, const xm::red3::MapPins* pins)
{
    if (lines.empty())
        return;
    g_host = host;
    g_character = std::move(character);
    g_lines = &lines;
    g_pins = pins;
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
    source.guide = guide;
    source.kinds = {mappage::travelKind()}; // its places, one kind: a legend line hiding them, drawn as such
    if (pins) {
        source.uncovers = true;
        for (const xm::red3::MapPins::Kind& kind : pins->kinds) {
            mappage::Kind shown{kind.label, mappage::kPinColour, false, kind.icon};
            shown.progress = kind.ends;
            source.kinds.push_back(std::move(shown));
        }
    }
    source.unreachable = "No teleport to another world: only within the one the character is in";
    mappage::add(host, root, "Map", std::move(source)); // the layers are the worlds, the tab is the map
}

} // namespace worldmap
