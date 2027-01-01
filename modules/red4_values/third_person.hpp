// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's view=: the game's view moved out of the character's eyes while the View row says so (common/third_person).
// The character's own camera component, the freecamera line's $camera, is moved by its local transform: the game still
// turns it as the character looks. At each of the game's ticks, on its thread, for a wall to be seen in time.

#include "../common/factor_choice.hpp"
#include "red4/manifest.hpp"

#include <array>
#include <functional>
#include <optional>

namespace thirdperson {

struct Calls {
    std::function<bool()> ready;       // a save is in, not the title screen
    std::function<bool()> ownView;     // the game's own view is wanted now (the inmenu lines); on the game's thread
    std::function<bool()> cameraTaken; // the free camera moves $camera
};

// From now on, as the manifest's view line says while the View row does, as far back as `factor` says. `manifest` and
// `factor` live as long as the game.
void start(const xm::red4::Manifest& manifest, const xm::modules::FactorChoice& factor, Calls calls);

// Where the character's eyes are while the view is out of them; none at the eyes. Any thread.
std::optional<std::array<double, 3>> eyes();

} // namespace thirdperson
