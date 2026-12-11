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

class Archives {
public:
    // The archives named (`<folder>/<name>.bhd` and `.bdt`), each index decrypted with the first of the executable's
    // keys that gives one. "" when all opened, else what failed.
    std::string open(const std::filesystem::path& folder, const std::vector<std::string>& names);

    // A file of the archives by its path, decrypted; none when no archive holds it or it cannot be read.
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

    struct Located {
        const Archive* archive = nullptr; // null: no archive holds it
        const archives::ArchiveFile* file = nullptr;
    };
    Located locate(const std::string& path) const;
};

// A compressed file (DCX) unpacked with the game's Oodle library (its folder's oo2core*.dll, KRAK); none when it is not
// one, or not that compression.
std::optional<std::vector<std::uint8_t>> unpack(const std::filesystem::path& folder, std::span<const std::uint8_t> file);

} // namespace xm::memory::packed
