// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "cry/pak.hpp"

#include "core/bytes.hpp"
#include "core/lower_case.hpp"
#include "core/path_text.hpp"

#define STBI_ONLY_PNG // only its zlib reader is used: a zip entry is raw deflate
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define BCDEC_IMPLEMENTATION
#include <bcdec.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>

namespace xm::cry {
namespace {

// A damaged or edited archive may give any size: none read beyond what a game file can be.
constexpr std::uint32_t kLargest = 256u << 20;

// The zip's records, each starting with its signature: their sizes, without the names and comments after them.
constexpr std::uint32_t kEndSignature = 0x06054b50, kEntrySignature = 0x02014b50, kFileSignature = 0x04034b50;
constexpr std::size_t kEndSize = 22, kEntrySize = 46, kFileSize = 30;
constexpr std::size_t kLongestComment = 0xFFFF; // after the end record
// An archive of more than 65535 files (zip64): a second end record, with wider numbers, and right before the usual one
// where it lies.
constexpr std::uint32_t kWideEndSignature = 0x06064b50, kWidePlaceSignature = 0x07064b50;
constexpr std::size_t kWideEndSize = 56, kWidePlaceSize = 20;
constexpr std::uint32_t kElsewhere = 0xFFFFFFFF; // a number too large for its place
constexpr std::uint16_t kStored = 0, kDeflated = 8; // the methods read

// A DDS file's headers, before its pixels: "DDS " and its header, then the "DX10" one for the newer formats.
constexpr std::size_t kDdsHeader = 128, kDx10Header = 20;

// The value there; 0 past the end.
template <class T>
T at(std::string_view data, std::size_t offset)
{
    return bytes::at<T>(data, offset).value_or(T{});
}

} // namespace

bool Pak::open(const std::filesystem::path& file, std::string& error)
{
    std::error_code failed;
    const std::uint64_t length = std::filesystem::file_size(file, failed);
    if (failed) {
        error = utf8(file) + " not found";
        return false;
    }
    // The end of central directory record, within the last 64 KB (its comment).
    const std::size_t tailSize = static_cast<std::size_t>(std::min<std::uint64_t>(length, kEndSize + kLongestComment));
    const std::string tail = bytes::ofFile(file, length - tailSize, tailSize);
    std::size_t end = std::string::npos;
    for (std::size_t i = tail.size() >= kEndSize ? tail.size() - kEndSize + 1 : 0; i-- > 0;)
        if (at<std::uint32_t>(tail, i) == kEndSignature) {
            end = i;
            break;
        }
    if (end == std::string::npos) {
        error = utf8(file.filename()) + ": not a zip archive";
        return false;
    }
    std::uint64_t count = at<std::uint16_t>(tail, end + 10);
    std::uint64_t directorySize = at<std::uint32_t>(tail, end + 12), directoryOffset = at<std::uint32_t>(tail, end + 16);
    if (end >= kWidePlaceSize && at<std::uint32_t>(tail, end - kWidePlaceSize) == kWidePlaceSignature) {
        // Signature, sizes and versions, then 64-bit numbers: the files, those of the table, its size, its place.
        const std::string wide = bytes::ofFile(file, at<std::uint64_t>(tail, end - kWidePlaceSize + 8), kWideEndSize);
        if (at<std::uint32_t>(wide, 0) != kWideEndSignature) {
            error = utf8(file.filename()) + ": a zip64 archive whose end does not read";
            return false;
        }
        count = at<std::uint64_t>(wide, 32), directorySize = at<std::uint64_t>(wide, 40), directoryOffset = at<std::uint64_t>(wide, 48);
    }
    if (directorySize > kLargest || directoryOffset > length || directorySize > length - directoryOffset) {
        error = utf8(file.filename()) + ": its table of contents is too large, or lies past its end";
        return false;
    }
    const std::string directory = bytes::ofFile(file, directoryOffset, static_cast<std::size_t>(directorySize));
    std::size_t p = 0;
    for (std::uint64_t i = 0; i < count && p + kEntrySize <= directory.size(); ++i) {
        if (at<std::uint32_t>(directory, p) != kEntrySignature)
            break;
        const auto flags = at<std::uint16_t>(directory, p + 8), method = at<std::uint16_t>(directory, p + 10);
        const auto nameSize = at<std::uint16_t>(directory, p + 28), extraSize = at<std::uint16_t>(directory, p + 30),
                   commentSize = at<std::uint16_t>(directory, p + 32);
        // shortcut: files past an archive's first 4 GB left out, read their wider numbers when a game's pictures are there.
        const auto offset = at<std::uint32_t>(directory, p + 42);
        if (offset != kElsewhere && !(flags & 1) && (method == kStored || method == kDeflated)) // encrypted entries left out
            entries_[lowered(std::string_view(directory).substr(p + kEntrySize, nameSize))] = {offset, at<std::uint32_t>(directory, p + 20),
                                                                                     at<std::uint32_t>(directory, p + 24), method};
        p += kEntrySize + nameSize + extraSize + commentSize;
    }
    file_ = file;
    if (entries_.empty()) {
        error = utf8(file.filename()) + ": no file read in its table of contents";
        return false;
    }
    return true;
}

std::vector<std::string> Pak::names(std::string_view prefix) const
{
    const std::string start = lowered(prefix);
    std::vector<std::string> found;
    for (const auto& [name, entry] : entries_)
        if (name.starts_with(start))
            found.push_back(name);
    std::ranges::sort(found);
    return found;
}

std::optional<std::string> Pak::read(std::string_view name) const
{
    const auto found = entries_.find(lowered(name));
    if (found == entries_.end())
        return std::nullopt;
    const Entry& entry = found->second;
    if (entry.size > kLargest || entry.packed > kLargest)
        return std::nullopt;
    const std::string header = bytes::ofFile(file_, entry.offset, kFileSize);
    if (at<std::uint32_t>(header, 0) != kFileSignature)
        return std::nullopt;
    const std::uint64_t data = std::uint64_t{entry.offset} + kFileSize + at<std::uint16_t>(header, 26) + at<std::uint16_t>(header, 28);
    const std::string packed = bytes::ofFile(file_, data, entry.packed);
    if (packed.size() != entry.packed)
        return std::nullopt;
    if (entry.method == kStored)
        return packed;
    std::string out(entry.size, '\0');
    const int made = stbi_zlib_decode_noheader_buffer(out.data(), static_cast<int>(out.size()), packed.data(), static_cast<int>(packed.size()));
    if (made != static_cast<int>(entry.size))
        return std::nullopt;
    return out;
}

std::optional<std::vector<std::uint8_t>> unzlib(std::span<const std::uint8_t> packed, std::size_t size)
{
    if (size > kLargest || packed.size() > kLargest)
        return std::nullopt;
    std::vector<std::uint8_t> out(size);
    const int made = stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(size),
                                             reinterpret_cast<const char*>(packed.data()), static_cast<int>(packed.size()));
    if (made != static_cast<int>(size))
        return std::nullopt;
    return out;
}

