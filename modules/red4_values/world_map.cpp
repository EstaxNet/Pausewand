// The Map tab of a REDengine 4 game (world_map.hpp): its tiles drawn on the shared loader's thread by red4/city_map, the
// points of interest read once on the map's thread, the character's place asked of the module's worker a few times a second.

#include "world_map.hpp"

#include "core/i18n.hpp"
#include "red4/city_map.hpp"
#include "red4/engine.hpp"
#include "red4/manifest.hpp"
#include "red4/resources.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace worldmap {
namespace {

constexpr auto kCharacterEvery = std::chrono::milliseconds(250);
constexpr auto kStatesEvery = std::chrono::seconds(10);       // the points' states and the travel points read again
constexpr double kAboveGround = 0.5; // a teleport lands this high over the point (metres)

const xm::red4::Manifest* g_manifest = nullptr; // alive as long as the game
Character g_character;
std::optional<maptiles::Loader> g_loader;

std::mutex g_lock; // guards what follows
std::vector<mappage::Place> g_places;   // the travel points, then the points of interest
std::optional<mappage::Point> g_player;
bool g_started = false;                 // the map's thread, at the page's first frame or a kept route's first guidance
std::atomic<bool> g_askedWhere = false, g_askedStates = false; // a read waiting on the worker

mappage::Point pointOf(double x, double y)
{
    const xm::red4::WorldMap& line = *g_manifest->worldMap;
    return {(x - line.x) * line.detail, (y - line.y) * line.detail};
}

// A tile's pixels (the loader's thread): the model read the first time.
std::vector<std::uint8_t> drawTile(std::size_t level, std::uint32_t x, std::uint32_t y)
{
    const xm::red4::WorldMap& line = *g_manifest->worldMap;
    static const std::optional<xm::red4::CityMap> map = [&]() -> std::optional<xm::red4::CityMap> {
        const xm::red4::Archives* archives = g_character.archives();
        if (!archives)
            return std::nullopt;
        std::vector<std::string> errors;
        std::optional<xm::red4::CityMap> read(std::in_place, *archives, line, errors);
        for (const std::string& error : errors)
            g_character.say("map: " + error);
        return read;
    }();
    if (!map)
        return {};
    const double side = std::ldexp(line.tile / line.detail, static_cast<int>(level)); // metres
    return map->draw(line.x + x * side, line.y + y * side, side, line.tile);
}

// The points of interest the map pin lines show; `entries`: each one's journal entry.
std::vector<mappage::Place> readPlaces(std::vector<std::uint32_t>& entries)
{
    std::vector<mappage::Place> places;
    const auto& pins = g_manifest->mapPins;
    const xm::red4::Archives* archives = pins ? g_character.archives() : nullptr;
    if (!archives)
        return places;
    std::string error;
    for (const xm::red4::PointOfInterest& point : xm::red4::readPoints(*archives, *pins, error)) {
        const auto kind = std::ranges::find_if(pins->kinds, [&](const auto& k) { return std::ranges::contains(k.types, point.type); });
        if (kind == pins->kinds.end())
            continue;
        mappage::Place place{pointOf(point.x, point.y), point.x, point.y, point.z + kAboveGround, true, xm::tr(kind->label.c_str())};
        place.kind = 1 + static_cast<std::size_t>(kind - pins->kinds.begin()); // after the travel points'
        place.uncovered = false; // until the journal tells
        places.push_back(std::move(place));
        entries.push_back(point.entry);
    }
    if (!error.empty())
        g_character.say("map pins: " + error);
    return places;
}

// The travel points the player knows and what the journal says of the points of interest (`points`, their `entries`), read
// on the worker; what could not be read stays as it was.
void readStates(std::vector<mappage::Place> points, const std::vector<std::uint32_t>& entries)
{
    static std::string said; // an error said once
    std::string error;
    std::vector<xm::red4::TravelPoint> travel;
    std::vector<xm::red4::EntryState> states;
    if (!xm::red4::readTravelPoints(travel, error) || !xm::red4::readEntryStates(entries, states, error)) {
        if (error != said)
            g_character.say("map: " + (said = error));
        return;
    }
    std::vector<mappage::Place> places;
    for (const xm::red4::TravelPoint& point : travel)
        places.push_back({pointOf(point.x, point.y), point.x, point.y, point.z + kAboveGround, true, point.name});
    for (std::size_t i = 0; i < points.size(); ++i) {
        points[i].uncovered = states[i] != xm::red4::EntryState::Unknown;
        points[i].taken = states[i] == xm::red4::EntryState::Done && g_manifest->mapPins->kinds[points[i].kind - 1].ends;
        places.push_back(std::move(points[i]));
    }
    const std::lock_guard lock(g_lock);
    g_places = std::move(places);
}

void run()
{
    static std::vector<std::uint32_t> entries; // kept: the worker's jobs read it
    const std::vector<mappage::Place> points = readPlaces(entries);
    {
        const std::lock_guard lock(g_lock);
        g_places = points;
    }
    std::chrono::steady_clock::time_point statesAt;
    for (;; std::this_thread::sleep_for(kCharacterEvery)) {
        const auto now = std::chrono::steady_clock::now();
        if (now - statesAt >= kStatesEvery && mappage::shownNow() && !g_askedStates.exchange(true)) {
            statesAt = now;
            g_character.onWorker([points] {
                readStates(points, entries);
                g_askedStates = false;
            });
        }
        if (g_askedWhere.exchange(true))
            continue;
        g_character.onWorker([] {
            const auto where = g_character.here();
            const std::lock_guard lock(g_lock);
            g_player = where ? std::optional(pointOf(where->x, where->y)) : std::nullopt;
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
    now.player = {g_player};
    if (g_player)
        now.playerLayer = 0, now.playerDirect = true;
    now.places = {g_places};
    return now;
}

// Where the overlay sees a stop of the route: its own place, while a character is in the world.
std::optional<std::array<double, 3>> guide(std::size_t, const mappage::Place& place)
{
    const std::lock_guard lock(g_lock);
    startOnce(); // a route kept from before guides without the map opened
    if (!g_player)
        return std::nullopt;
    return std::array{place.x, place.y, place.z};
}

void go(std::size_t, const mappage::Place& place)
{
    g_character.onWorker([target = Where{place.x, place.y, place.z}, name = place.name] {
        std::string why;
        mappage::sayGone(name, g_character.go(target, why));
    });
}

} // namespace

void add(const PwHost* host, PwPage* root, Character character, const xm::red4::Manifest& manifest)
{
    if (!manifest.worldMap)
        return;
    g_manifest = &manifest;
    g_character = std::move(character);
    const xm::red4::WorldMap& line = *manifest.worldMap;
    g_loader.emplace(host, "red4map", line.tile, line.tile,
                     [](std::size_t, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t) { return drawTile(level, x, y); });
    mappage::Source source;
    mappage::Layer layer{line.label, {}, line.tile, line.tile};
    for (int level = 0; level < line.levels; ++level)
        layer.levels.push_back({std::ldexp(1.0, -level), 0, 0});
    source.layers.push_back(std::move(layer));
    source.tile = [](std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending) {
        const xm::red4::WorldMap& map = *g_manifest->worldMap;
        const auto count = static_cast<std::uint32_t>(std::ldexp(map.size * map.detail / map.tile, -static_cast<int>(level)));
        return x < count && y < count ? g_loader->tile(layer, level, x, y, 0, pending) : nullptr;
    };
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t) {
        const xm::red4::WorldMap& map = *g_manifest->worldMap;
        return pointOf(map.x + map.size / 2, map.y + map.size / 2);
    };
    source.snapshot = snapshot;
    source.go = go;
    source.guide = guide;
    source.kinds = {mappage::travelKind()}; // those the player knows
    source.uncovers = manifest.mapPins.has_value();
    if (manifest.mapPins)
        for (const xm::syntax::PinKind& kind : manifest.mapPins->kinds) {
            mappage::Kind shown{kind.label, mappage::kPinColour, false, kind.icon};
            shown.progress = kind.ends;
            source.kinds.push_back(std::move(shown));
        }
    mappage::add(host, root, "Map", std::move(source));
}

} // namespace worldmap
