// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A game's packed files, read where it keeps them: big archives (an index, BHD5, whose blocks were encrypted with an RSA
// key, and its data, whose files may have AES-encrypted ranges), containers of files (BHF4 index, BDF4 data), compressed
// files (DCX) and textures (TPF). Pure: the bytes are read, decrypted and decompressed by the caller; here only their
// layouts.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xm::memory::archives {

// A file's 64-bit name hash in an archive's index: its path in lower case, '/' its separators, starting with one, each
// byte added to the hash times 0x85.
std::uint64_t pathHash(std::string_view path);

// A file in an archive's index (BHD5, its 64-bit form): where its data lies, how long, and where its AES key and ranges
// lie in the index (0: none).
struct ArchiveFile {
    std::uint32_t padded = 0, size = 0;
    std::uint64_t offset = 0, aesAt = 0;
};
// Whether decrypted bytes start an archive's index (BHD5): the first block tells which key decrypts it.
bool isArchiveIndex(std::span<const std::uint8_t> bytes);
// The files of an index already decrypted, by name hash; none when it is no BHD5 index.
std::optional<std::unordered_map<std::uint64_t, ArchiveFile>> archiveFiles(std::span<const std::uint8_t> index);

// A file's AES-128 key and the ranges of its data it encrypts ([start, end), each a multiple of 16 long).
struct AesRanges {
    std::uint8_t key[16] = {};
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
};
std::optional<AesRanges> aesRanges(std::span<const std::uint8_t> index, std::uint64_t at);

// A file in a container's index (BHF4, its UTF-16 names, 64-bit sizes; or a bundle, BND4: the same, its data after): its name, where its data lies in the container's
// data file, how long.
struct ContainedFile {
    std::string name; // UTF-8
    std::uint64_t size = 0;
    std::uint32_t offset = 0;
};
std::optional<std::vector<ContainedFile>> containedFiles(std::span<const std::uint8_t> index);

// A map's tile masks (an XML file, `<MapTileMask id="<level*10000 + x*100 + y>" mask="<n>"/>`): by tile id, the bits
// of the map's pieces that tile's picture depends on. Entries without both numbers are left out.
std::unordered_map<std::uint32_t, std::uint32_t> tileMasks(std::string_view xml);
// A tile's id in those masks, and back.
struct Tile {
    std::uint32_t level = 0, x = 0, y = 0;
};
std::uint32_t tileId(const Tile& tile);
Tile tileOf(std::uint32_t id);

// A compressed file (DCX): its compression ("KRAK", "DFLT"...), the size it unpacks to, and its compressed bytes.
struct Compressed {
    std::string format;
    std::uint32_t size = 0;
    std::span<const std::uint8_t> body;
};
std::optional<Compressed> compressed(std::span<const std::uint8_t> file);

// The first texture of a texture file (TPF, PC): its DDS bytes.
std::optional<std::span<const std::uint8_t>> firstTexture(std::span<const std::uint8_t> tpf);

} // namespace xm::memory::archives
