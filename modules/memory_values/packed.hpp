// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The game's packed files, read from its folder (memory/archives for their layouts): archives whose indexes its RSA
// public keys decrypt, files in them with AES-encrypted ranges, files compressed with the game's own Oodle library.
// Windows' cryptography (BCrypt) does the RSA and AES.

#include "memory/archives.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace xm::memory::packed {

// Whether the archive `name` (its index, <name>.bhd) is in `folder`: a paid add-on's may not be.
bool present(const std::filesystem::path& folder, const std::string& name);

class Archives {
public:
    // The archives named (`<folder>/<name>.bhd` and `.bdt`), each index decrypted with the first of the executable's
    // keys that gives one; `addOn`, a paid add-on's ("" none), only when it is there (failing, it is said in the log and
    // left out). "" when all the others opened, else what failed.
    std::string open(const std::filesystem::path& folder, const std::vector<std::string>& names, const std::string& addOn);

    // A file of the archives by its path, decrypted, or the one a mod puts in its place (me3's packages: core/mod_loader);
    // none when no archive holds it or it cannot be read.
    std::optional<std::vector<std::uint8_t>> read(const std::string& path) const;
    // `size` bytes of it from `offset` (a file within a container held whole in the archive), decrypted where its
    // ranges cross them; none when it cannot be read.
    std::optional<std::vector<std::uint8_t>> readPart(const std::string& path, std::uint64_t offset, std::uint64_t size) const;

private:
    struct Archive {
        std::filesystem::path data;
        std::vector<std::uint8_t> index; // decrypted
        std::unordered_map<std::uint64_t, archives::ArchiveFile> files;
    };
    std::vector<Archive> archives_;
    std::vector<std::filesystem::path> mods_; // the folders of files replacing the archives', the first one that has it wins

    struct Located {
        const Archive* archive = nullptr; // null: no archive holds it
        const archives::ArchiveFile* file = nullptr;
    };
    Located locate(const std::string& path) const;
    std::optional<std::filesystem::path> replaced(const std::string& path) const; // the mod's file in its place, if any
};

// A compressed file (DCX) unpacked: with the game's Oodle library (its folder's oo2core*.dll, KRAK), or zlib (DFLT, the
// mods' files); none when it is not one, or another compression.
std::optional<std::vector<std::uint8_t>> unpack(const std::filesystem::path& folder, std::span<const std::uint8_t> file);

// The RGBA pixels of a compressed file's first texture; empty with `error` when it cannot be unpacked or decoded.
std::vector<std::uint8_t> pixels(const std::filesystem::path& folder, const std::optional<std::vector<std::uint8_t>>& file, int& width,
                                 int& height, std::string& error);

} // namespace xm::memory::packed
