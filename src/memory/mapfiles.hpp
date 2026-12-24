// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The map files of a game read through the memory kit's archives (FromSoftware's MSB): the treasures each one places,
// read with the manifest's treasures line, the characters with its foes line, and the files a treasurefiles line names.

#include "memory/manifest.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace xm::memory {

// A treasure of a map's file: its part's name (an asset's, "OBJ012_630_9000"), where the part lies in the map's frame,
// its lot (the treasures line's table's row).
struct FileTreasure {
    std::string part;
    std::array<float, 3> position{};
    std::uint32_t lot = 0;
};

// The treasures of a map's file as the archives hold it: where the game's memory has pointers, offsets from the file's
// start (a list's entries) or from the entry (a name, an event's data). Read with the treasures line's layout and its
// position; empty when it is no such file, or without a position.
std::vector<FileTreasure> fileTreasures(std::span<const std::uint8_t> file, const Treasures& line);

// A character placed in a map's file (the foes line's): its AI's and its character's row ids.
struct FileFoe {
    std::uint32_t think = 0, npc = 0;
};

// The characters of a map's file, read with the foes line's layout; empty when it is no such file.
std::vector<FileFoe> fileFoes(std::span<const std::uint8_t> file, const Foes& line);

// The files a treasurefiles line names, each its path and its map's area int (its four numbers, a byte each, the first
// highest).
std::vector<std::pair<std::string, std::uint32_t>> treasureFileNames(const TreasureFiles& line);

} // namespace xm::memory
