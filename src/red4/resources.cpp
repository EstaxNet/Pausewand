// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/resources.hpp"

#include "cry/pak.hpp"
#include "red4/manifest.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <stdexcept>

namespace xm::red4 {

namespace {

// ---- Archives (RDAR): a header, then the files' data, then an index of files and segments.

constexpr char kArchiveMagic[4] = {'R', 'D', 'A', 'R'};
constexpr std::size_t kArchiveIndexAt = 8;     // the header: magic, version, then the index's offset (u64) and size (u32)
constexpr std::size_t kArchiveIndexSize = 16;  // the index's size (u32)
constexpr std::size_t kArchiveHeader = 20;     // the header's bytes read
constexpr std::size_t kIndexHeader = 28;       // the index: table offset, size, crc (u64), files, segments, dependencies
constexpr std::size_t kIndexFiles = 16;        // its counts: files, segments (u32 each)
constexpr std::size_t kIndexSegments = 20;
constexpr std::size_t kFileEntry = 56;         // a file: path hash, stamp, inline segments, segments (first, end), deps, SHA-1
constexpr std::size_t kFileSegments = 20;      // its first segment, then its end
constexpr std::size_t kFileSegmentsEnd = 24;
constexpr std::size_t kSegmentEntry = 16;      // a segment: offset (u64), packed size, size
constexpr std::size_t kSegmentPacked = 8, kSegmentSize = 12;
constexpr char kKraken[4] = {'K', 'A', 'R', 'K'}; // a packed segment's header: then its size (u32), then Kraken's bytes
constexpr std::size_t kKrakenHeader = 8;
constexpr std::uint32_t kMostSegmentBytes = 256u << 20; // a larger segment is a damaged index, not a file

template <typename T>
T at(std::string_view data, std::size_t offset)
{
    if (offset + sizeof(T) > data.size())
        throw std::runtime_error("cut short");
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return value;
}

std::string readSpan(std::ifstream& file, std::uint64_t offset, std::size_t size)
{
    std::string bytes(size, '\0');
    file.seekg(static_cast<std::streamoff>(offset));
    if (!file.read(bytes.data(), static_cast<std::streamsize>(size)))
        throw std::runtime_error("cut short");
    return bytes;
}

} // namespace

Archives::Archives(const std::vector<std::filesystem::path>& folders, Unpack unpack) : unpack_(unpack)
{
    for (const std::filesystem::path& folder : folders) {
        std::error_code missing;
        std::vector<std::filesystem::path> found;
        for (const auto& entry : std::filesystem::directory_iterator(folder, missing))
            if (entry.path().extension() == ".archive")
                found.push_back(entry.path());
        std::ranges::sort(found);
        for (const std::filesystem::path& path : found) {
            try {
                std::ifstream file(path, std::ios::binary);
                const std::string header = readSpan(file, 0, kArchiveHeader);
                if (std::memcmp(header.data(), kArchiveMagic, sizeof(kArchiveMagic)) != 0)
                    continue;
                const auto indexSize = at<std::uint32_t>(header, kArchiveIndexSize);
                if (indexSize > std::filesystem::file_size(path)) // said before it is allocated
                    throw std::runtime_error("cut short");
                const std::string index = readSpan(file, at<std::uint64_t>(header, kArchiveIndexAt), indexSize);
                const auto files = at<std::uint32_t>(index, kIndexFiles), segments = at<std::uint32_t>(index, kIndexSegments);
                const std::size_t segmentsAt = kIndexHeader + std::size_t{files} * kFileEntry;
                if (segmentsAt + std::size_t{segments} * kSegmentEntry > index.size())
                    throw std::runtime_error("cut short");
                std::vector<Segment> list(segments);
                for (std::uint32_t i = 0; i < segments; ++i) {
                    const std::size_t entry = segmentsAt + std::size_t{i} * kSegmentEntry;
                    list[i] = {at<std::uint64_t>(index, entry), at<std::uint32_t>(index, entry + kSegmentPacked),
                               at<std::uint32_t>(index, entry + kSegmentSize)};
                }
                const std::size_t archive = archives_.size();
                for (std::uint32_t i = 0; i < files; ++i) {
                    const std::size_t entry = kIndexHeader + std::size_t{i} * kFileEntry;
                    const File held{archive, at<std::uint32_t>(index, entry + kFileSegments),
                                    at<std::uint32_t>(index, entry + kFileSegmentsEnd)};
                    if (held.first <= held.end && held.end <= segments)
                        files_.try_emplace(at<std::uint64_t>(index, entry), held);
                }
                archives_.push_back(path);
                segments_.push_back(std::move(list));
            } catch (const std::exception&) {
                // a damaged or partly written archive: its files left out
            }
        }
    }
}

std::vector<std::string> Archives::read(std::uint64_t path, std::string& error) const
{
    const auto found = files_.find(path);
    if (found == files_.end()) {
        error = "in no archive";
        return {};
    }
    std::vector<std::string> parts;
    try {
        std::ifstream file(archives_[found->second.archive], std::ios::binary);
        for (std::uint32_t i = found->second.first; i < found->second.end; ++i) {
            const Segment& segment = segments_[found->second.archive][i];
            if (segment.packed > kMostSegmentBytes || segment.size > kMostSegmentBytes)
                throw std::runtime_error("a segment too large");
            std::string bytes = readSpan(file, segment.offset, segment.packed);
            if (segment.packed != segment.size) {
                const std::size_t skip = bytes.compare(0, sizeof(kKraken), kKraken, sizeof(kKraken)) == 0 ? kKrakenHeader : 0;
                if (!unpack_)
                    throw std::runtime_error("a packed segment, nothing to unpack it");
                std::string out(segment.size, '\0');
                if (bytes.size() < skip ||
                    unpack_(bytes.data() + skip, static_cast<std::int64_t>(bytes.size() - skip), out.data(), segment.size) !=
                        static_cast<std::int64_t>(segment.size))
                    throw std::runtime_error("a segment not unpacked");
                bytes = std::move(out);
            }
            parts.push_back(std::move(bytes));
        }
    } catch (const std::exception& e) {
        error = e.what();
        return {};
    }
    return parts;
}

// ---- CR2W: a header, tables (strings, names, imports, ..., exports), then each export's (chunk's) properties.

namespace {

constexpr char kCr2wMagic[4] = {'C', 'R', '2', 'W'};
constexpr std::size_t kTablesAt = 40; // after the magic and the file's header
constexpr std::size_t kTable = 12;    // offset, count (a size for the strings), CRC
constexpr int kStringsTable = 0, kNamesTable = 1, kImportsTable = 2, kExportsTable = 4;
constexpr std::size_t kNameEntry = 8, kImportEntry = 8, kExportEntry = 24; // an export: class, flags, parent, size, offset...
constexpr std::size_t kExportSize = 8, kExportOffset = 12;
constexpr int kMostDepth = 32; // structs in structs deeper than this: a damaged file

// The bytes of a plain value in an array, by its type; 0: a struct's (its fields, then a zero name).
std::size_t plainSize(std::string_view type)
{
    static const std::pair<std::string_view, std::size_t> sizes[] = {
        {"Bool", 1},   {"Uint8", 1}, {"Int8", 1},  {"Uint16", 2}, {"Int16", 2},  {"CName", 2},
        {"Uint32", 4}, {"Int32", 4}, {"Float", 4}, {"Uint64", 8}, {"Int64", 8},  {"Double", 8}, {"TweakDBID", 8}};
    for (const auto& [name, size] : sizes)
        if (type == name)
            return size;
    if (type.starts_with("raRef:") || type.starts_with("rRef:"))
        return 2; // an import's index
    if (type.starts_with("handle:") || type.starts_with("whandle:"))
        return 4; // a chunk's index
    return 0;
}

class Reader {
public:
    Reader(const Cr2w& file) : file_(file), data_(file.data) {}

