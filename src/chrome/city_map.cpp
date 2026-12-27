// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "chrome/city_map.hpp"

#include "core/bytes.hpp"
#include "core/lower_case.hpp"
#include "core/path_text.hpp"
#include "cry/pak.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>

namespace xm::chrome {
namespace {

using bytes::at;

// ---- A resource pack: its header, then its tables one after the other (sections, parts, resources, where each name
// starts, the names). Offsets are counted in units of 16 bytes.

struct PackHeader {
    char magic[4];
    std::uint32_t version, flags, parts, sections, resources, nameBytes, names, unit;
};
struct PackSection {
    std::uint8_t kind, other[3];
    std::uint32_t offset, size, packed, count;
};
struct PackPart {
    std::uint8_t section, other;
    std::uint16_t resource;
    std::uint32_t offset, size, packed;
};
struct PackResource {
    std::uint8_t parts, other, kind, one;
    std::uint32_t number, firstPart;
};
constexpr std::uint32_t kPackVersion = 4, kMostEntries = 1u << 20, kOffsetUnit = 16;
constexpr std::uint8_t kTexture = 0x20; // a resource's kind; its parts: a header, then the pixels

struct TextureHeader { // at kTextureSize in the header part
    std::uint16_t width, height, depth;
    std::uint8_t format, levels; // levels: four times how many
};
constexpr std::size_t kTextureSize = 0x40;
struct PixelFormat {
    std::uint8_t number; // the engine's
    cry::PixelKind kind;
    std::uint32_t block; // bytes for 4 x 4 pixels
};
constexpr PixelFormat kFormats[] = {{0x3B, cry::PixelKind::Bc1, 8}, {0x44, cry::PixelKind::Bc7, 16}};
constexpr int kMostSide = 4096; // pixels: more is a damaged size
constexpr std::size_t kPixel = 4; // bytes of a decoded pixel: 8-bit RGBA

// Whether a part of a picture can be one: it starts within, and holds pixels.
bool real(const Cut& cut)
{
    return cut.x >= 0 && cut.y >= 0 && cut.width > 0 && cut.height > 0;
}

// The colour between four pixels (the upper two, then the lower two), `a` of the way to the right and `b` down; opaque.
void blend(const std::array<const std::uint8_t*, 4>& corners, double a, double b, std::uint8_t* out)
{
    for (int channel = 0; channel < 3; ++channel) {
        const double upper = corners[0][channel] * (1 - a) + corners[1][channel] * a;
        const double lower = corners[2][channel] * (1 - a) + corners[3][channel] * a;
        out[channel] = static_cast<std::uint8_t>(std::lround(upper * (1 - b) + lower * b));
    }
    out[3] = 0xFF;
}

// `count` records of a table, `from` moved past them; empty when the file is cut short.
template <class T>
std::vector<T> table(std::string_view bytes, std::uint64_t& from, std::uint32_t count)
{
    std::vector<T> records;
    const std::uint64_t size = std::uint64_t{count} * sizeof(T);
    if (from > bytes.size() || bytes.size() - from < size)
        return records;
    records.resize(count);
    std::memcpy(records.data(), bytes.data() + from, static_cast<std::size_t>(size));
    from += size;
    return records;
}

} // namespace

bool ResourcePack::open(const std::filesystem::path& file, std::string& error)
{
    const std::string start = bytes::ofFile(file, 0, sizeof(PackHeader));
    const auto header = at<PackHeader>(start, 0);
    if (!header || std::string_view(header->magic, sizeof(header->magic)) != "RP6L" || header->version != kPackVersion ||
        std::max({header->parts, header->sections, header->resources, header->names}) > kMostEntries || header->names < header->resources) {
        error = utf8(file.filename()) + (start.empty() ? ": not found" : ": not a resource pack of the version read");
        return false;
    }
    const std::uint64_t size = header->sections * sizeof(PackSection) + header->parts * sizeof(PackPart) +
                               header->resources * sizeof(PackResource) + std::uint64_t{header->names} * sizeof(std::uint32_t) + header->nameBytes;
    const std::string tables = bytes::ofFile(file, sizeof(PackHeader), static_cast<std::size_t>(size));
    std::uint64_t from = 0;
    const auto sections = table<PackSection>(tables, from, header->sections);
    const auto parts = table<PackPart>(tables, from, header->parts);
    const auto resources = table<PackResource>(tables, from, header->resources);
    const auto starts = table<std::uint32_t>(tables, from, header->names);
    if (tables.empty() || resources.size() != header->resources || starts.size() != header->names) {
        error = utf8(file.filename()) + ": cut short";
        return false;
    }
    const std::string_view names = std::string_view(tables).substr(static_cast<std::size_t>(from));
    const auto partAt = [&](std::uint32_t number) -> std::optional<Part> {
        if (number >= parts.size() || parts[number].section >= sections.size())
            return std::nullopt;
        const PackPart& part = parts[number];
        const PackSection& section = sections[part.section];
        if (part.packed || section.packed) // shortcut: packed parts left out, read them when a game packs its map's pictures
            return std::nullopt;
        return Part{(std::uint64_t{section.offset} + part.offset) * kOffsetUnit, part.size};
    };
    for (std::size_t i = 0; i < resources.size(); ++i) {
        if (resources[i].kind != kTexture || resources[i].parts != 2 || starts[i] >= names.size())
            continue;
        const auto head = partAt(resources[i].firstPart), pixels = partAt(resources[i].firstPart + 1);
        const std::string_view name = names.substr(starts[i]);
        if (head && pixels)
            textures_[std::string(name.substr(0, name.find('\0')))] = {*head, *pixels};
    }
    file_ = file;
    return true;
}

std::vector<std::uint8_t> ResourcePack::picture(const std::string& name, int level, int& width, int& height, std::string& error) const
{
    const auto found = textures_.find(name);
    if (found == textures_.end()) {
        error = name + ": not in the pack";
        return {};
    }
    const Resource& texture = found->second;
    const auto header = at<TextureHeader>(bytes::ofFile(file_, texture.header.offset + kTextureSize, sizeof(TextureHeader)), 0);
    const auto format = header ? std::ranges::find(kFormats, header->format, &PixelFormat::number) : std::end(kFormats);
    if (format == std::end(kFormats) || !header->width || !header->height || header->width > kMostSide || header->height > kMostSide ||
        level < 0 || level >= header->levels / 4) {
        error = name + ": not a picture of the kind read";
        return {};
    }
    const auto side = [](int whole, int at) { return std::max(whole >> at, 1); };
    const auto bytes = [&](int at) {
        return std::uint64_t{(side(header->width, at) + 3u) / 4} * ((side(header->height, at) + 3u) / 4) * format->block;
    };
    std::uint64_t before = 0;
    for (int i = 0; i < level; ++i)
        before += bytes(i);
    if (before + bytes(level) > texture.pixels.size) {
        error = name + ": cut short";
        return {};
    }
    width = side(header->width, level), height = side(header->height, level);
    return cry::decodePixels(format->kind, bytes::ofFile(file_, texture.pixels.offset + before, static_cast<std::size_t>(bytes(level))), width, height, error);
}

const CityPicture::Square& CityPicture::square(int number, int level, std::string& error)
{
    const auto [found, added] = squares_.try_emplace({number, level});
    if (added) {
        const std::string name = syntax::fill(map_.tiles, {{"n", std::to_string(number)}});
        int width = 0, height = 0;
        found->second.rgba = pack_.picture(name, level, width, height, error);
        found->second.side = !found->second.rgba.empty() && width == height ? width : 0;
    }
    return found->second;
}

std::vector<std::uint8_t> CityPicture::tile(int level, std::uint32_t x, std::uint32_t y, std::string& error)
{
    constexpr std::size_t kMostKept = 12; // squares read: 4 MB each at the first level
    if (squares_.size() > kMostKept)
        squares_.clear();
    // The tile's edges in the picture, counted in squares from its north-west corner.
    const double metres = map_.tileMetres(level);
    const double across = map_.columns / map_.width(), down = map_.rows / map_.height();
    const double left = x * metres * across, top = map_.rows - (y + 1) * metres * down;
    const double stepX = metres * across / map_.tile, stepY = metres * down / map_.tile;
    if (left >= map_.columns || top + metres * down <= 0)
        return {};
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(map_.tile) * map_.tile * kPixel);
    // A pixel of the whole picture at that level, the nearest one past an edge.
    int side = 0;
    const auto pixel = [&](int px, int py) -> const std::uint8_t* {
        px = std::clamp(px, 0, map_.columns * side - 1), py = std::clamp(py, 0, map_.rows * side - 1);
        const Square& in = square(py / side * map_.columns + px / side, level, error);
        return in.side == side ? in.rgba.data() + (static_cast<std::size_t>(py % side) * side + px % side) * kPixel : nullptr;
    };
    side = square(0, level, error).side; // every square is one size
    if (!side)
        return {};
    for (int row = 0; row < map_.tile; ++row) {
        const double v = top + (row + 0.5) * stepY;
        if (v < 0 || v >= map_.rows)
            continue;
        const double fy = v * side - 0.5;
        const int py = static_cast<int>(std::floor(fy));
        for (int column = 0; column < map_.tile; ++column) {
            const double u = left + (column + 0.5) * stepX;
            if (u >= map_.columns)
                break;
            const double fx = u * side - 0.5;
            const int px = static_cast<int>(std::floor(fx));
            const std::array corners = {pixel(px, py), pixel(px + 1, py), pixel(px, py + 1), pixel(px + 1, py + 1)};
            if (std::ranges::contains(corners, nullptr))
                continue; // a square that does not read: a hole, not no map
            blend(corners, fx - px, fy - py, rgba.data() + (static_cast<std::size_t>(row) * map_.tile + column) * kPixel);
        }
    }
    return rgba;
}

