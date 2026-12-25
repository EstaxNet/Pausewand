// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the Map tab reads from the game's own files rather than from the engine (unreal/containers): the tiles of a
// virtual texture, which the engine never holds whole, and the places a game keeps in a SQLite database.

#include "unreal/manifest.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct PwHost;

namespace mapfiles {

// A tile of `line`'s map (its path a chunk's id), `column` from the left and `row` from the top, as line.tile square RGBA
// pixels; empty when the file cannot be read (said once in the log). The chunk is read at the first one and kept. Any
// thread: each map's loader has its own.
std::vector<std::uint8_t> tile(const PwHost* host, const xm::ManifestWorldMap& line, int column, int row);

// A row of the database's tables one of `kinds` lists: its kind's index, its name and its place (the world's units).
struct Place {
    std::size_t kind = 0;
    std::string name;
    std::array<double, 3> at{};
};

// Every such row but those at 0, 0, 0 (never placed). `path`: the database's in the game's .pak files. Empty, the reason in the log, when it cannot be read.
// A row's name is its first column; its place the columns XPos, YPos, ZPos or LocationX, LocationY, LocationZ.
std::vector<Place> places(const PwHost* host, const std::string& path, const std::vector<xm::ManifestWorldMap::PinKind>& kinds);

// The states by row name, whatever its case: the games' tables compare their names so (COLLATE NOCASE), and a save may spell
// one otherwise than the shipped database.
struct NoCase {
    bool operator()(const std::string& a, const std::string& b) const { return _stricmp(a.c_str(), b.c_str()) < 0; }
};
using States = std::map<std::string, int, NoCase>;

// The states a save file keeps: the rows (a name, a number) of `table`, in the SQLite database packed in the file's
// property `image`. None, the reason in the log, when it cannot be read, or not whole (the game writing it): to be tried
// again. The holder's thread.
std::optional<States> savedStates(const PwHost* host, const std::filesystem::path& file, const std::string& image, const std::string& table);

// Which of `ids` (32 hex digits each) a save file holds, as GUIDs (four little-endian ints), the file being its unpacked
// size then an Oodle stream: one flag per id. None when it cannot be read or unpacked (the game writing it). The holder's
// thread.
std::optional<std::vector<bool>> idsInSave(const PwHost* host, const std::filesystem::path& file, const std::vector<std::string>& ids);

} // namespace mapfiles