    // Properties from `offset` until a zero name, or until `end`; where they stop.
    std::size_t fields(std::size_t offset, std::size_t end, std::vector<std::pair<std::string, Node>>& out, int depth)
    {
        if (depth > kMostDepth)
            throw std::runtime_error("structs too deep");
        while (offset + 4 <= end) {
            const auto name = at<std::uint16_t>(data_, offset);
            if (name == 0)
                return offset + 2;
            const auto type = at<std::uint16_t>(data_, offset + 2);
            const auto size = at<std::uint32_t>(data_, offset + 4); // counts itself
            const std::size_t valueEnd = offset + 4 + size;
            if (size < 4 || valueEnd > end)
                throw std::runtime_error("a property past its end");
            Node node{nameAt(type), {}, {}, {}};
            try {
                value(node, offset + 8, valueEnd, depth);
            } catch (const std::runtime_error&) { // a type with a form of its own (a String, a curve): kept as its bytes
                node.fields.clear(), node.items.clear();
                node.bytes = data_.substr(offset + 8, valueEnd - offset - 8);
            }
            out.emplace_back(nameAt(name), std::move(node));
            offset = valueEnd;
        }
        return offset;
    }

private:
    std::string nameAt(std::size_t index) const
    {
        if (index >= file_.names.size())
            throw std::runtime_error("a name past the table");
        return file_.names[index];
    }