std::unordered_map<std::string, Cut> readAtlas(std::string_view file)
{
    std::unordered_map<std::string, Cut> cuts;
    std::string texture; // the one the lines are in
    for (std::size_t from = 0; from < file.size();) {
        const std::string_view line = file.substr(from, file.find('\n', from) - from);
        from += line.size() + 1;
        const auto number = [&](std::string_view key) { // its first there: the picture's own, before its borders'
            const std::size_t at = line.find(key);
            int value = 0;
            if (at == std::string_view::npos || std::from_chars(line.data() + at + key.size(), line.data() + line.size(), value).ec != std::errc{})
                return 0;
            return value;
        };
        const std::size_t open = line.find('"'), close = line.find("\":{", open + 1);
        if (open == std::string_view::npos || close == std::string_view::npos)
            continue;
        const std::string name = lowered(line.substr(open + 1, close - open - 1));
        if (line.contains("\"rectangles\":")) {
            texture = name;
            continue;
        }
        // Its clear edges are cut off, and said: top, bottom, left, right.
        const Cut cut{texture, number("\"x\":"), number("\"y\":"), number("\"w\":") - number("\"lco\":") - number("\"rco\":"),
                      number("\"h\":") - number("\"tco\":") - number("\"bco\":")};
        if (!texture.empty() && real(cut))
            cuts[name] = cut;
    }
    return cuts;
}

