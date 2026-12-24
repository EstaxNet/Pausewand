// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab of a REDengine 3 game (worldmap lines): each world's map tiles read from the texture cache, the
// character on them, drawn by the page every kit shares (modules/common/map_page).

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <optional>
#include <string>
#include <vector>

namespace xm::red3 {
struct WorldMap;
struct MapPins;
}

struct PwHost;
struct PwPage;

namespace worldmap {

// Where the character stands: its world (as the world line names it) and its coordinates.
struct Where {
    std::string world;
    double x = 0, y = 0, z = 0;
};

// What the page needs of the module: the character's place (on the module's worker) and a job run on the worker
// (dropped while the game's objects are not there).
struct Character {
    std::function<std::optional<Where>()> here;
    std::function<void(std::function<void()>)> onWorker;
    std::function<std::unordered_map<std::uint32_t, std::string>()> texts; // the game's, in the menu's language
    std::function<bool(const Where& where, std::string& why)> go;           // on the worker: the teleport line
    std::function<void(const std::string&)> say;                            // to the log
};

// The tab under `root` when the manifest has worldmap lines (`lines`, alive as long as the game: its layers); `pins` its
// map pins line, as long-lived, null without one.
void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::red3::WorldMap>& lines, const xm::red3::MapPins* pins);

} // namespace worldmap
