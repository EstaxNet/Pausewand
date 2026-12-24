// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A CryEngine game's own files, read from its paks (zip archives) without the engine: item pictures (DDS files) for the
// menu's tiles. Only read, never written; the game keeps them open too.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xm::cry {

class Pak {
public:
    // Reads the archive's table of contents. false with `error` if it is not a zip this reader handles (zip64,
    // encrypted, damaged).
    bool open(const std::filesystem::path& file, std::string& error);
    // A file's bytes (stored or deflated), by its name inside the archive in any case; nullopt if absent or damaged.
    std::optional<std::string> read(std::string_view name) const;
    // The names (lower case) of the files starting with `prefix`, in any case, in order.
    std::vector<std::string> names(std::string_view prefix) const;
    std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::uint32_t offset = 0, packed = 0, size = 0;
        std::uint16_t method = 0;
    };
    std::filesystem::path file_;
    std::unordered_map<std::string, Entry> entries_; // lower-case names
};

// A zlib stream that gives `size` bytes; none when it is damaged, gives another size, or is larger than a game's file can be.
std::optional<std::vector<std::uint8_t>> unzlib(std::span<const std::uint8_t> packed, std::size_t size);

// The pixels of a DDS file's first level, 8-bit RGBA, rows packed; empty when its format is not one of BC1, BC3, BC7 or
// 8-bit RGBA/BGRA (`error` says which).
std::vector<std::uint8_t> decodeDds(std::string_view dds, int& width, int& height, std::string& error);

// The kinds of pixels read: 8-bit RGBA or BGRA, as they are; BC1, BC2, BC3, BC7 in 4 x 4 blocks.
enum class PixelKind { Rgba, Bgra, Bc1, Bc2, Bc3, Bc7 };

// `pixels` of that kind, `width` x `height` (4096 at most each way), as 8-bit RGBA, rows packed; empty with `error` when
// they are cut short. Shared with the other engines' textures (REDengine 3's texture cache).
std::vector<std::uint8_t> decodePixels(PixelKind kind, std::string_view pixels, int width, int height, std::string& error);

} // namespace xm::cry
