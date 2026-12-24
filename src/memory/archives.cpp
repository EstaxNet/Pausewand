// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "memory/archives.hpp"

#include <charconv>
#include <cstring>

namespace xm::memory::archives {
namespace {

// The value of that type at `at` in `bytes`, little-endian; none past its end.
template <typename T>
std::optional<T> at(std::span<const std::uint8_t> bytes, std::uint64_t offset)
{
    T value{};
    if (offset > bytes.size() || sizeof(T) > bytes.size() - offset)
        return std::nullopt;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

// The same, big-endian (a DCX header's sizes).
std::optional<std::uint32_t> bigEndian(std::span<const std::uint8_t> bytes, std::uint64_t offset)
{
    if (offset > bytes.size() || 4 > bytes.size() - offset)
        return std::nullopt;
    const std::uint8_t* b = bytes.data() + offset;
    return static_cast<std::uint32_t>(b[0]) << 24 | static_cast<std::uint32_t>(b[1]) << 16 | static_cast<std::uint32_t>(b[2]) << 8 | b[3];
}

bool startsWith(std::span<const std::uint8_t> bytes, std::string_view magic)
{
    return bytes.size() >= magic.size() && std::memcmp(bytes.data(), magic.data(), magic.size()) == 0;
}

constexpr std::uint64_t kHashFactor = 0x85;
// BHD5: its count of buckets and where they lie; a bucket its count of files and where they lie; a file's header.
constexpr std::uint64_t kBucketsCountAt = 0x10, kBucketsAt = 0x14, kBucketSize = 8, kFileHeaderSize = 40;
constexpr std::uint64_t kFilePaddedAt = 8, kFileSizeAt = 12, kFileOffsetAt = 16, kFileAesAt = 32;
constexpr std::uint32_t kMostBuckets = 1u << 20, kMostFilesInBucket = 1u << 16;
// AES: its key, then its count of ranges and the ranges (two 64-bit offsets each).
constexpr std::uint64_t kAesKeySize = 16, kRangesCountAt = 16, kRangesAt = 20, kRangeSize = 16;
constexpr std::int32_t kMostRanges = 1 << 16;
// BHF4: its count of files, the size of a file's header, its names' encoding; a file's header (format 0x74: flags,
// -1, size, unpacked size, offset, id, name's offset).
constexpr std::uint64_t kContainedCountAt = 0xC, kContainedHeaderSizeAt = 0x20, kUnicodeAt = 0x30, kContainedAt = 0x40;
constexpr std::uint64_t kContainedSizeAt = 8, kContainedOffsetAt = 24, kContainedNameAt = 32, kContainedHeaderLeast = 36;
constexpr std::uint32_t kMostContained = 1u << 20;
// DCX: its unpacked and compressed sizes (big-endian), its compression's name, where its bytes start.
constexpr std::uint64_t kUnpackedAt = 0x1C, kPackedAt = 0x20, kFormatAt = 0x28, kFormatSize = 4, kBodyAt = 0x4C;
// TPF: its count of textures; a texture's data offset and size.
constexpr std::uint64_t kTexturesCountAt = 8, kTextureAt = 0x10;

// Each layout's first bytes.
constexpr std::string_view kArchiveIndexMagic = "BHD5", kContainerMagic = "BHF4", kBundleMagic = "BND4"; // a bundle: BHF4's headers, its data in the same file
constexpr std::string_view kCompressedMagic("DCX\0", 4), kTexturesMagic("TPF\0", 4);

} // namespace

bool isArchiveIndex(std::span<const std::uint8_t> bytes)
{
    return startsWith(bytes, kArchiveIndexMagic);
}

std::uint64_t pathHash(std::string_view path)
{
    std::uint64_t hash = 0;
    const auto add = [&](char c) { hash = hash * kHashFactor + static_cast<std::uint8_t>(c); };
    if (!path.starts_with('/') && !path.starts_with('\\'))
        add('/');
    for (char c : path) {
        if (c == '\\')
            c = '/';
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        add(c);
    }
    return hash;
}

std::optional<std::unordered_map<std::uint64_t, ArchiveFile>> archiveFiles(std::span<const std::uint8_t> index)
{
    const auto buckets = at<std::uint32_t>(index, kBucketsCountAt);
    const auto bucketsAt = at<std::uint32_t>(index, kBucketsAt);
    if (!isArchiveIndex(index) || !buckets || !bucketsAt || *buckets > kMostBuckets)
        return std::nullopt;
    std::unordered_map<std::uint64_t, ArchiveFile> files;
    for (std::uint32_t b = 0; b < *buckets; ++b) {
        const std::uint64_t bucket = *bucketsAt + b * kBucketSize;
        const auto count = at<std::uint32_t>(index, bucket);
        const auto first = at<std::uint32_t>(index, bucket + 4);
        if (!count || !first || *count > kMostFilesInBucket)
            return std::nullopt;
        for (std::uint32_t k = 0; k < *count; ++k) {
            const std::uint64_t header = *first + k * kFileHeaderSize;
            const auto hash = at<std::uint64_t>(index, header);
            const auto padded = at<std::uint32_t>(index, header + kFilePaddedAt);
            const auto size = at<std::uint32_t>(index, header + kFileSizeAt);
            const auto offset = at<std::uint64_t>(index, header + kFileOffsetAt);
            const auto aes = at<std::uint64_t>(index, header + kFileAesAt);
            if (!hash || !padded || !size || !offset || !aes)
                return std::nullopt;
            files[*hash] = {*padded, *size, *offset, *aes};
        }
    }
    return files;
}

std::optional<AesRanges> aesRanges(std::span<const std::uint8_t> index, std::uint64_t where)
{
    const auto count = at<std::int32_t>(index, where + kRangesCountAt);
    if (!count || *count < 0 || *count > kMostRanges || where + kAesKeySize > index.size())
        return std::nullopt;
    AesRanges aes;
    std::memcpy(aes.key, index.data() + where, kAesKeySize);
    for (std::int32_t r = 0; r < *count; ++r) {
        const auto start = at<std::int64_t>(index, where + kRangesAt + r * kRangeSize);
        const auto end = at<std::int64_t>(index, where + kRangesAt + r * kRangeSize + 8);
        if (!start || !end)
            return std::nullopt;
        if (*start >= 0 && *end > *start) // -1: an unused range
            aes.ranges.emplace_back(static_cast<std::uint64_t>(*start), static_cast<std::uint64_t>(*end));
    }
    return aes;
}

std::optional<std::vector<ContainedFile>> containedFiles(std::span<const std::uint8_t> index)
{
    const auto count = at<std::uint32_t>(index, kContainedCountAt);
    const auto headerSize = at<std::uint64_t>(index, kContainedHeaderSizeAt);
    const auto unicode = at<std::uint8_t>(index, kUnicodeAt);
    if (!(startsWith(index, kContainerMagic) || startsWith(index, kBundleMagic)) || !count || !headerSize || !unicode || *count > kMostContained ||
        *headerSize < kContainedHeaderLeast || !*unicode)
        return std::nullopt;
    std::vector<ContainedFile> files;
    for (std::uint32_t k = 0; k < *count; ++k) {
        const std::uint64_t header = kContainedAt + k * *headerSize;
        const auto size = at<std::uint64_t>(index, header + kContainedSizeAt);
        const auto offset = at<std::uint32_t>(index, header + kContainedOffsetAt);
        const auto nameAt = at<std::uint32_t>(index, header + kContainedNameAt);
        if (!size || !offset || !nameAt)
            return std::nullopt;
        ContainedFile file{.size = *size, .offset = *offset};
        for (std::uint64_t c = *nameAt;; c += 2) { // UTF-16 names: the menu's are ASCII, kept so
            const auto unit = at<std::uint16_t>(index, c);
            if (!unit)
                return std::nullopt;
            if (!*unit)
                break;
            file.name.push_back(*unit < 0x80 ? static_cast<char>(*unit) : '?');
        }
        files.push_back(std::move(file));
    }
    return files;
}

std::unordered_map<std::uint32_t, std::uint32_t> tileMasks(std::string_view xml)
{
    constexpr std::string_view kEntry = "<MapTileMask ", kId = " id=\"", kMask = " mask=\"";
    std::unordered_map<std::uint32_t, std::uint32_t> masks;
    for (std::size_t at = xml.find(kEntry); at != std::string_view::npos; at = xml.find(kEntry, at + 1)) {
        const std::string_view entry = xml.substr(at, xml.find('>', at) - at);
        const auto number = [&](std::string_view key) -> std::optional<std::uint32_t> {
            const std::size_t from = entry.find(key);
            if (from == std::string_view::npos)
                return std::nullopt;
            std::uint32_t value = 0;
            const char* begin = entry.data() + from + key.size();
            const auto [end, error] = std::from_chars(begin, entry.data() + entry.size(), value);
            return error == std::errc() && end != begin ? std::optional(value) : std::nullopt;
        };
        const auto id = number(kId), mask = number(kMask);
        if (id && mask)
            masks[*id] = *mask;
    }
    return masks;
}

// A tile's id: its level, x and y in decimal digits (two each for x and y).
constexpr std::uint32_t kLevelId = 10000, kColumnId = 100;

std::uint32_t tileId(const Tile& tile)
{
    return tile.level * kLevelId + tile.x * kColumnId + tile.y;
}

Tile tileOf(std::uint32_t id)
{
    return {id / kLevelId, id % kLevelId / kColumnId, id % kColumnId};
}

std::optional<Compressed> compressed(std::span<const std::uint8_t> file)
{
    const auto unpacked = bigEndian(file, kUnpackedAt);
    const auto packed = bigEndian(file, kPackedAt);
    if (!startsWith(file, kCompressedMagic) || !unpacked || !packed || file.size() < kBodyAt || *packed > file.size() - kBodyAt)
        return std::nullopt;
    Compressed result{.format = std::string(reinterpret_cast<const char*>(file.data() + kFormatAt), kFormatSize), .size = *unpacked};
    result.body = file.subspan(kBodyAt, *packed);
    return result;
}

std::optional<std::span<const std::uint8_t>> firstTexture(std::span<const std::uint8_t> tpf)
{
    const auto count = at<std::uint32_t>(tpf, kTexturesCountAt);
    const auto offset = at<std::uint32_t>(tpf, kTextureAt);
    const auto size = at<std::uint32_t>(tpf, kTextureAt + 4);
    if (!startsWith(tpf, kTexturesMagic) || !count || !*count || !offset || !size || *offset > tpf.size() ||
        *size > tpf.size() - *offset)
        return std::nullopt;
    return tpf.subspan(*offset, *size);
}

} // namespace xm::memory::archives
