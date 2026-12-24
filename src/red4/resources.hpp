// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// REDengine 4's own files, read from the game's archives without the engine: its icon atlases and their textures, for
// the menu's tiles. Read at run time from the game's folder, so that nothing of the game is shipped, and a game update
// is followed. Only read, never written; the game keeps them open too.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xm::red4 {

// The archives of a game's folders (archive\pc\content, archive\pc\ep1: each .archive in them), indexed by their files'
// paths' hashes (nameHash of the path, as the game writes it: "base\gameplay\...\item_icons0.xbm").
class Archives {
public:
    // Unpacks a segment packed with Kraken: `packed` into `size` bytes at `out`; the bytes written. The game's Oodle
    // (oo2ext_7_win64.dll's OodleLZ_Decompress) in the game; none in the tests (only stored segments read then).
    using Unpack = std::int64_t (*)(const void* packed, std::int64_t packedSize, void* out, std::int64_t size);

    // Indexes every .archive of `folders` that can be read (the first of two holding a path kept: an expansion's folder before the base's, whose files it replaces); `unpack` may be null.
    Archives(const std::vector<std::filesystem::path>& folders, Unpack unpack);

    // A file's segments, unpacked: its CR2W first, then its buffers (a texture's pixels); empty with `error` when it is
    // in no archive or cannot be read.
    std::vector<std::string> read(std::uint64_t path, std::string& error) const;

    std::size_t size() const { return files_.size(); }

private:
    struct Segment {
        std::uint64_t offset = 0;
        std::uint32_t packed = 0, size = 0;
    };
    struct File {
        std::size_t archive = 0;
        std::uint32_t first = 0, end = 0; // its segments, in its archive's
    };
    std::vector<std::filesystem::path> archives_;
    std::vector<std::vector<Segment>> segments_; // each archive's
    std::unordered_map<std::uint64_t, File> files_;
    Unpack unpack_ = nullptr;
};

// A value of a CR2W file (the engine's serialized resources): a struct's fields, an array's items, else its bytes.
struct Node {
    std::string type;                                 // its type's name ("Float", "array:inkTextureAtlasMapper")
    std::string_view bytes;                           // a plain value's bytes (a number, a name's or an import's index)
    std::vector<std::pair<std::string, Node>> fields; // a struct's (a chunk's) properties, those with a value
    std::vector<Node> items;                          // an array's
    const Node* field(std::string_view name) const;   // null when it has none by that name (its default value)
};

// A CR2W file read: its names, imports (paths of the resources it refers to) and chunks (its objects).
struct Cr2w {
    std::string data; // the file: the nodes' bytes point into it
    std::vector<std::string> names, imports;
    std::vector<std::pair<std::string, Node>> chunks; // each object's class and properties

    // Moved only: a copy's nodes would still point into the first one's data.
    Cr2w() = default;
    Cr2w(Cr2w&&) = default;
    Cr2w& operator=(Cr2w&&) = default;
    Cr2w(const Cr2w&) = delete;
    Cr2w& operator=(const Cr2w&) = delete;

    std::string name(const Node& node) const;       // a CName's or an enum's value; "" when none
    std::string import(const Node& node) const;     // a resource reference's path; "" when none
    float number(const Node* node) const;           // a Float's value; 0 when none
    std::uint32_t whole(const Node* node) const;    // a Uint32's (Uint16's, Uint8's) value; 0 when none
};

// Reads a CR2W file; none with `error` when it is not one or is cut short.
std::optional<Cr2w> readCr2w(std::string data, std::string& error);

// An icon atlas (inkTextureAtlas): its texture's path (its first slot's, the largest) and each part's rectangle in it,
// by its name's hash, as fractions of the texture (left, top, right, bottom).
struct Atlas {
    std::string texture;
    std::unordered_map<std::uint64_t, std::array<float, 4>> parts;
};
std::optional<Atlas> readAtlas(const Cr2w& file, std::string& error);

// A texture (CBitmapTexture) and its pixels' buffer, as 8-bit RGBA, upright (the engine keeps its rows bottom up), its
// size in `width` and `height`; empty with `error` when its format is not read (BC1, BC3, BC7, 8-bit RGBA).
std::vector<std::uint8_t> readTexture(const Cr2w& file, std::string_view pixels, int& width, int& height, std::string& error);

// A rectangle of `rgba` (`width` x `height`), its fractions as an atlas gives them, centered in a transparent square and
// scaled down to `side` pixels at most (averaged); empty when it holds no pixel.
std::vector<std::uint8_t> iconOf(const std::vector<std::uint8_t>& rgba, int width, int height, const std::array<float, 4>& rect,
                                 int side, int& made);

} // namespace xm::red4
