// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's view=: the game's view moved out of the character's eyes while its switch is on (common/third_person), the
// game itself staying in first person. The engine's function that builds a camera is followed: the game's view, once
// built, is built again from where the line's Lua puts it, so that what it shows and what it leaves out agree. The
// character's head, which the game hides from its own eyes, is shown meanwhile.

#include "cry/manifest.hpp"

#include <array>
#include <functional>
#include <optional>
#include <string>

namespace thirdperson {

struct Calls {
    std::function<bool(const std::string& chunk, std::string& out)> lua; // a chunk on the game's main thread
    std::function<bool()> ready;                                         // a save is in, the view is the character's
};

// Follows the game's functions from now on, `on` the line's switch (read through atomic_ref). Once, as the module starts:
// the character is known from the game's own call about their head, made as a save loads. `manifest`, `line` and `on` live
// as long as the game.
void start(const xm::cry::Manifest& manifest, const xm::cry::Line& line, const bool* on, Calls calls);

// Where the character's eyes are while the view is out of them; none at the eyes. Any thread.
std::optional<std::array<double, 3>> eyes();

} // namespace thirdperson
