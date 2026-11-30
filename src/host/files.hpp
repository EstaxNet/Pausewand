#pragma once

// The host's files: the shipped Pausewand.pak next to the ASI (modules, packs, fonts, images), never written, under the
// player's own store (settings, saved positions, what modules write), saved in the background a second at most after
// a change. An update replaces the first and never touches the second.

#include "store/layers.hpp"

#include <filesystem>

namespace xm {

// Opens <dir>\Pausewand.pak and <playerDir>\player.pak, creating the folder. A missing shipped file loads nothing; a
// damaged one, or a damaged player's store, is left as it is, nothing loaded from it nor saved. The first time, what an
// older version kept in the shipped file moves to the player's store. Returns whether the player's store can be saved.
bool openFiles(const std::filesystem::path& dir, const std::filesystem::path& playerDir);
// Both, as one: reads the player's then the shipped file, writes the player's.
Layers& files();
// Whether what is written is saved to disk (the player's store opened).
bool filesUsable();
// Starts the thread that saves the player's store when it changed, unless it could not be opened.
void startSavingFiles();

} // namespace xm
