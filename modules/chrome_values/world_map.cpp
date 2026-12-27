// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Map tab of a Chrome Engine game (world_map.hpp): its tiles drawn on the shared loader's thread, its places read once
// on the map's thread, which then follows the character.

#include "world_map.hpp"

#include "../common/executable_path.hpp"
#include "../common/kept_map.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"
#include "../common/module.hpp"
#include "chrome/city_map.hpp"
#include "chrome/engine.hpp"
#include "cry/pak.hpp"

#include <pausewand.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <thread>

namespace worldmap {
namespace {

using xm::modules::besideExecutable;
using xm::modules::say;
using xm::modules::sayChanged;

const xm::chrome::Manifest* g_manifest = nullptr; // alive as long as the game
Character g_character;
std::optional<maptiles::Loader> g_loader;

// Where the map shows x and y, the game's z: to the right and down, or half a turn of it.
mappage::Point pointOf(double x, double y)
{
    const xm::chrome::WorldMap& line = *g_manifest->worldMap;
    const double pixels = line.turned() ? -line.detail : line.detail;
    return {(x - line.left) * pixels, (line.bottom - y) * pixels};
}

void run();
mappage::KeptMap g_map{run, [](std::size_t, double x, double y) { return pointOf(x, y); }};

// A tile's pixels (the loader's thread): the pack's tables read the first time.
std::vector<std::uint8_t> drawTile(std::size_t level, std::uint32_t x, std::uint32_t y)
{
    static std::string said; // an error said once
    static std::optional<xm::chrome::CityPicture> city = []() -> std::optional<xm::chrome::CityPicture> {
        xm::chrome::ResourcePack pack;
        std::string error;
        if (!pack.open(besideExecutable(g_manifest->worldMap->pack), error)) {
            say("map: " + error);
            return std::nullopt;
        }
        return std::optional<xm::chrome::CityPicture>(std::in_place, std::move(pack), *g_manifest->worldMap);
    }();
    if (!city)
        return {};
    std::string error;
    std::vector<std::uint8_t> pixels = city->tile(static_cast<int>(level), x, y, error);
    if (!error.empty())
        sayChanged(said, "map: " + error);
    return pixels;
}

// The level's list of places, out of its .pak; empty, said in the log, when it does not read.
std::vector<xm::chrome::Location> locationsOf(const xm::chrome::MapPins& pins)
{
    std::string error;
    xm::cry::Pak pak;
    std::vector<xm::chrome::Location> locations;
    if (pak.open(besideExecutable(pins.pak), error)) {
        if (const auto file = pak.read(pins.file))
            locations = xm::chrome::readLocations(*file, error);
        else
            error = pins.file + ": not in " + pins.pak;
    }
    if (!error.empty())
        say("map pins: " + error);
    return locations;
}

// The places, and the item of each one that leaves the map once it is collected ("": one that stays).
struct Places {
    std::vector<mappage::Place> all;
    std::vector<std::string> items;
};

Places readPlaces()
{
    Places places;
    if (!g_manifest->mapPins)
        return places;
    const xm::chrome::MapPins& pins = *g_manifest->mapPins;
    for (const xm::chrome::Location& location : locationsOf(pins)) {
        const auto kind = std::ranges::find_if(pins.types, [&](const std::vector<int>& types) { return std::ranges::contains(types, location.type); });
        if (kind == pins.types.end())
            continue;
        const auto number = static_cast<std::size_t>(kind - pins.types.begin());
        mappage::Place place{pointOf(location.x, location.z), location.x, location.z, location.y + mappage::kAboveGround, true, pins.kinds[number].label};
        place.kind = mappage::kFirstPinKind + number;
        places.all.push_back(std::move(place));
        places.items.push_back(pins.kinds[number].ends ? location.item : "");
    }
    return places;
}

// The places whose item was collected since: off the map. False, all as they were, while the game does not say.
bool readCollected(const std::vector<std::string>& items)
{
    static std::string said; // an error said once
    std::string why;
    std::vector<bool> taken;
    const bool read = g_character.collected(items, taken, why);
    sayChanged(said, read ? "" : "map: " + why);
    if (!read)
        return false;
    const std::lock_guard lock(g_map.lock);
    std::vector<mappage::Place>& places = g_map.places.front();
    for (std::size_t i = 0; i < places.size(); ++i)
        places[i].taken = taken[i];
    return true;
}

void run()
{
    constexpr auto kCollectedEvery = std::chrono::seconds(5);
    Places places = readPlaces(); // read before the lock: the page's thread takes it
    const bool leaves = std::ranges::any_of(places.items, [](const std::string& item) { return !item.empty(); });
    {
        const std::lock_guard lock(g_map.lock);
        g_map.places.front() = std::move(places.all);
    }
    std::chrono::steady_clock::time_point collectedAt;
    for (;; std::this_thread::sleep_for(mappage::followEvery())) {
        xm::chrome::Here here;
        std::string why;
        const bool there = xm::chrome::readHere(here, why) && here.level == g_manifest->worldMap->level;
        g_map.standing(there ? 0 : 1, here.at[0], here.at[2]); // 1: on no map
        if (there && leaves && mappage::statesDue(collectedAt, kCollectedEvery) && !readCollected(places.items))
            collectedAt = {}; // asked again at the next pass: another save's until then
    }
}

// Where the character arrives, in the game's axes, y the height: over the place itself by its kind's up=, which a route
// (walked to, and kept by its place) knows nothing of.
xm::modules::positions::Place arrivalAt(const mappage::Place& place)
{
    const std::vector<double>& up = g_manifest->mapPins->up; // the places are those of its kinds
    const std::size_t number = place.kind - mappage::kFirstPinKind;
    return {g_manifest->worldMap->level, place.x, place.z + (number < up.size() ? up[number] : 0), place.y};
}

void go(std::size_t, const mappage::Place& place)
{
    mappage::sendTo(g_character, arrivalAt(place), place.name);
}

} // namespace

std::optional<xm::modules::positions::Place> nearestPlace(double x, double z, std::string& name)
{
    const auto nearest = g_map.nearest(x, z);
    if (!nearest)
        return std::nullopt;
    name = mappage::saidFromMarker(*nearest);
    return arrivalAt(nearest->place);
}

void add(const PwHost* host, PwPage* root, Character character, const xm::chrome::Manifest& manifest)
{
    if (!manifest.worldMap)
        return;
    g_manifest = &manifest;
    g_character = std::move(character);
    const xm::chrome::WorldMap& line = *manifest.worldMap;
    g_loader.emplace(host, "chromemap", line.tile, line.tile,
                     [](std::size_t, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t) { return drawTile(level, x, y); });
    mappage::Source source;
    mappage::Layer layer{line.label, {}, line.tile, line.tile};
    for (int level = 0; level < line.levels; ++level)
        layer.levels.push_back({std::ldexp(1.0, -level), 0, 0});
    source.layers.push_back(std::move(layer));
    source.tile = [](std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending) -> void* {
        const xm::chrome::WorldMap& map = *g_manifest->worldMap;
        const double side = map.tileMetres(static_cast<int>(level));
        return x * side < map.width() && y * side < map.height() ? g_loader->tile(layer, level, x, y, 0, pending) : nullptr;
    };
    g_map.giveTo(source);
    source.middle = [](std::size_t) {
        const xm::chrome::WorldMap& map = *g_manifest->worldMap;
        return pointOf((map.left + map.right) / 2, (map.top + map.bottom) / 2);
    };
    source.go = go;
    source.kinds = mappage::pinKinds(manifest.mapPins ? manifest.mapPins->kinds : std::vector<xm::syntax::PinKind>{});
    mappage::add(host, root, "Map", std::move(source));
}

} // namespace worldmap