std::vector<std::uint8_t> decodeDds(std::string_view dds, int& width, int& height, std::string& error)
{
    if (dds.size() < kDdsHeader || dds.substr(0, 4) != "DDS ") {
        error = "not a DDS file";
        return {};
    }
    height = static_cast<int>(at<std::uint32_t>(dds, 12));
    width = static_cast<int>(at<std::uint32_t>(dds, 16));
    const auto fourCc = at<std::uint32_t>(dds, 84);
    const auto bits = at<std::uint32_t>(dds, 88), redMask = at<std::uint32_t>(dds, 92);
    const auto code = [](const char* text) { return static_cast<std::uint32_t>(text[0] | text[1] << 8 | text[2] << 16 | text[3] << 24); };
    std::size_t start = kDdsHeader;
    std::optional<PixelKind> kind;
    if (fourCc == code("DX10")) {
        start = kDdsHeader + kDx10Header;
        switch (at<std::uint32_t>(dds, kDdsHeader)) {
        case 28: case 29: kind = PixelKind::Rgba; break; // R8G8B8A8_UNORM(_SRGB)
        case 87: case 91: kind = PixelKind::Bgra; break; // B8G8R8A8_UNORM(_SRGB)
        case 71: case 72: kind = PixelKind::Bc1; break;
        case 77: case 78: kind = PixelKind::Bc3; break;
        case 98: case 99: kind = PixelKind::Bc7; break;
        default: break;
        }
    } else if (fourCc == code("DXT1")) {
        kind = PixelKind::Bc1;
    } else if (fourCc == code("DXT5")) {
        kind = PixelKind::Bc3;
    } else if (fourCc == 0 && bits == 32) {
        kind = redMask == 0xFF ? PixelKind::Rgba : PixelKind::Bgra;
    }
    if (!kind) {
        error = std::format("DDS format not read (four CC 0x{:08X})", fourCc);
        return {};
    }
    std::vector<std::uint8_t> rgba = decodePixels(*kind, dds.substr(start), width, height, error);
    if (rgba.empty())
        error = "DDS: " + error;
    return rgba;
}

constexpr int kLargestPixels = 4096; // each way: larger is a damaged size, not a picture

std::vector<std::uint8_t> decodePixels(PixelKind kind, std::string_view pixels, int width, int height, std::string& error)
{
    if (width <= 0 || height <= 0 || width > kLargestPixels || height > kLargestPixels) {
        error = std::format("{}x{} pixels", width, height);
        return {};
    }
    const auto w = static_cast<std::size_t>(width), h = static_cast<std::size_t>(height);
    std::vector<std::uint8_t> rgba(w * h * 4);
    if (kind == PixelKind::Rgba || kind == PixelKind::Bgra) {
        if (pixels.size() < rgba.size()) {
            error = "cut short";
            return {};
        }
        std::memcpy(rgba.data(), pixels.data(), rgba.size());
        if (kind == PixelKind::Bgra)
            for (std::size_t i = 0; i < rgba.size(); i += 4)
                std::swap(rgba[i], rgba[i + 2]);
        return rgba;
    }
    const std::size_t blockBytes = kind == PixelKind::Bc1 ? 8 : 16, across = (w + 3) / 4, down = (h + 3) / 4;
    if (pixels.size() < across * down * blockBytes) {
        error = "cut short";
        return {};
    }
    std::uint8_t block[4 * 4 * 4];
    for (std::size_t by = 0; by < down; ++by)
        for (std::size_t bx = 0; bx < across; ++bx) {
            const char* source = pixels.data() + (by * across + bx) * blockBytes;
            if (kind == PixelKind::Bc1)
                bcdec_bc1(source, block, 16);
            else if (kind == PixelKind::Bc2)
                bcdec_bc2(source, block, 16);
            else if (kind == PixelKind::Bc3)
                bcdec_bc3(source, block, 16);
            else
                bcdec_bc7(source, block, 16);
            for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                const std::size_t columns = std::min<std::size_t>(4, w - bx * 4);
                std::memcpy(rgba.data() + ((by * 4 + y) * w + bx * 4) * 4, block + y * 16, columns * 4);
            }
        }
    return rgba;
}

} // namespace xm::cry
