// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The host's files: the shipped Pausewand.pak next to the ASI (modules, packs, fonts, images), never written, under the
// player's own store (settings, saved positions, what modules write), saved in the background a second at most after
// a change. An update replaces the first and never touches the second.

#include "store/layers.hpp"

#include <filesystem>

namespace xm {

// Opens <dir>\Pausewand.pak and <playerDir>\player.pak, creating the folder. A missing shipped file loads nothing; a
// damaged one is left as it is, nothing loaded from it. The player's store opens by Store::openKept; one that cannot is
// left as it is, nothing loaded from it nor saved. The first time, what an
// older version kept in the shipped file moves to the player's store. Returns whether the player's store can be saved.
bool openFiles(const std::filesystem::path& dir, const std::filesystem::path& playerDir);
// Both, as one: reads the player's then the shipped file, writes the player's.
Layers& files();
// Whether what is written is saved to disk (the player's store opened, and the game not started again since).
bool filesUsable();
// Starts the thread that saves the player's store when it changed, unless it could not be opened.
void startSavingFiles();
// The player's store's cache/ folder holds what modules read from the game and can read again (an item catalog). It is
// emptied when the game's executable changes (an update): `exe`'s size and time are kept in cache/game.
void keepCacheFor(const std::filesystem::path& exe);
// Empties it now (the Pausewand page's button).
void clearCache();

} // namespace xm
