// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory kit's Auto loot page: the hold lines with near= (memory::Loot).

#include <functional>

struct PwHost;

namespace autoloot {

// The page, when a line gives it; `saveLoaded` tells whether a save is loaded (nothing is taken without).
void addPage(const PwHost* host, std::function<bool()> saveLoaded);
// At each of the worker's passes: what the player's choices let through, taken on the game's thread.
void pass();

} // namespace autoloot
