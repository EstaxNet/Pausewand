// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The map of a Chrome Engine game (C-Engine), read from its own files: the level's relief seen from above, buildings
// and all, cut in squares in a resource pack (.rpack) and drawn here as a map, and the level's list of places. Only read,
// never written; the game keeps them open too.

#include "chrome/manifest.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xm::chrome {

// A resource pack: its textures by their names.
class ResourcePack {
public:
    // Reads its tables. False with `error` when it is not a pack this reader knows.
    bool open(const std::filesystem::path& file, std::string& error);
    // A texture's picture at a level of detail (0 the whole, each next one half as wide), 8-bit RGBA, rows packed; empty
    // with `error` when there is none, or its pixels are of a kind not read (BC1 and BC7 are).
    std::vector<std::uint8_t> picture(const std::string& name, int level, int& width, int& height, std::string& error) const;
    // A relief's heights at its first level, a byte a pixel, rows packed; empty with `error` when it is not one.
    std::string heights(const std::string& name, int& width, int& height, std::string& error) const;

private:
    struct Part {
        std::uint64_t offset = 0;
        std::uint32_t size = 0;
    };
    struct Resource {
        Part header, pixels;
    };
    struct Size {
        int width = 0, height = 0;
        std::uint8_t format = 0; // the engine's number
        int levels = 0;
    };
    // A texture and what its header says; null with `error` when there is none, or its size is not one.
    const Resource* texture(const std::string& name, Size& size, std::string& error) const;
    std::filesystem::path file_;
    std::unordered_map<std::string, Resource> textures_;
};

// A small picture kept in a larger one with others: that texture, and where it lies there, in pixels.
struct Cut {
    std::string texture;
    int x = 0, y = 0, width = 0, height = 0;
};
// The small pictures an .atlas file lists (JSON, a line each after their texture's), by their names in lower case; a line
// that does not read is left out.
std::unordered_map<std::string, Cut> readAtlas(std::string_view file);
// That part of a picture of 8-bit RGBA, rows packed; empty when it is not all within.
std::vector<std::uint8_t> cutOut(const std::vector<std::uint8_t>& rgba, int width, int height, const Cut& cut);

// A relief drawn as a map, 8-bit RGBA, rows packed: what stands on the ground pale, its shadow to the right and down, the
// ground dark, the water (that height and lower) darker. `heights`: a byte a pixel, the map's upper row first.
std::vector<std::uint8_t> drawRelief(const std::vector<std::uint8_t>& heights, int width, int height, int water);

// The level's relief as the Map tab's tiles, drawn whole at the first one asked. One thread's.
class CityPicture {
public:
    CityPicture(ResourcePack pack, const WorldMap& map) : pack_(std::move(pack)), map_(map) {}
    // The tile `x` to the right and `y` up from the map's lower left corner, at a level (its pixel 2^level of the first's),
    // 8-bit RGBA, rows packed from the top; fading to clear at the picture's edges, clear where a square does not read, empty
    // when it is all past them. `error`: what of the relief did not read, said once.
    std::vector<std::uint8_t> tile(int level, std::uint32_t x, std::uint32_t y, std::string& error);

private:
    struct Level {
        int width = 0, height = 0;
        std::vector<std::uint8_t> rgba;
    };
    struct Relief {
        std::vector<std::uint8_t> heights; // the whole's, a byte a pixel, from the lowest x and z
        std::vector<Cut> holes;            // the squares that do not read
    };
    static Level halved(const Level& from);
    Relief readRelief(std::string& error) const;
    void draw(std::string& error);

    ResourcePack pack_;
    const WorldMap& map_;
    bool drawn_ = false;
    std::vector<Level> levels_; // shortcut: kept for good (about 40 MB for a city of 8 km2), tiles on disk if a larger one comes
};

// A place of the level, in the game's axes (y up), and the engine's number for its kind.
struct Location {
    int type = 0;
    float x = 0, y = 0, z = 0;
    std::string item; // the id of the item lying there; "": none said
};
// The level's list of places (its .location_mgr file); none, with `error`, when it does not read as one.
std::vector<Location> readLocations(std::string_view file, std::string& error);

} // namespace xm::chrome
