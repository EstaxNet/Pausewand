// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab of a Chrome Engine game: its level seen from above, its places, the character (chrome/city_map).

#include "chrome/manifest.hpp"

#include "../common/positions.hpp"

#include <functional>
#include <string>

struct PwHost;
struct PwPage;

namespace worldmap {

// What the page needs of the module: a job run on its worker, and the character moved there by it.
struct Character {
    std::function<void(std::function<void()>)> onWorker;
    std::function<bool(const xm::modules::positions::Place&, std::string& why)> go;
};

// The tab under `root`, when the manifest (alive as long as the game) has a worldmap line.
void add(const PwHost* host, PwPage* root, Character character, const xm::chrome::Manifest& manifest);

} // namespace worldmap
