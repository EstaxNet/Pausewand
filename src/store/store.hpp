// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Pausewand.pak: one compressed file next to the ASI holding what players are not meant to edit (modules, packs, fonts,
// settings, saved positions), read and written in place. Names use '/' between folders ("modules/unreal_values.dll").
//
// Format, little-endian: "PWFS", version (u32), file count (u32); per file: name length (u16), name, method (u8: 0 stored,
// 1 XPRESS Huffman), size (u32), stored size (u32), stored bytes; then an FNV-1a 32 of everything before it.
// Files are kept compressed in memory and decompressed when read.

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm {

class Store {
public:
    static constexpr std::uint32_t kMaxContent = 256u << 20; // a file's bytes: far above a module's; a larger claim is damage

    // Reads `path`; an absent file is an empty store. False, with the reason, if it is unreadable or damaged.
    bool open(const std::filesystem::path& path, std::string& error);
    // The same for a store that must not be lost: one another program holds is waited for (2 s at most), one that opens is
    // copied beside it (.bak), a damaged one is kept as .damaged and that copy opened instead, `error` saying so.
    bool openKept(const std::filesystem::path& path, std::string& error);
    const std::filesystem::path& path() const { return path_; }

    // A file's content, or nullopt if there is none.
    std::optional<std::string> read(std::string_view name) const;
    // Adds or replaces a file, compressed now; on disk at the next save.
    void write(std::string name, std::string_view content);
    // Removes a file, or every file under a folder given with its final '/'. Returns how many were removed.
    std::size_t remove(std::string_view name);
    // The names starting with `prefix`, sorted.
    std::vector<std::string> list(std::string_view prefix = {}) const;

    // Something changed since the last save.
    bool dirty() const;
    // Writes the store to its path: a temporary file first, then put in place, so that a crash leaves the old one whole.
    bool save(std::string& error);

private:
    enum class Opened { Whole, Unreadable, Damaged, OtherVersion };
    Opened load(const std::filesystem::path& path, std::string& error);
    struct Entry {
        std::uint8_t method = 0;
        std::uint32_t size = 0;
        std::string stored;
    };
    mutable std::mutex lock_;
    std::filesystem::path path_;
    std::map<std::string, Entry, std::less<>> files_;
    static std::string readEntries(std::string_view in, std::uint32_t count, std::map<std::string, Entry, std::less<>>& files);
    bool dirty_ = false;
};

} // namespace xm
