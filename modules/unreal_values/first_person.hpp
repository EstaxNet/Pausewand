// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's view=: what is drawn seen from the character's eyes while the View row says so, the game itself staying in third
// person; or, with behind=, from behind them in a game played in first person (outside_view.hpp). The engine asks the local player for the point of view right before each picture (ULocalPlayer::GetViewPoint): its
// place alone is changed there, so the game's camera, its aim and its walls are as before. Only while the game looks at the
// character: a cutscene, a dialogue's camera or the free camera look through something else, and keep their view. The head is
// hidden the way the engine hides a first person character from their own view (bOwnerNoSee), its shadow kept.

#include "unreal/holder.hpp"
#include "unreal/manifest.hpp"

#include <array>
#include <optional>

struct PwHost;

namespace firstperson {

// Adds the View row to the Pausewand page, and follows it. Once; `line` lives as long as the game.
void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEyes& line);

// Where the last picture was seen from, in the game's units, while it was from the character's eyes. Any thread.
std::optional<std::array<double, 3>> eyes();

} // namespace firstperson
