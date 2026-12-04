#pragma once

// A CryEngine game's own files, read from its paks (zip archives) without the engine: item pictures (DDS files) for the
// menu's tiles. Only read, never written; the game keeps them open too.

#include <cstdint>
#include <filesystem>
#include <optional>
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
    std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::uint32_t offset = 0, packed = 0, size = 0;
        std::uint16_t method = 0;
    };
    std::filesystem::path file_;
    std::unordered_map<std::string, Entry> entries_; // lower-case names
};

// The pixels of a DDS file's first level, 8-bit RGBA, rows packed; empty when its format is not one of BC1, BC3, BC7 or
// 8-bit RGBA/BGRA (`error` says which).
std::vector<std::uint8_t> decodeDds(std::string_view dds, int& width, int& height, std::string& error);

} // namespace xm::cry
