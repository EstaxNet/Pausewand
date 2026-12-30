// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's Map pages (worldmap lines): the game's own map drawn from its tiles in the archives, the
// pieces of the map the player has (their event flags) showing as in the game, the character and the sites of grace
// over it.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

struct PwHost;
struct PwPage;

namespace worldmap {

// A place in the game: its area int (the map byte first; on a tiled map the tile's column and row next) and x, y, z
// in that area's own frame.
struct Where {
    std::uint32_t area = 0;
    double x = 0, y = 0, z = 0;
};

// What the page needs of the module: where the character stands (read on the map's own thread), moving it to a place
// of a tiled map (its map byte alone in `area`, x and z from the map's corner; false and why if not), and running a
// job on the module's worker.
struct Character {
    std::function<std::optional<Where>()> here;
    // Where the overlay sees the character itself (its frame, which is not `here`'s: the position line's); none without
    // a camera line.
    std::function<std::optional<std::array<double, 3>>()> standing;
    std::function<bool(const Where&, std::string& why)> go;
    // Where the overlay sees `where` (its frame: mappage::Source::guide), none on another map than the character's.
    std::function<std::optional<std::array<double, 3>>(const Where&)> seen;
    std::function<void(std::function<void()>)> onWorker;
    // How many times the game's own a table's field is now, by the menu's own multiplier (1: the game's own).
    std::function<float(const std::string& table, std::uint32_t at)> factorOn;
};

// A character the foes line finds on the maps, named (the foesummon line's names): its name, whether a boss (its health
// from the line's boss up), its character's and AI's rows.
struct Foe {
    std::string name;
    bool boss = false;
    std::uint32_t npc = 0, think = 0;
};

// The foes found so far, by name; `complete` once every map file is read and they are named. Starts the map's thread
// if the Map tab did not yet. Any thread.
std::vector<Foe> foes(bool& complete);

// The place of the first worldmap line's map the character can be moved to (a site to travel to, a treasure) nearest to x
// and z there, its name with how far it is; none until the map's thread, started if it was not, has read them. Any thread.
struct Nearest {
    Where where;
    std::string name;
};
std::optional<Nearest> nearestPlace(double x, double z);
// Whether the game's archives did not open: no map this session. Any thread.
bool unreadable();

// A drawing page under `parent` (the menu's root: a tab of its own), each worldmap line one of its layers: the map, the
// character and the +table marks' places on it, those in a dungeon through the mapframes line; a place clicked is
// picked, clicked again the character goes there (on the layer's own map).
void add(const PwHost* host, PwPage* parent, Character character);

} // namespace worldmap
