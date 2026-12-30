// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Saved positions for a player module whose engine reads and sets the character's place as x, y, z on a map: the World
// page's Save this position, Back to the last point and Saved positions (each named, gone to, renamed, forgotten), kept
// in the player's files (teleport/<game>.txt, one "map<TAB>name<TAB>x y z" line each, or as the engine writes a place).
// Header only: one module includes it once.

#include "module.hpp"
#include "stored.hpp"

#include "core/i18n.hpp"

#include <pausewand.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace xm::modules::positions {

struct Place {
    std::string map;
    double x = 0, y = 0, z = 0;
    bool operator==(const Place&) const = default;
};

// A place's x, y and z as a teleport line's {x}, {y} and {z}: a millimetre's precision.
inline std::map<std::string, std::string> coordinates(const Place& place)
{
    return {{"x", std::format("{:.3f}", place.x)}, {"y", std::format("{:.3f}", place.y)}, {"z", std::format("{:.3f}", place.z)}};
}

inline std::string placeText(const Place& place)
{
    return std::format("{:.3f} {:.3f} {:.3f}", place.x, place.y, place.z);
}

// `place`'s x, y and z from a kept line's text; false for anything else (a file edited by hand).
inline bool readPlace(const std::string& text, Place& place)
{
    std::istringstream words(text);
    std::string rest;
    return (words >> place.x >> place.y >> place.z) && !(words >> rest);
}

// What the engine does, each called on the module's worker (through `onWorker`) but for the texts'.
struct Engine {
    std::function<std::optional<Place>()> here;               // where the character stands; none if unknown
    std::function<bool(const Place&, std::string& why)> go;   // moves it there (same map); false and why if not
    std::function<void(std::function<void()>)> onWorker;     // runs a job on the module's worker
    std::function<std::string(const Place&)> text = placeText; // a place in its kept line, without the map
    std::function<bool(const std::string& text, Place&)> read = readPlace; // and back; any thread, as `text`
};

namespace detail {

struct Position {
    Place place;
    std::string name;
    std::uint32_t id = 0; // while the game runs: names change, ids do not
};

// A position as its page shows it: the name being edited, and the position it belongs to.
struct Row {
    std::uint32_t id;
    char name[64];
};

constexpr std::size_t kKept = 100; // the oldest goes past it: more than one keeps by hand
constexpr std::string_view kNamed = "Position "; // a position's name until the player gives it another
inline Engine g_engine;
inline std::mutex g_lock;
inline std::vector<Position> g_positions;    // newest last
inline std::optional<Place> g_lastPoint;     // where the character was before the last teleport
inline std::uint32_t g_nextId = 1;
inline std::string g_file;
inline std::deque<Row> g_rows;               // what the Saved positions page shows, at stable addresses for its pages

inline bool save() // under g_lock; false when the menu cannot keep it
{
    std::string text;
    for (const Position& p : g_positions)
        text += std::format("{}\t{}\t{}\n", p.place.map, p.name, g_engine.text(p.place));
    return g_host->fileWrite(g_file.c_str(), text.data(), text.size());
}

// Said once the positions changed, under g_lock: `done`, or that nothing is kept.
inline void saveAndSay(const std::string& done)
{
    g_host->notify(save() ? done.c_str() : xm::tr(xm::kNothingSaved));
}

inline void load()
{
    std::istringstream file(stored(g_host, g_file).value_or(""));
    for (std::string line; std::getline(file, line);) {
        const auto a = line.find('\t'), b = line.find('\t', a + 1);
        if (a == std::string::npos || b == std::string::npos)
            continue;
        // A file edited by hand may hold anything: a line that does not read is left out.
        Place place{line.substr(0, a)};
        if (place.map.empty() || !g_engine.read(line.substr(b + 1), place))
            continue;
        g_positions.push_back({place, line.substr(a + 1, b - a - 1), g_nextId++});
    }
}

inline void savePosition(void*)
{
    g_engine.onWorker([] {
        const std::optional<Place> place = g_engine.here();
        if (!place) {
            g_host->notify(xm::tr("The position could not be read"));
            return;
        }
        const std::lock_guard lock(g_lock);
        // Named "Position <n>", n one more than the highest such name kept.
        int number = 1;
        for (const Position& position : g_positions)
            if (position.name.starts_with(kNamed))
                number = std::max(number, std::atoi(position.name.c_str() + kNamed.size()) + 1);
        g_positions.push_back({*place, std::format("{}{}", kNamed, number), g_nextId++});
        if (g_positions.size() > kKept)
            g_positions.erase(g_positions.begin());
        const bool kept = save();
        say(std::format("teleport: {} {} in {}", g_positions.back().name, kept ? "saved" : "not saved", place->map));
        g_host->notify(kept ? xm::trf("Position saved: {}", g_positions.back().name).c_str() : xm::tr(xm::kNothingSaved));
    });
}

// Moves the character to `target` (named `name`), keeping where it was as the last point.
inline void teleport(Place target, std::string name)
{
    g_engine.onWorker([target, name] {
        const std::optional<Place> from = g_engine.here();
        if (!from) { // the map unknown: maybe another one, whose coordinates mean nothing here
            g_host->notify(xm::tr("The position could not be read"));
            return;
        }
        if (from->map != target.map) {
            g_host->notify(xm::trf("{} is on another map ({})", name, target.map).c_str());
            return;
        }
        std::string why;
        if (!g_engine.go(target, why)) {
            say("teleport to " + name + ": " + why);
            g_host->notify(xm::trf("Could not go to {}", name).c_str());
            return;
        }
        const std::lock_guard lock(g_lock);
        g_lastPoint = from;
        g_host->notify(xm::trf("Teleported: {}", xm::tr(name.c_str())).c_str());
    });
}

inline void backToLastPoint(void*)
{
    std::optional<Place> last;
    {
        const std::lock_guard lock(g_lock);
        last = g_lastPoint;
    }
    if (last)
        teleport(*last, "Last point");
    else
        g_host->notify(xm::tr("No last point yet: it is kept at each teleport"));
}

inline Position* positionOf(const Row& row) // under g_lock
{
    const auto found = std::ranges::find(g_positions, row.id, &Position::id);
    return found == g_positions.end() ? nullptr : &*found;
}

inline void goTo(void* user)
{
    std::optional<Position> found;
    {
        const std::lock_guard lock(g_lock);
        if (const Position* position = positionOf(*static_cast<Row*>(user)))
            found = *position;
    }
    if (found)
        teleport(found->place, found->name);
}

// The name typed on the position's page: kept, or the old one back if it was emptied.
inline void rename(void* user)
{
    auto& row = *static_cast<Row*>(user);
    const std::lock_guard lock(g_lock);
    Position* position = positionOf(row);
    if (!position)
        return;
    std::string name = row.name;
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    if (name.empty() || name.find('\t') != std::string::npos) {
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        return;
    }
    position->name = name;
    if (!save())
        g_host->notify(xm::tr(xm::kNothingSaved));
}

inline void forget(void* user)
{
    const std::lock_guard lock(g_lock);
    const auto& row = *static_cast<Row*>(user);
    std::erase_if(g_positions, [&](const Position& position) { return position.id == row.id; });
    saveAndSay(xm::trf("Forgotten: {}", row.name));
}

inline void forgetAll(void*)
{
    const std::lock_guard lock(g_lock);
    g_positions.clear();
    saveAndSay(xm::tr("Saved positions forgotten"));
}

// One position's page: go there, its name, forget it.
inline void fillPosition(PwPage* page, void* user)
{
    auto& row = *static_cast<Row*>(user);
    const std::lock_guard lock(g_lock);
    const Position* position = positionOf(row);
    if (!position) {
        g_host->decorate(page, "world", "This position was forgotten.");
        return;
    }
    g_host->decorate(page, "world", position->place.map.c_str());
    g_host->action(page, "Go there", goTo, &row);
    g_host->text(page, "Name", row.name, sizeof(row.name), rename, &row);
    g_host->action(page, "Forget this position", forget, &row);
}

inline void fillPositions(PwPage* page, void*)
{
    const std::lock_guard lock(g_lock);
    g_rows.clear();
    g_host->decorate(page, "world", xm::later("Saved positions: {}", g_positions.size()).c_str());
    for (auto position = g_positions.rbegin(); position != g_positions.rend(); ++position) {
        Row& row = g_rows.emplace_back(Row{position->id, {}});
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        g_host->dynamic(page, position->name.c_str(), fillPosition, &row);
        g_host->describe(page, position->place.map.c_str());
    }
    if (!g_positions.empty()) {
        g_host->action(page, "Forget every saved position", forgetAll, nullptr);
        g_host->describe(page, "Of every map, in this game.");
    }
}

} // namespace detail

