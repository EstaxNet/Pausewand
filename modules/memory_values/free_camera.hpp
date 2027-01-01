// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's free camera (freecamera lines): a camera of the game driven from the module's own thread,
// turned as the game's camera (the camera line's, which the mouse still turns) and moved along it by the game's own
// movement input (the player's keys, as the game reads them), while the freecamerahold lines keep the game showing it
// and the character still.

#include <cstdint>

struct PwHost;

namespace freecamera {

// The World page's Free camera switch, and its driver.
void start(const PwHost* host);

// Whether the free camera, on, holds the value at that address: another line writing there would fight its hold.
bool holds(std::uintptr_t address);

// Whether it is on: the view is its own.
bool isOn();

// While the free camera is on, its place (three floats, the game's axes) written there: the view shown is from it, the
// game's camera's turned as it; nothing written when off.
void placeInto(float* place);

} // namespace freecamera
