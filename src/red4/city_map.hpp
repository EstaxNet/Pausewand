// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// REDengine 4 has no picture of its map: its map screen draws a model of the city, a few meshes (the terrain, the water,
// the roads) and the buildings as blocks kept in textures, all in world metres. Read here from the game's archives and
// drawn from above, a tile at a time, in the colours of the model's own materials.

#include "red4/manifest.hpp"
#include "red4/resources.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xm::red4 {

class CityMap {
public:
    // Reads the line's meshes and blocks; what could not be read is left out and said in `errors`. Seconds.
    CityMap(const Archives& archives, const WorldMap& line, std::vector<std::string>& errors);

    // The square of `side` metres whose south-west corner is (x, y), drawn `pixels` wide: 8-bit RGBA, north at the top.
    // Any thread.
    std::vector<std::uint8_t> draw(double x, double y, double side, int pixels) const;

private:
    using Vec = std::array<float, 3>;
    struct Mesh {
        WorldMap::Part part;
        std::vector<Vec> vertices;
        std::vector<std::uint32_t> triangles; // three vertices each
        // The rails hold their lines three times, for the model seen from near to far: dashed, plain, bold. Which one each
        // triangle is of (0 to 2), none for the other parts.
        std::vector<std::uint8_t> widths;
    };
    // A building's block: its centre and its three half sides, each turned as the block is.
    struct Block {
        Vec centre;
        std::array<Vec, 3> half;
    };
    bool readMesh(const Archives& archives, const WorldMap::Model& model, std::string& error);
    bool readBlocks(const Archives& archives, const WorldMap::Blocks& line, std::string& error);

    std::vector<Mesh> meshes_; // in the order drawn: what lies on the ground after the ground
    std::vector<Block> blocks_;
};

// A point of interest: its journal entry's hash (what the game's journal knows it by), its type ("GangWatch"), its place.
struct PointOfInterest {
    std::uint32_t entry = 0;
    std::string type;
    float x = 0, y = 0, z = 0;
};
// The points of the pins line's file whose type the journals tell; none, with `error`, when the file cannot be read.
std::vector<PointOfInterest> readPoints(const Archives& archives, const MapPins& pins, std::string& error);
// A journal entry's hash from its path ("points_of_interest/minor_activities/ma_...").
std::uint32_t journalHash(std::string_view path);

} // namespace xm::red4
