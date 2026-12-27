// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Map tab of a REDengine 4 game (world_map.hpp): its tiles drawn on the shared loader's thread by red4/city_map, the
// points of interest read once on the map's thread, the character's place asked of the module's worker a few times a second.

#include "world_map.hpp"

#include "../common/kept_map.hpp"
#include "../common/overlay_rules.hpp"
#include "core/i18n.hpp"
#include "red4/city_map.hpp"
#include "red4/engine.hpp"
#include "red4/manifest.hpp"
#include "red4/resources.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"
#include "../common/module.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <thread>

namespace worldmap {
namespace {

using xm::modules::say;

// Asked through the worker, whose whole turn follows each job: the minimap slides in between.
constexpr auto kCharacterEvery = std::chrono::milliseconds(250);
constexpr std::size_t kEntriesPlaying = 10;                   // the points asked in one go while the game is played, for the minimap (0.3 ms each)
constexpr auto kStatesEvery = std::chrono::seconds(10);       // the points' states and the travel points read again

const xm::red4::Manifest* g_manifest = nullptr; // alive as long as the game
Character g_character;
std::optional<maptiles::Loader> g_loader;

std::atomic<bool> g_askedWhere = false, g_askedStates = false; // a read waiting on the worker
std::atomic<bool> g_statesLeft = false; // the states read in part: the rest at the next passes

mappage::Point pointOf(double x, double y)
{
    const xm::red4::WorldMap& line = *g_manifest->worldMap;
    return {(x - line.x) * line.detail, (y - line.y) * line.detail};
}

void run();
// The places (the travel points, then the points of interest) and the character.
mappage::KeptMap g_map{run, [](std::size_t, double x, double y) { return pointOf(x, y); }};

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
            say("map: " + error);
        return read;
    }();
    if (!map)
        return {};
    const double side = std::ldexp(line.tile / line.detail, static_cast<int>(level)); // metres
    return map->draw(line.x + x * side, line.y + y * side, side, line.tile);
}

// The points of interest the map pin lines show, and each one's journal entry.
struct Points {
    std::vector<mappage::Place> places;
    std::vector<std::uint32_t> entries;
};

// The map pin line that shows a point of interest.
const xm::syntax::PinKind& lineOf(const mappage::Place& point)
{
    return g_manifest->mapPins->kinds[point.kind - 1]; // after the travel points'
}

Points readPoints()
{
    Points read;
    const auto& pins = g_manifest->mapPins;
    const xm::red4::Archives* archives = pins ? g_character.archives() : nullptr;
    if (!archives)
        return read;
    std::string error;
    for (const xm::red4::PointOfInterest& point : xm::red4::readPoints(*archives, *pins, error)) {
        const auto kind = std::ranges::find_if(pins->kinds, [&](const auto& k) { return std::ranges::contains(k.types, point.type); });
        if (kind == pins->kinds.end())
            continue;
        mappage::Place place{pointOf(point.x, point.y), point.x, point.y, point.z + mappage::kAboveGround, true, kind->label};
        place.kind = mappage::kFirstPinKind + static_cast<std::size_t>(kind - pins->kinds.begin()); // see lineOf
        place.uncovered = false; // until the journal tells
        read.places.push_back(std::move(place));
        read.entries.push_back(point.entry);
    }
    if (!error.empty())
        say("map pins: " + error);
    return read;
}

// Read from the archives once, by the first of the map's and the overlay's threads to ask.
const Points& allPoints()
{
    static const Points points = readPoints();
    return points;
}

// The map's places from now on: the travel points the player knows, then the points of interest, each with its state.
void showPlaces(const std::vector<xm::red4::TravelPoint>& travel, const std::vector<xm::red4::EntryState>& states)
{
    std::vector<mappage::Place> places, points = allPoints().places;
    for (const xm::red4::TravelPoint& point : travel)
        places.push_back({pointOf(point.x, point.y), point.x, point.y, point.z + mappage::kAboveGround, true, point.name});
    for (std::size_t i = 0; i < points.size(); ++i) {
        points[i].uncovered = states[i] != xm::red4::EntryState::Unknown;
        points[i].taken = states[i] == xm::red4::EntryState::Done && lineOf(points[i]).ends;
        places.push_back(std::move(points[i]));
    }
    const std::lock_guard lock(g_map.lock);
    g_map.places.front() = std::move(places);
}

