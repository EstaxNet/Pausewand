// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab of a CryEngine game (worldmap lines): its map tiles read from the game's paks, the character and the
// level's fast travel points on them, drawn by the page every kit shares (modules/common/map_page).

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xm::cry {
struct WorldMap;
struct MapPins;
struct MapThings;
}

namespace overlay {
struct Point;
}

struct PwHost;
struct PwPage;

namespace worldmap {

// Where the character stands: its level (as the position line names it) and its engine coordinates.
struct Where {
    std::string level;
    double x = 0, y = 0, z = 0;
};

// What the page needs of the module: the character's place (read on the map's own thread; none while no save plays),
// moving it to a place of its level (false and why if not, on the worker), and a job run on the worker (dropped while
// no save is in).
struct Character {
    std::function<std::optional<Where>()> here;
    std::function<bool(const Where&, std::string& why)> go;
    std::function<void(std::function<void()>)> onWorker;
    std::function<bool(const std::string& chunk, std::string& out)> lua; // a chunk on the game's main thread
};

// The tab under `root` when the manifest has worldmap lines (`lines`, alive as long as the game: its layers); `pins` its
// map pins line, as long-lived, null without one; `things` its
// map things lines, as long-lived.
void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::cry::WorldMap>& lines, const xm::cry::MapPins* pins,
         const std::vector<xm::cry::MapThings>& things);

// The places of the map pin lines of these labels that the player has not discovered yet, within `range` metres of the
// character, added to `points`: a `mark ... pins` line's. The overlay's thread, a save playing. False and why if not.
bool pointsLeft(const std::vector<std::string>& pins, double range, std::vector<overlay::Point>& points, std::string& error);

} // namespace worldmap
