// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <filesystem>
#include <stop_token>
#include <string>

namespace xm {

// The start patches the player left on (core/start_patches, in <playerDir>\player.pak, only read), written into the code
// of `game` as soon as it is loaded, only in the very build they were found in. Until all are, or `stop`: the module takes
// over once the game draws.
void writeEarlyPatches(const std::filesystem::path& playerDir, const std::string& game, std::stop_token stop);

// The game's own code back where writeEarlyPatches wrote, once it is over: Pausewand stays off after all.
void giveBackEarlyPatches();

} // namespace xm