    // A value's node, its bytes from `offset` to `end`.
    void value(Node& node, std::size_t offset, std::size_t end, int depth)
    {
        const std::string_view type = node.type;
        const bool array = type.starts_with("array:") || type.starts_with("[");
        if (array) {
            const std::string inner(type.starts_with("[") ? type.substr(type.find(']') + 1) : type.substr(type.find(':') + 1));
            if (offset + sizeof(std::uint32_t) > end)
                throw std::runtime_error("an array past its end");
            const auto count = at<std::uint32_t>(data_, offset);
            offset += sizeof(std::uint32_t);
            const std::size_t size = plainSize(inner);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (offset >= end) // a damaged count: each item takes a byte at least
                    throw std::runtime_error("an array past its end");
                Node item{inner, {}, {}, {}};
                if (size) {
                    if (offset + size > end)
                        throw std::runtime_error("an array past its end");
                    item.bytes = std::string_view(data_).substr(offset, size);
                    offset += size;
                } else {
                    offset = fields(offset + 1, end, item.fields, depth + 1); // a struct opens with a zero byte
                }
                node.items.push_back(std::move(item));
            }
            return;
        }
        // A struct opens with a zero byte, then its fields; anything else is a plain value (a number, an enum's name).
        if (!plainSize(type) && end - offset > 2 && data_[offset] == 0)
            fields(offset + 1, end, node.fields, depth + 1);
        else
            node.bytes = std::string_view(data_).substr(offset, end - offset);
    }

    const Cr2w& file_;
    std::string_view data_;
};

} // namespace

const Node* Node::field(std::string_view name) const
{
    for (const auto& [key, node] : fields)
        if (key == name)
            return &node;
    return nullptr;
}

std::string Cr2w::name(const Node& node) const
{
    if (node.bytes.size() < 2)
        return {};
    const auto index = at<std::uint16_t>(node.bytes, 0);
    return index < names.size() ? names[index] : std::string();
}

std::string Cr2w::import(const Node& node) const
{
    if (node.bytes.size() < 2)
        return {};
    const auto index = at<std::uint16_t>(node.bytes, 0); // from 1: 0 is none
    return index >= 1 && index <= imports.size() ? imports[index - 1] : std::string();
}

float Cr2w::number(const Node* node) const
{
    return node && node->bytes.size() >= sizeof(float) ? at<float>(node->bytes, 0) : 0.0f;
}