// The travel points the player knows and what the journal says of the points of interest, read on the worker, in pieces
// while the game is played; what could not be read stays as it was.
void readStates()
{
    static std::string said;                         // an error said once
    static std::vector<xm::red4::EntryState> states; // those read so far, then none
    const std::vector<std::uint32_t>& entries = allPoints().entries;
    const auto from = entries.begin() + static_cast<std::ptrdiff_t>(states.size());
    const auto to = mappage::shownNow() ? entries.end() : from + std::min<std::ptrdiff_t>(kEntriesPlaying, entries.end() - from);
    std::string error;
    std::vector<xm::red4::TravelPoint> travel;
    std::vector<xm::red4::EntryState> next;
    const bool read = xm::red4::readEntryStates({from, to}, next, error);
    states.insert(states.end(), next.begin(), next.end());
    g_statesLeft = read && to != entries.end();
    if (g_statesLeft)
        return;
    const auto all = std::exchange(states, {});
    if (!read || !xm::red4::readTravelPoints(travel, error)) {
        xm::modules::sayChanged(said, "map: " + error);
        return;
    }
    said.clear();
    showPlaces(travel, all);
}

void run()
{
    {
        const Points& points = allPoints(); // read before the lock: the page's thread takes it
        const std::lock_guard lock(g_map.lock);
        g_map.places.front() = points.places;
    }
    std::chrono::steady_clock::time_point statesAt;
    for (;; std::this_thread::sleep_for(kCharacterEvery)) {
        if (!g_askedStates && (g_statesLeft || mappage::statesDue(statesAt, kStatesEvery))) {
            g_askedStates = true;
            g_character.onWorker([] {
                readStates();
                g_askedStates = false;
            });
        }
        if (g_askedWhere.exchange(true))
            continue;
        g_character.onWorker([] {
            const auto where = g_character.here();
            g_map.standing(where ? 0 : 1, where ? where->x : 0, where ? where->y : 0); // 1: on no map
            g_askedWhere = false;
        });
    }
}

void go(std::size_t, const mappage::Place& place)
{
    mappage::sendTo(g_character, Where{place.x, place.y, place.z}, place.name);
}

} // namespace

bool pointsLeft(const Where& from, double range, std::vector<overlay::Point>& points, std::string& error)
{
    if (!g_manifest) {
        error = "the map is not there yet";
        return false;
    }
    const auto& [places, entries] = allPoints();
    std::vector<overlay::Point> near;
    std::vector<std::uint32_t> nearEntries;
    for (std::size_t i = 0; i < places.size(); ++i) {
        const mappage::Place& place = places[i];
        overlay::Point point{place.x, place.y, place.z};
        if (!lineOf(place).ends || overlay::metresFrom({from.x, from.y, from.z}, point) > range)
            continue;
        point.title = xm::tr(place.name.c_str());
        point.id = std::format("pin{:x}", entries[i]);
        near.push_back(std::move(point));
        nearEntries.push_back(entries[i]);
    }
    std::vector<xm::red4::EntryState> states;
    if (!near.empty() && !xm::red4::readEntryStates(nearEntries, states, error))
        return false;
    for (std::size_t i = 0; i < near.size(); ++i)
        if (states[i] != xm::red4::EntryState::Done)
            points.push_back(std::move(near[i]));
    return true;
}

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
    g_map.giveTo(source);
    source.middle = [](std::size_t) {
        const xm::red4::WorldMap& map = *g_manifest->worldMap;
        return pointOf(map.x + map.size / 2, map.y + map.size / 2);
    };
    source.go = go;
    source.kinds = mappage::pinKinds(manifest.mapPins ? manifest.mapPins->kinds : std::vector<xm::syntax::PinKind>{});
    source.uncovers = manifest.mapPins.has_value();
    mappage::add(host, root, "Map", std::move(source));
}

} // namespace worldmap