std::vector<std::uint8_t> cutOut(const std::vector<std::uint8_t>& rgba, int width, int height, const Cut& cut)
{
    std::vector<std::uint8_t> part;
    if (!real(cut) || cut.width > width - cut.x || cut.height > height - cut.y ||
        rgba.size() < static_cast<std::size_t>(width) * height * kPixel)
        return part;
    part.reserve(static_cast<std::size_t>(cut.width) * cut.height * kPixel);
    for (int y = cut.y; y < cut.y + cut.height; ++y) {
        const auto row = rgba.begin() + static_cast<std::ptrdiff_t>((static_cast<std::size_t>(y) * width + cut.x) * kPixel);
        part.insert(part.end(), row, row + static_cast<std::ptrdiff_t>(cut.width * kPixel));
    }
    return part;
}

std::vector<Location> readLocations(std::string_view file, std::string& error)
{
    // Its start: the list (where it lies, how many). A place told in the file is its offset, the lowest bit set; an
    // entry's: the last of each row of its placement is its place, then its kind; its item's id lies elsewhere in the file.
    constexpr std::uint64_t kPlaceBits = (std::uint64_t{1} << 48) - 2;
    constexpr std::size_t kCount = 8, kX = 0x5C, kY = 0x6C, kZ = 0x7C, kType = 0xD4, kItem = 0xF8;
    constexpr std::size_t kLongestId = 128;
    constexpr std::uint32_t kMost = 100'000;
    const auto list = at<std::uint64_t>(file, 0);
    const auto count = at<std::uint32_t>(file, kCount);
    const auto textAt = [&](std::uint64_t place) -> std::string { // the text whose place is told there; "" for none
        const auto told = at<std::uint64_t>(file, place);
        if (!told || !(*told & 1) || (*told & kPlaceBits) >= file.size())
            return "";
        const std::string_view text = file.substr(static_cast<std::size_t>(*told & kPlaceBits), kLongestId);
        return std::string(text.substr(0, text.find('\0')));
    };
    std::vector<Location> found;
    if (list && count && *count <= kMost)
        for (std::uint32_t i = 0; i < *count; ++i) {
            const auto entry = at<std::uint64_t>(file, (*list & kPlaceBits) + i * sizeof(std::uint64_t));
            const std::uint64_t from = entry ? *entry & kPlaceBits : file.size();
            const auto x = at<float>(file, from + kX), y = at<float>(file, from + kY), z = at<float>(file, from + kZ);
            const auto type = at<std::uint16_t>(file, from + kType);
            if (!x || !y || !z || !type || !std::isfinite(*x) || !std::isfinite(*y) || !std::isfinite(*z)) {
                found.clear();
                break;
            }
            found.push_back({*type, *x, *y, *z, textAt(from + kItem)});
        }
    if (found.empty())
        error = "the list of places does not read";
    return found;
}

} // namespace xm::chrome
