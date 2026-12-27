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
#include <utility>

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
constexpr std::uint8_t kHeights = 0; // a format of its own: a byte a pixel, how high it lies
constexpr int kMostSide = 4096; // pixels: more is a damaged size
constexpr int kShared = 1; // pixels: a relief's square may end with the next one's first row and column
constexpr std::size_t kPixel = 4; // bytes of a decoded pixel: 8-bit RGBA

// Where a pixel lies in a picture so wide, its rows packed; its number, not its bytes'.
std::size_t pixelAt(int x, int y, int width)
{
    return static_cast<std::size_t>(y) * width + x;
}

// Whether a part of a picture can be one: it starts within, and holds pixels.
bool real(const Cut& cut)
{
    return cut.x >= 0 && cut.y >= 0 && cut.width > 0 && cut.height > 0;
}

// ---- The relief drawn: a pale roof on dark ground, the light coming from the upper left.

using Colour = std::array<float, 3>;
constexpr Colour kGroundColour = {58, 66, 78}, kWaterColour = {24, 42, 58}, kRoofColour = {242, 235, 203};
constexpr int kBlock = 8; // pixels: the ground is looked for in blocks of that side...
constexpr int kReach = 6; // ...this many each way: what is narrower than two reaches stands on the ground, a hill does not
constexpr float kLowRoof = 3, kFullRoof = 6; // heights over the ground: below the first none of a roof's colour, past the second all
struct Shade { // how light a colour is: at the height 0, how much more at `height` and past it
    float least, more, height;
    float at(float value) const { return least + more * std::clamp(value / height, 0.f, 1.f); }
};
constexpr Shade kRoofShade = {0.52f, 0.36f, 45}, kGroundShade = {0.86f, 0.5f, 110}; // a roof's over the ground, the ground's own
constexpr float kShadowDrop = 0.62f; // how much lower a shadow lies at each pixel, to the right and down
constexpr float kShadowEdge = 2;     // heights a shadow takes to darken in full
constexpr float kShadow = 0.5f, kSlopeLight = 0.055f; // how much a shadow takes off; what a slope of one height a pixel adds
constexpr float kLeastLight = 0.6f, kMostLight = 1.45f;

// The picture's edges fading into the page, over so many pixels (a small map: a part of its smaller side).
constexpr int kFade = 160, kFadePart = 4;
void fadeEdges(std::vector<std::uint8_t>& rgba, int width, int height)
{
    const int fade = std::max(std::min({kFade, width / kFadePart, height / kFadePart}), 1);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int inside = std::min({x, y, width - 1 - x, height - 1 - y});
            rgba[pixelAt(x, y, width) * kPixel + 3] = static_cast<std::uint8_t>(std::min(inside, fade) * 0xFF / fade);
        }
}

// Of each value, the one `pick` keeps of those within `kReach` each way.
template <class Pick>
std::vector<std::uint8_t> around(std::vector<std::uint8_t> values, int width, int height, Pick pick)
{
    const auto along = [&](int step, int count, int lines, int nextLine) {
        const std::vector<std::uint8_t> from = values;
        const auto place = [&](int line, int i) { return static_cast<std::size_t>(line) * nextLine + static_cast<std::size_t>(i) * step; };
        for (int line = 0; line < lines; ++line)
            for (int i = 0; i < count; ++i) {
                std::uint8_t& kept = values[place(line, i)];
                for (int j = std::max(i - kReach, 0); j <= std::min(i + kReach, count - 1); ++j)
                    kept = pick(kept, from[place(line, j)]);
            }
    };
    along(1, width, height, width);
    along(width, height, width, 1);
    return values;
}

float mixed(float a, float b, float part)
{
    return a + (b - a) * part;
}

// A height a block, and between the middles of the blocks, any pixel's.
struct Ground {
    int across, down;
    std::vector<std::uint8_t> blocks;

    float under(int x, int y) const
    {
        const Between column = between(x, across), row = between(y, down);
        const std::uint8_t* const upper = blocks.data() + pixelAt(0, row.first, across);
        const std::uint8_t* const lower = blocks.data() + pixelAt(0, row.second, across);
        return mixed(mixed(upper[column.first], upper[column.second], column.part), mixed(lower[column.first], lower[column.second], column.part), row.part);
    }

private:
    struct Between { // the blocks whose middles are around a pixel, and how far it is from the first
        int first, second;
        float part;
    };
    static Between between(int pixel, int blocks)
    {
        const float at = (pixel + 0.5f) / kBlock - 0.5f;
        const int first = static_cast<int>(std::floor(at));
        return {std::clamp(first, 0, blocks - 1), std::clamp(first + 1, 0, blocks - 1), at - first};
    }
};

