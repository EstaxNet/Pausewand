// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The map of a Chrome Engine game (C-Engine), read from its own files: the level's picture seen from above, which the
// engine shows for what is far away, cut in squares in a resource pack (.rpack), and the level's list of places. Only
// read, never written; the game keeps them open too.

#include "chrome/manifest.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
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

private:
    struct Part {
        std::uint64_t offset = 0;
        std::uint32_t size = 0;
    };
    struct Resource {
        Part header, pixels;
    };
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

// The level's picture as the Map tab's tiles. One thread's.
class CityPicture {
public:
    CityPicture(ResourcePack pack, const WorldMap& map) : pack_(std::move(pack)), map_(map) {}
    // The tile `x` to the east and `y` up from the map's south-west corner, at a level (its pixel 2^level of the first's),
    // 8-bit RGBA, rows packed from the north; clear past the picture's edges, empty when it is all past them.
    std::vector<std::uint8_t> tile(int level, std::uint32_t x, std::uint32_t y, std::string& error);

private:
    struct Square {
        int side = 0; // 0: none could be read
        std::vector<std::uint8_t> rgba;
    };
    const Square& square(int number, int level, std::string& error);

    ResourcePack pack_;
    const WorldMap& map_;
    std::map<std::pair<int, int>, Square> squares_; // those read lately, by number and level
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