using detail::teleport; // for a module's own rows that go somewhere

// The way back, for a module that moved the character itself: from `from`, unless `keeps` says the one kept stays.
inline void keepLastPoint(const Place& from, const std::function<bool(const Place& kept)>& keeps)
{
    const std::lock_guard lock(detail::g_lock);
    if (!detail::g_lastPoint || !keeps(*detail::g_lastPoint))
        detail::g_lastPoint = from;
}

// Where the character stands, as the engine given to add() tells; none before, or if unknown. The module's worker.
inline std::optional<Place> placeNow()
{
    return detail::g_engine.here ? detail::g_engine.here() : std::nullopt;
}

// The World page's row of a kit that reads the marker set on the game's map, and what it says without one.
inline constexpr const char* kGoToMarker = "Go to the map marker";
inline constexpr const char* kNoMarker = "No marker on the map";

// Whether the character stands on `map` now, a load maybe come since the place on it was asked for; `why` if not. The
// module's worker.
inline bool standsOn(const std::string& map, std::string& why)
{
    const std::optional<Place> now = placeNow();
    if (now && now->map == map)
        return true;
    why = "the character is not on that map";
    return false;
}

// The character moved to a place of the map it stands on; false, with `why`, elsewhere. The module's worker.
inline bool moveOnMap(const Place& place, std::string& why)
{
    return standsOn(place.map, why) && detail::g_engine.go(place, why);
}

// Adds the rows to the World page and reads the positions kept in `file`; `more` adds the module's own after the first.
// `host` lives as long as the game.
inline void add(const PwHost& host, PwPage* world, std::string file, Engine engine, const std::function<void()>& more = {})
{
    detail::g_engine = std::move(engine);
    detail::g_file = std::move(file);
    detail::load();
    host.action(world, "Save this position", detail::savePosition, nullptr);
    host.describe(world, "Where the character stands, kept for this game and its map.");
    if (more)
        more();
    host.action(world, "Back to the last point", detail::backToLastPoint, nullptr);
    host.describe(world, "Where the character was before the last teleport.");
    host.dynamic(world, "Saved positions", detail::fillPositions, nullptr);
}

} // namespace xm::modules::positions