std::uint32_t Cr2w::whole(const Node* node) const
{
    if (!node)
        return 0;
    std::uint32_t value = 0;
    std::memcpy(&value, node->bytes.data(), std::min(node->bytes.size(), sizeof(value)));
    return value;
}

std::optional<Cr2w> readCr2w(std::string data, std::string& error)
{
    Cr2w file;
    file.data = std::move(data);
    const std::string_view bytes = file.data;
    try {
        if (bytes.size() < kTablesAt || std::memcmp(bytes.data(), kCr2wMagic, sizeof(kCr2wMagic)) != 0)
            throw std::runtime_error("not a CR2W file");
        const auto table = [&](int i, std::size_t part) { return at<std::uint32_t>(bytes, kTablesAt + i * kTable + part); };
        const std::size_t stringsAt = table(kStringsTable, 0), stringsSize = table(kStringsTable, 4);
        if (stringsAt + stringsSize > bytes.size())
            throw std::runtime_error("its strings past its end");
        const std::string_view strings = bytes.substr(stringsAt, stringsSize);
        const auto stringAt = [&](std::uint32_t offset) {
            const std::size_t stop = strings.find('\0', offset);
            if (offset > strings.size() || stop == std::string_view::npos)
                throw std::runtime_error("a string past the table");
            return std::string(strings.substr(offset, stop - offset));
        };
        for (std::uint32_t i = 0; i < table(kNamesTable, 4); ++i)
            file.names.push_back(stringAt(at<std::uint32_t>(bytes, table(kNamesTable, 0) + i * kNameEntry)));
        for (std::uint32_t i = 0; i < table(kImportsTable, 4); ++i)
            file.imports.push_back(stringAt(at<std::uint32_t>(bytes, table(kImportsTable, 0) + i * kImportEntry)));
        Reader reader(file);
        for (std::uint32_t i = 0; i < table(kExportsTable, 4); ++i) {
            const std::size_t entry = table(kExportsTable, 0) + i * kExportEntry;
            const auto klass = at<std::uint16_t>(bytes, entry);
            const std::size_t offset = at<std::uint32_t>(bytes, entry + kExportOffset);
            const std::size_t end = offset + at<std::uint32_t>(bytes, entry + kExportSize);
            if (klass >= file.names.size() || end > bytes.size() || offset >= end)
                throw std::runtime_error("an object past its end");
            Node chunk{file.names[klass], {}, {}, {}};
            reader.fields(offset + 1, end, chunk.fields, 0); // a chunk opens with a zero byte
            file.chunks.emplace_back(file.names[klass], std::move(chunk));
        }
    } catch (const std::exception& e) {
        error = e.what();
        return std::nullopt;
    }
    return file;
}

std::optional<Atlas> readAtlas(const Cr2w& file, std::string& error)
{
    const Node* slots = file.chunks.empty() ? nullptr : file.chunks[0].second.field("slots");
    const Node* first = slots && !slots->items.empty() ? &slots->items[0] : nullptr;
    const Node* texture = first ? first->field("texture") : nullptr;
    const Node* parts = first ? first->field("parts") : nullptr;
    if (!texture || !parts) {
        error = "no texture slot";
        return std::nullopt;
    }
    Atlas atlas{file.import(*texture), {}};
    for (const Node& part : parts->items) {
        const Node* name = part.field("partName");
        const Node* rect = part.field("clippingRectInUVCoords");
        if (name && rect)
            atlas.parts[nameHash(file.name(*name))] = {file.number(rect->field("Left")), file.number(rect->field("Top")),
                                                       file.number(rect->field("Right")), file.number(rect->field("Bottom"))};
    }
    if (atlas.texture.empty())
        return error = "its texture not named", std::nullopt;
    return atlas;
}

