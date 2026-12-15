#pragma once

// What the Map tab reads from the game's own files rather than from the engine (unreal/containers): the tiles of a
// virtual texture, which the engine never holds whole, and the places a game keeps in a SQLite database.

#include "core/manifest.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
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

} // namespace mapfiles