// The ground under what stands on it: the lowest around, then the highest of those around.
Ground groundOf(const std::vector<std::uint8_t>& heights, int width, int height)
{
    const int across = (width + kBlock - 1) / kBlock, down = (height + kBlock - 1) / kBlock;
    std::vector<std::uint8_t> lowest(static_cast<std::size_t>(across) * down, 0xFF);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            std::uint8_t& low = lowest[pixelAt(x / kBlock, y / kBlock, across)];
            low = std::min(low, heights[pixelAt(x, y, width)]);
        }
    const auto least = [](std::uint8_t a, std::uint8_t b) { return std::min(a, b); };
    const auto most = [](std::uint8_t a, std::uint8_t b) { return std::max(a, b); };
    return {across, down, around(around(std::move(lowest), across, down, least), across, down, most)};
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

const ResourcePack::Resource* ResourcePack::texture(const std::string& name, Size& size, std::string& error) const
{
    const auto found = textures_.find(name);
    if (found == textures_.end()) {
        error = name + ": not in the pack";
        return nullptr;
    }
    const auto header = at<TextureHeader>(bytes::ofFile(file_, found->second.header.offset + kTextureSize, sizeof(TextureHeader)), 0);
    if (!header || !header->width || !header->height || header->width > kMostSide || header->height > kMostSide) {
        error = name + ": not a picture of the kind read";
        return nullptr;
    }
    size = {header->width, header->height, header->format, header->levels / 4};
    return &found->second;
}

std::vector<std::uint8_t> ResourcePack::picture(const std::string& name, int level, int& width, int& height, std::string& error) const
{
    Size size;
    const Resource* const found = texture(name, size, error);
    if (!found)
        return {};
    const auto format = std::ranges::find(kFormats, size.format, &PixelFormat::number);
    if (format == std::end(kFormats) || level < 0 || level >= size.levels) {
        error = name + ": not a picture of the kind read";
        return {};
    }
    const auto side = [](int whole, int at) { return std::max(whole >> at, 1); };
    const auto bytes = [&](int at) {
        return std::uint64_t{(side(size.width, at) + 3u) / 4} * ((side(size.height, at) + 3u) / 4) * format->block;
    };
    std::uint64_t before = 0;
    for (int i = 0; i < level; ++i)
        before += bytes(i);
    if (before + bytes(level) > found->pixels.size) {
        error = name + ": cut short";
        return {};
    }
    width = side(size.width, level), height = side(size.height, level);
    return cry::decodePixels(format->kind, bytes::ofFile(file_, found->pixels.offset + before, static_cast<std::size_t>(bytes(level))), width, height, error);
}

std::string ResourcePack::heights(const std::string& name, int& width, int& height, std::string& error) const
{
    Size size;
    const Resource* const found = texture(name, size, error);
    if (!found)
        return {};
    const std::size_t bytes = static_cast<std::size_t>(size.width) * size.height;
    std::string values = size.format == kHeights && bytes <= found->pixels.size ? bytes::ofFile(file_, found->pixels.offset, bytes) : "";
    if (values.size() != bytes) {
        error = name + ": not a relief of the kind read";
        return {};
    }
    width = size.width, height = size.height;
    return values;
}

std::vector<std::uint8_t> drawRelief(const std::vector<std::uint8_t>& heights, int width, int height, int water)
{
    std::vector<std::uint8_t> rgba;
    if (width <= 0 || height <= 0 || heights.size() != static_cast<std::size_t>(width) * height)
        return rgba;
    rgba.resize(heights.size() * kPixel);
    const Ground ground = groundOf(heights, width, height);
    const auto heightAt = [&](int x, int y) {
        return static_cast<float>(heights[pixelAt(std::clamp(x, 0, width - 1), std::clamp(y, 0, height - 1), width)]);
    };
    // How high the shadows reach over each pixel of the row above, then of this one; the first of each: past the left edge.
    std::vector<float> above(static_cast<std::size_t>(width) + 1), shadows(above.size());
    std::uint8_t* out = rgba.data();
    for (int y = 0; y < height; ++y, std::swap(above, shadows)) {
        for (int x = 0; x < width; ++x, out += kPixel) {
            const float here = heightAt(x, y);
            shadows[x + 1] = x && y ? std::max(above[x], heightAt(x - 1, y - 1)) - kShadowDrop : 0;
            const float under = ground.under(x, y), over = here - under;
            const float roof = std::clamp((over - kLowRoof) / (kFullRoof - kLowRoof), 0.f, 1.f);
            const float roofLight = kRoofShade.at(over);
            const bool wet = here <= water;
            const float groundLight = wet ? 1 : kGroundShade.at(under);
            const float slope = heightAt(x + 1, y) - heightAt(x - 1, y) + heightAt(x, y + 1) - heightAt(x, y - 1);
            const float light = std::clamp(1 + slope * kSlopeLight, kLeastLight, kMostLight) *
                                (1 - kShadow * std::clamp((shadows[x + 1] - here) / kShadowEdge, 0.f, 1.f));
            const Colour& low = wet ? kWaterColour : kGroundColour;
            for (std::size_t channel = 0; channel < low.size(); ++channel)
                out[channel] = static_cast<std::uint8_t>(
                    std::min(mixed(low[channel] * groundLight, kRoofColour[channel] * roofLight, roof) * light, 255.f));
            out[3] = 0xFF;
        }
    }
    return rgba;
}