std::vector<std::uint8_t> readTexture(const Cr2w& file, std::string_view pixels, int& width, int& height, std::string& error)
{
    const Node* texture = file.chunks.empty() ? nullptr : &file.chunks[0].second;
    const Node* setup = texture ? texture->field("setup") : nullptr;
    // Its compression (none: 8-bit RGBA, the default left unwritten); the kinds of pixels read.
    const std::string compression = setup && setup->field("compression") ? file.name(*setup->field("compression")) : "TCM_None";
    static const std::pair<std::string_view, xm::cry::PixelKind> kinds[] = {
        {"TCM_None", xm::cry::PixelKind::Rgba},        {"TCM_DXTNoAlpha", xm::cry::PixelKind::Bc1},
        {"TCM_DXTAlpha", xm::cry::PixelKind::Bc3},     {"TCM_DXTAlphaLinear", xm::cry::PixelKind::Bc3},
        {"TCM_QualityColor", xm::cry::PixelKind::Bc7}};
    const auto kind = std::ranges::find(kinds, compression, &std::pair<std::string_view, xm::cry::PixelKind>::first);
    if (!texture || kind == std::end(kinds)) {
        error = texture ? "its compression, " + compression + ", not read" : "not a texture";
        return {};
    }
    width = static_cast<int>(file.whole(texture->field("width")));
    height = static_cast<int>(file.whole(texture->field("height")));
    std::vector<std::uint8_t> rgba = xm::cry::decodePixels(kind->second, pixels, width, height, error);
    // Upright: its rows bottom up in the file.
    const std::size_t row = static_cast<std::size_t>(width) * 4;
    for (std::size_t top = 0, bottom = static_cast<std::size_t>(height) - 1; !rgba.empty() && top < bottom; ++top, --bottom)
        std::swap_ranges(rgba.begin() + top * row, rgba.begin() + (top + 1) * row, rgba.begin() + bottom * row);
    return rgba;
}

std::vector<std::uint8_t> iconOf(const std::vector<std::uint8_t>& rgba, int width, int height, const std::array<float, 4>& rect,
                                 int side, int& made)
{
    const auto edge = [](float fraction, int size) { return std::clamp(static_cast<int>(std::lround(fraction * size)), 0, size); };
    const int x0 = edge(rect[0], width), y0 = edge(rect[1], height), x1 = edge(rect[2], width), y1 = edge(rect[3], height);
    const int square = std::max(x1 - x0, y1 - y0);
    made = 0;
    if (x1 <= x0 || y1 <= y0 || side <= 0 || rgba.size() < static_cast<std::size_t>(width) * height * 4)
        return {};
    made = std::min(square, side);
    // The square's corner in the texture: the rectangle centered in it (outside it: transparent).
    const int sx = x0 - (square - (x1 - x0)) / 2, sy = y0 - (square - (y1 - y0)) / 2;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(made) * made * 4);
    for (int oy = 0; oy < made; ++oy)
        for (int ox = 0; ox < made; ++ox) {
            // The texture's pixels under this one, averaged by their alpha (a transparent one gives no color).
            double color[3] = {}, alpha = 0;
            const int fromX = sx + ox * square / made, toX = sx + (ox + 1) * square / made;
            const int fromY = sy + oy * square / made, toY = sy + (oy + 1) * square / made;
            for (int y = std::max(fromY, y0); y < std::min(toY, y1); ++y)
                for (int x = std::max(fromX, x0); x < std::min(toX, x1); ++x) {
                    const std::uint8_t* p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4];
                    for (int c = 0; c < 3; ++c)
                        color[c] += p[c] * double(p[3]);
                    alpha += p[3];
                }
            const double count = double(std::max(1, toX - fromX)) * std::max(1, toY - fromY);
            std::uint8_t* q = &out[(static_cast<std::size_t>(oy) * made + ox) * 4];
            for (int c = 0; c < 3; ++c)
                q[c] = alpha > 0 ? static_cast<std::uint8_t>(std::lround(color[c] / alpha)) : 0;
            q[3] = static_cast<std::uint8_t>(std::lround(alpha / count));
        }
    return out;
}

} // namespace xm::red4
