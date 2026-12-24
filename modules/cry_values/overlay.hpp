// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Overlay page of a CryEngine game (common/overlay): markers over what the manifest's mark lines find around the player, an arrow at
// the screen's edge for the closest out of view. Drawn by the menu's overlay (SDK 1.2) while the menu is closed; the
// points and the camera read through the game's Lua (the mark and camera lines).

#include "cry/manifest.hpp"

#include <functional>
#include <string>
#include <vector>

struct PwHost;

namespace overlay {
struct Point;
}

namespace cryoverlay {

struct Calls {
    std::function<bool(const std::string& chunk, std::string& out)> lua; // a chunk on the game's main thread
    std::function<bool()> ready;                                         // a save is in, its loading over, helpers defined
    std::function<void(const std::string&)> say;                         // to the log
    // The places of those map pin lines not discovered yet within `range` metres; false and why if not (worldmap::pointsLeft).
    std::function<bool(const std::vector<std::string>& pins, double range, std::vector<overlay::Point>& points, std::string& error)> pins;
    std::function<bool()> crosshair;                                     // a crosshair wanted now; may be empty
    std::function<bool()> crosshairOn;                                   // a crosshair's switch on; may be empty
};

// Adds the page and starts its threads. Nothing without mark lines, or with a menu older than SDK 1.2.
void start(const PwHost* host, const xm::cry::Manifest& manifest, Calls calls);

} // namespace cryoverlay