CityPicture::Relief CityPicture::readRelief(std::string& error) const
{
    const int width = map_.pixelsAcross(), across = width / map_.columns, down = map_.pixelsDown() / map_.rows;
    Relief relief{std::vector<std::uint8_t>(static_cast<std::size_t>(width) * map_.pixelsDown()), {}};
    for (int row = 0; row < map_.rows; ++row)
        for (int column = 0; column < map_.columns; ++column) {
            int squareWidth = 0, squareHeight = 0;
            const std::string name = syntax::fill(map_.tiles, {{"x", std::to_string(column)}, {"y", std::to_string(row)}});
            const std::string square = pack_.heights(name, squareWidth, squareHeight, error);
            const auto fits = [](int side, int own) { return side >= own && side <= own + kShared; };
            if (!fits(squareWidth, across) || !fits(squareHeight, down)) {
                if (!square.empty())
                    error = std::format("{}: {} x {} pixels, not what the worldmap line says", name, squareWidth, squareHeight);
                relief.holes.push_back({"", column * across, row * down, across, down}); // not no map
                continue;
            }
            for (int y = 0; y < down; ++y)
                std::memcpy(relief.heights.data() + pixelAt(column * across, row * down + y, width), square.data() + pixelAt(0, y, squareWidth),
                            static_cast<std::size_t>(across));
        }
    return relief;
}

void CityPicture::draw(std::string& error)
{
    const int width = map_.pixelsAcross(), height = map_.pixelsDown();
    Relief relief = readRelief(error);
    if (std::ssize(relief.holes) == map_.columns * map_.rows)
        return;
    if (map_.turned()) {
        std::ranges::reverse(relief.heights);
        for (Cut& hole : relief.holes)
            hole.x = width - hole.x - hole.width, hole.y = height - hole.y - hole.height;
    }
    levels_.push_back({width, height, drawRelief(relief.heights, width, height, map_.water)});
    std::vector<std::uint8_t>& rgba = levels_.back().rgba;
    fadeEdges(rgba, width, height);
    for (const Cut& hole : relief.holes) // left clear: its heights of 0 would show as water
        for (int y = hole.y; y < hole.y + hole.height; ++y)
            std::fill_n(rgba.data() + pixelAt(hole.x, y, width) * kPixel, hole.width * kPixel, std::uint8_t{0});
    while (std::ssize(levels_) < map_.levels && levels_.back().width > 1 && levels_.back().height > 1)
        levels_.push_back(halved(levels_.back()));
}

// Half as wide and high, each pixel the mean of four; an odd one left out at the top and the right, as tiles count from the lower left.
CityPicture::Level CityPicture::halved(const Level& from)
{
    Level half{from.width / 2, from.height / 2, {}};
    half.rgba.resize(static_cast<std::size_t>(half.width) * half.height * kPixel);
    const std::size_t next = static_cast<std::size_t>(from.width) * kPixel; // a row further
    for (int y = 0; y < half.height; ++y)
        for (int x = 0; x < half.width; ++x)
            for (std::size_t channel = 0; channel < kPixel; ++channel) {
                const std::uint8_t* const at = from.rgba.data() + (y * 2 + from.height % 2) * next + x * 2 * kPixel + channel;
                half.rgba[pixelAt(x, y, half.width) * kPixel + channel] =
                    static_cast<std::uint8_t>((at[0] + at[kPixel] + at[next] + at[next + kPixel] + 2) / 4);
            }
    return half;
}

std::vector<std::uint8_t> CityPicture::tile(int level, std::uint32_t x, std::uint32_t y, std::string& error)
{
    if (!std::exchange(drawn_, true))
        draw(error);
    if (level < 0 || static_cast<std::size_t>(level) >= levels_.size())
        return {};
    const Level& from = levels_[static_cast<std::size_t>(level)];
    const std::int64_t side = map_.tile, left = x * side, top = from.height - (y + 1) * side;
    if (left >= from.width || top + side <= 0)
        return {};
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(side * side) * kPixel);
    const std::size_t bytes = static_cast<std::size_t>(std::min(side, from.width - left)) * kPixel;
    for (std::int64_t row = std::max<std::int64_t>(-top, 0); row < side; ++row)
        std::memcpy(rgba.data() + row * side * kPixel, from.rgba.data() + ((top + row) * from.width + left) * kPixel, bytes);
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
        const auto row = rgba.begin() + static_cast<std::ptrdiff_t>(pixelAt(cut.x, y, width) * kPixel);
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
