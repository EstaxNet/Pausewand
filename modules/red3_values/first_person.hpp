// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's eyes=: the world seen from the character's eyes while the View row says so, the game itself staying in third
// person. The place its camera answers alone is changed (red3/player_camera), so a scene, a dialogue or the free camera keep
// theirs. What the character wears on the head is not drawn meanwhile, and they turn to where the player looks once still.

#include "red3/manifest.hpp"

#include <functional>
#include <optional>
#include <string>

struct PwHost;

namespace firstperson {

// Adds the View row to the Pausewand page. Once; `manifest` (with its eyes) lives as long as the game. `flag`: one of the
// game's flags as a manifest names it, none when it cannot be read.
void add(const PwHost* host, const xm::red3::Manifest& manifest, std::function<std::optional<bool>(const std::string&)> flag);

// One pass of the worker's, a few times a second, the game's objects found. `elsewhere`: the menu's own camera is in use.
void pass(bool elsewhere);

} // namespace firstperson
