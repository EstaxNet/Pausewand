// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab of a Chrome Engine game: its level seen from above, its places, the character (chrome/city_map).

#include "chrome/manifest.hpp"

#include "../common/positions.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace worldmap {

// What the page needs of the module: a job run on its worker, and the character moved there by it.
struct Character {
    std::function<void(std::function<void()>)> onWorker;
    std::function<bool(const xm::modules::positions::Place&, std::string& why)> go;
    // Of each of these items, whether the player ever collected it (the map pin lines' +done); any thread.
    std::function<bool(const std::vector<std::string>& ids, std::vector<bool>& taken, std::string& why)> collected;
};

// The tab under `root`, when the manifest (alive as long as the game) has a worldmap line.
void add(const PwHost* host, PwPage* root, Character character, const xm::chrome::Manifest& manifest);

// The place shown on the tab nearest to (x, z) of the game's level, its name saying how far it is from there; none until the
// places are read, a thread of the tab's started for it. Any thread.
std::optional<xm::modules::positions::Place> nearestPlace(double x, double z, std::string& name);

} // namespace worldmap
