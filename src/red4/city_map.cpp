// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/city_map.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <unordered_map>

namespace xm::red4 {
namespace {

using Vec = std::array<float, 3>;

// The colours of the model's materials (3d_map_terrain.mt, 3dmap_roads.mesh, 3dmap_roads_borders.mesh, 3d_map_cubes.mt),
// red, green, blue; the water's is the terrain's at its own brightness.
constexpr Vec kTerrain = {86, 108, 136}, kWater = {22, 30, 44}, kRoads = {28, 179, 191}, kEdges = {30, 195, 200};
constexpr Vec kRails = {255, 237, 237}; // 3d_map_metro.mt
constexpr Vec kBuildings = {201, 126, 135}, kBuildingEdges = {255, 153, 165};
// The map screen's dim light: what the colours are multiplied by, at the least and the most lit.
constexpr float kGroundDark = 0.12f, kGroundLit = 0.50f, kBlockDark = 0.22f, kBlockLit = 0.62f;
constexpr float kRailsOver = 0.60f, kDashedFrom = 1.0f, kPlainFrom = 0.25f; // the rails dashed, then plain, from these pixels a metre
constexpr float kRoadsOver = 0.55f, kEdgesOver = 0.35f, kBlockEdgesOver = 0.45f; // how much of a line's colour covers
constexpr float kTallest = 300;                    // metres: a roof this high is the most lit
constexpr Vec kLight = {-0.42f, 0.42f, 0.80f};     // from the north-west, as maps are lit
constexpr int kSamples = 2;                        // each way in a pixel: the edges smoothed
constexpr float kLeastOutlined = 5;                // samples: a smaller roof keeps no outline

constexpr float kShortMost = 32767.0f, kWordMost = 65535.0f;
constexpr std::size_t kVertexBytes = 8;            // a position: four signed shorts, the last unused

float dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec cross(const Vec& a, const Vec& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
Vec plus(const Vec& a, const Vec& b, float times = 1) { return {a[0] + b[0] * times, a[1] + b[1] * times, a[2] + b[2] * times}; }
Vec times(const Vec& a, float by) { return {a[0] * by, a[1] * by, a[2] * by}; }

Vec unit(const Vec& a)
{
    const float length = std::sqrt(dot(a, a));
    return length > 0 ? times(a, 1 / length) : Vec{0, 0, 1};
}

// `v` turned by the quaternion (x, y, z, w), of length 1.
Vec turned(const Vec& v, const std::array<float, 4>& q)
{
    const Vec axis = {q[0], q[1], q[2]};
    const Vec t = times(cross(axis, v), 2);
    return plus(plus(v, t, q[3]), cross(axis, t));
}

// A "static:N" array's item `index`, a Uint32: its count first; 0 past it.
std::uint32_t staticWhole(const Node* node, std::size_t index)
{
    std::uint32_t count = 0, value = 0;
    if (!node || node->bytes.size() < 4)
        return 0;
    std::memcpy(&count, node->bytes.data(), 4);
    if (index >= count || node->bytes.size() < 4 * (index + 2))
        return 0;
    std::memcpy(&value, node->bytes.data() + 4 * (index + 1), 4);
    return value;
}

// A tile being drawn: samples from the south-west corner, each its colour and the height of what it shows.
struct Canvas {
    int side;
    float scale;       // samples a metre
    double west, south;
    std::vector<Vec> colour;
    std::vector<float> height;

    Canvas(double x, double y, double metres, int samples)
        : side(samples), scale(static_cast<float>(samples / metres)), west(x), south(y),
          colour(static_cast<std::size_t>(samples) * static_cast<std::size_t>(samples), Vec{times(kWater, 0.5f)}),
          height(colour.size(), std::numeric_limits<float>::lowest())
    {
    }
    Vec place(const Vec& world) const
    {
        return {static_cast<float>((world[0] - west)) * scale, static_cast<float>((world[1] - south)) * scale, world[2]};
    }
    std::size_t at(int x, int y) const { return static_cast<std::size_t>(y) * static_cast<std::size_t>(side) + static_cast<std::size_t>(x); }
    // Each sample a triangle (placed) covers: its index and the triangle's height there.
    template <typename Each>
    void cover(const Vec& a, const Vec& b, const Vec& c, Each each) const
    {
        const float most = static_cast<float>(side);
        const float left = std::min({a[0], b[0], c[0]}), right = std::max({a[0], b[0], c[0]});
        const float bottom = std::min({a[1], b[1], c[1]}), top = std::max({a[1], b[1], c[1]});
        if (right < 0 || top < 0 || left >= most || bottom >= most)
            return;
        const float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
        if (std::abs(area) < 1e-6f)
            return;
        const int x0 = std::max(0, static_cast<int>(std::floor(left))), x1 = std::min(side - 1, static_cast<int>(std::ceil(right)));
        const int y0 = std::max(0, static_cast<int>(std::floor(bottom))), y1 = std::min(side - 1, static_cast<int>(std::ceil(top)));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                const float u = ((px - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (py - a[1])) / area;
                const float v = ((b[0] - a[0]) * (py - a[1]) - (px - a[0]) * (b[1] - a[1])) / area;
                if (u >= 0 && v >= 0 && u + v <= 1)
                    each(at(x, y), a[2] + u * (b[2] - a[2]) + v * (c[2] - a[2]));
            }
    }
    void over(std::size_t sample, const Vec& with, float much) { colour[sample] = plus(times(colour[sample], 1 - much), with, much); }
};

} // namespace

CityMap::CityMap(const Archives& archives, const WorldMap& line, std::vector<std::string>& errors)
{
    std::string error;
    for (const WorldMap::Model& model : line.models)
        if (!readMesh(archives, model, error))
            errors.push_back(model.path + ": " + error);
    std::ranges::stable_sort(meshes_, {}, &Mesh::part);
    for (const WorldMap::Blocks& blocks : line.blocks)
        if (!readBlocks(archives, blocks, error))
            errors.push_back(blocks.path + ": " + error);
}

bool CityMap::readMesh(const Archives& archives, const WorldMap::Model& model, std::string& error)
{
    const std::vector<std::string> segments = archives.read(nameHash(model.path), error);
    const auto file = segments.size() > 1 ? readCr2w(segments[0], error) : std::nullopt;
    if (!file)
        return false;
    const std::string& buffer = segments.back(); // the vertices and the indices: the last of its buffers
    const Node* header = nullptr;
    for (const auto& [type, chunk] : file->chunks)
        if (type == "rendRenderMeshBlob")
            header = chunk.field("header");
    const Node* scale = header ? header->field("quantizationScale") : nullptr;
    const Node* offset = header ? header->field("quantizationOffset") : nullptr;
    const Node* chunks = header ? header->field("renderChunkInfos") : nullptr;
    if (!scale || !offset || !chunks) {
        error = "no mesh in it";
        return false;
    }
    Mesh mesh{model.part, {}, {}, {}};
    const std::size_t indicesAt = file->whole(header->field("indexBufferOffset"));
    constexpr const char* kAxes[] = {"X", "Y", "Z"};
    for (const Node& chunk : chunks->items) {
        const Node* vertices = chunk.field("chunkVertices");
        const Node* indices = chunk.field("chunkIndices");
        const std::size_t count = file->whole(chunk.field("numVertices")), used = file->whole(chunk.field("numIndices")) / 3 * 3;
        const std::size_t from = vertices ? staticWhole(vertices->field("byteOffsets"), 0) : 0;
        const std::size_t first = indicesAt + (indices && indices->field("teOffset") ? file->whole(indices->field("teOffset")) : 0);
        if (from + count * kVertexBytes > buffer.size() || first + used * 2 > buffer.size()) {
            error = "cut short";
            return false;
        }
        if (model.part == WorldMap::Part::Rails && used > 0 && !vertices) { // draw() reads a width for each triangle
            error = "a piece without vertices";
            return false;
        }
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (std::size_t i = 0; i < count; ++i) {
            std::int16_t raw[3];
            std::memcpy(raw, buffer.data() + from + i * kVertexBytes, sizeof raw);
            Vec at;
            for (std::size_t k = 0; k < 3; ++k)
                at[k] = static_cast<float>(raw[k]) / kShortMost * file->number(scale->field(kAxes[k])) + file->number(offset->field(kAxes[k]));
            if (model.turned) // half a turn round the world's origin
                at[0] = -at[0], at[1] = -at[1];
            mesh.vertices.push_back({at[0] + model.x, at[1] + model.y, at[2]});
        }
        for (std::size_t i = 0; i < used; ++i) {
            std::uint16_t index = 0;
            std::memcpy(&index, buffer.data() + first + i * 2, 2);
            if (index >= count) {
                error = "an index past its vertices";
                return false;
            }
            mesh.triangles.push_back(base + index);
            if (model.part != WorldMap::Part::Rails || i % 3 != 0)
                continue;
            // The vertex's colour: red, green or blue, the line's width.
            constexpr std::size_t kColoursStream = 3, kColourBytes = 8;
            const std::size_t colour = staticWhole(vertices->field("byteOffsets"), kColoursStream) + index * kColourBytes;
            if (colour + 3 > buffer.size()) {
                error = "cut short";
                return false;
            }
            mesh.widths.push_back(static_cast<std::uint8_t>(std::max_element(buffer.begin() + static_cast<std::ptrdiff_t>(colour),
                                                                            buffer.begin() + static_cast<std::ptrdiff_t>(colour + 3),
                                                                            [](char a, char b) { return static_cast<unsigned char>(a) < static_cast<unsigned char>(b); }) -
                                                           (buffer.begin() + static_cast<std::ptrdiff_t>(colour))));
        }
    }
    meshes_.push_back(std::move(mesh));
    return true;
}

// A texture of three squares side by side, 16 bits a channel: each block's place (its alpha 0: none there), its turn (a
// quaternion) and its sides.
bool CityMap::readBlocks(const Archives& archives, const WorldMap::Blocks& line, std::string& error)
{
    const std::vector<std::string> segments = archives.read(nameHash(line.path), error);
    const auto file = segments.size() > 1 ? readCr2w(segments[0], error) : std::nullopt;
    if (!file)
        return false;
    std::size_t width = 0, side = 0;
    for (const auto& [type, chunk] : file->chunks)
        if (type == "CBitmapTexture")
            width = file->whole(chunk.field("width")), side = file->whole(chunk.field("height"));
    constexpr std::size_t kTexel = 8; // four 16-bit channels
    if (side == 0 || width != side * 3 || segments[1].size() < width * side * kTexel) {
        error = "not three squares of 16-bit texels";
        return false;
    }
    const auto texel = [&](std::size_t square, std::size_t x, std::size_t y) {
        std::uint16_t raw[4];
        std::memcpy(raw, segments[1].data() + (y * width + square * side + x) * kTexel, kTexel);
        return std::array<float, 4>{static_cast<float>(raw[0]) / kWordMost, static_cast<float>(raw[1]) / kWordMost,
                                    static_cast<float>(raw[2]) / kWordMost, static_cast<float>(raw[3]) / kWordMost};
    };
    for (std::size_t y = 0; y < side; ++y)
        for (std::size_t x = 0; x < side; ++x) {
            const auto place = texel(0, x, y), sides = texel(2, x, y);
            auto turn = texel(1, x, y);
            if (place[3] == 0 || (sides[0] == 0 && sides[1] == 0))
                continue;
            float length = 0;
            for (float& part : turn)
                part = part * 2 - 1, length += part * part;
            for (float& part : turn)
                part /= std::sqrt(std::max(length, 1e-9f));
            Block block;
            for (std::size_t k = 0; k < 3; ++k)
                block.centre[k] = line.least[k] + place[k] * (line.most[k] - line.least[k]);
            for (std::size_t k = 0; k < 3; ++k) {
                Vec half{};
                half[k] = sides[k] * line.size / 2;
                block.half[k] = turned(half, turn);
            }
            blocks_.push_back(block);
        }
    return true;
}

std::vector<std::uint8_t> CityMap::draw(double x, double y, double side, int pixels) const
{
    Canvas canvas(x, y, side, pixels * kSamples);
    // A flat part's triangles overlap: each sample covered once.
    const auto lay = [&](const Mesh& mesh, const Vec& colour, float much, std::optional<std::uint8_t> width) {
        std::vector<bool> covered(canvas.colour.size());
        for (std::size_t i = 0; i + 2 < mesh.triangles.size(); i += 3)
            if (!width || mesh.widths[i / 3] == *width)
                canvas.cover(canvas.place(mesh.vertices[mesh.triangles[i]]), canvas.place(mesh.vertices[mesh.triangles[i + 1]]),
                             canvas.place(mesh.vertices[mesh.triangles[i + 2]]), [&](std::size_t sample, float) {
                                 if (!covered[sample])
                                     covered[sample] = true, canvas.over(sample, colour, much);
                             });
    };
    for (const Mesh& mesh : meshes_) {
        if (mesh.part == WorldMap::Part::Edges)
            lay(mesh, kEdges, kEdgesOver, std::nullopt);
        if (mesh.part == WorldMap::Part::Roads)
            lay(mesh, kRoads, kRoadsOver, std::nullopt);
        if (mesh.part != WorldMap::Part::Terrain && mesh.part != WorldMap::Part::Water)
            continue;
        for (std::size_t i = 0; i + 2 < mesh.triangles.size(); i += 3) {
            const Vec& a = mesh.vertices[mesh.triangles[i]];
            const Vec& b = mesh.vertices[mesh.triangles[i + 1]];
            const Vec& c = mesh.vertices[mesh.triangles[i + 2]];
            Vec normal = unit(cross(plus(b, a, -1), plus(c, a, -1)));
            if (normal[2] < 0)
                normal = times(normal, -1);
            const float lit = kGroundDark + (kGroundLit - kGroundDark) * std::max(0.0f, dot(normal, kLight));
            const Vec colour = mesh.part == WorldMap::Part::Water ? kWater : times(kTerrain, lit);
            canvas.cover(canvas.place(a), canvas.place(b), canvas.place(c), [&](std::size_t sample, float height) {
                if (height > canvas.height[sample])
                    canvas.height[sample] = height, canvas.colour[sample] = colour;
            });
        }
    }
    // The buildings over the roads, the highest on top: the faces of each block that look up.
    std::ranges::fill(canvas.height, std::numeric_limits<float>::lowest());
    for (const Block& block : blocks_) {
        const Vec middle = canvas.place(block.centre);
        float reach = 0;
        for (const Vec& half : block.half)
            reach += (std::abs(half[0]) + std::abs(half[1])) * canvas.scale;
        if (middle[0] + reach < 0 || middle[1] + reach < 0 || middle[0] - reach > static_cast<float>(canvas.side) ||
            middle[1] - reach > static_cast<float>(canvas.side))
            continue;
        for (std::size_t k = 0; k < 3; ++k) {
            const Vec up = block.half[k][2] < 0 ? times(block.half[k], -1) : block.half[k];
            const Vec normal = unit(up);
            constexpr float kEdgeOn = 0.02f; // a face seen this much from its side covers nothing
            if (normal[2] < kEdgeOn)
                continue;
            const Vec& one = block.half[(k + 1) % 3];
            const Vec& two = block.half[(k + 2) % 3];
            const Vec face = plus(block.centre, up);
            const Vec corners[4] = {canvas.place(plus(plus(face, one), two)), canvas.place(plus(plus(face, one, -1), two)),
                                    canvas.place(plus(plus(face, one, -1), two, -1)), canvas.place(plus(plus(face, one), two, -1))};
            const float high = std::clamp(face[2] / kTallest, 0.0f, 1.0f);
            const float lit = (kBlockDark + (kBlockLit - kBlockDark) * std::sqrt(high)) * (0.5f + 0.5f * std::max(0.0f, dot(normal, kLight)));
            const Vec colour = times(kBuildings, lit);
            const float wide = std::hypot(one[0], one[1]) * 2 * canvas.scale, deep = std::hypot(two[0], two[1]) * 2 * canvas.scale;
            const bool outlined = std::min(wide, deep) >= kLeastOutlined;
            const Vec centre = canvas.place(face), along = unit({one[0], one[1], 0}), across = unit({two[0], two[1], 0});
            const auto paint = [&](std::size_t sample, float height) {
                if (height <= canvas.height[sample])
                    return;
                canvas.height[sample] = height;
                canvas.colour[sample] = colour;
                if (!outlined)
                    return;
                const float sx = static_cast<float>(sample % static_cast<std::size_t>(canvas.side)) + 0.5f - centre[0];
                const float sy = static_cast<float>(sample / static_cast<std::size_t>(canvas.side)) + 0.5f - centre[1];
                constexpr float kOutline = 1.5f; // samples
                if (wide / 2 - std::abs(sx * along[0] + sy * along[1]) < kOutline || deep / 2 - std::abs(sx * across[0] + sy * across[1]) < kOutline)
                    canvas.over(sample, kBuildingEdges, kBlockEdgesOver);
            };
            canvas.cover(corners[0], corners[1], corners[2], paint);
            canvas.cover(corners[0], corners[2], corners[3], paint);
        }
    }
    const double detail = pixels / side; // pixels a metre
    const std::uint8_t width = detail >= kDashedFrom ? 0 : detail >= kPlainFrom ? 1 : 2;
    for (const Mesh& mesh : meshes_)
        if (mesh.part == WorldMap::Part::Rails)
            lay(mesh, kRails, kRailsOver, width);
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(pixels) * static_cast<std::size_t>(pixels) * 4);
    for (int row = 0; row < pixels; ++row)
        for (int column = 0; column < pixels; ++column) {
            Vec sum{};
            for (int sy = 0; sy < kSamples; ++sy)
                for (int sx = 0; sx < kSamples; ++sx)
                    sum = plus(sum, canvas.colour[canvas.at(column * kSamples + sx, (pixels - 1 - row) * kSamples + sy)]);
            std::uint8_t* out = rgba.data() + 4 * (static_cast<std::size_t>(row) * static_cast<std::size_t>(pixels) + static_cast<std::size_t>(column));
            for (std::size_t k = 0; k < 3; ++k)
                out[k] = static_cast<std::uint8_t>(std::clamp(sum[k] / (kSamples * kSamples), 0.0f, 255.0f));
            out[3] = 255;
        }
    return rgba;
}

std::uint32_t journalHash(std::string_view path)
{
    // MurmurHash3, 32 bits, with the engine's seed.
    constexpr std::uint32_t kSeed = 0x5EEDBA5E, kFirst = 0xCC9E2D51, kSecond = 0x1B873593;
    const auto mixed = [](std::uint32_t word) { return std::rotl(word * kFirst, 15) * kSecond; };
    std::uint32_t hash = kSeed;
    std::size_t at = 0;
    for (; at + 4 <= path.size(); at += 4) {
        std::uint32_t word = 0;
        std::memcpy(&word, path.data() + at, 4);
        hash = std::rotl(hash ^ mixed(word), 13) * 5 + 0xE6546B64;
    }
    std::uint32_t tail = 0;
    std::memcpy(&tail, path.data() + at, path.size() - at);
    hash ^= mixed(tail);
    hash ^= static_cast<std::uint32_t>(path.size());
    hash = (hash ^ hash >> 16) * 0x85EBCA6B;
    hash = (hash ^ hash >> 13) * 0xC2B2AE35;
    return hash ^ hash >> 16;
}

namespace {

// A String's text: its length first, in one byte, or two when long.
std::string_view textOf(const Node* node)
{
    if (!node || node->bytes.empty())
        return {};
    constexpr unsigned char kLonger = 0x40;
    const std::size_t from = static_cast<unsigned char>(node->bytes[0]) & kLonger ? 2 : 1;
    return node->bytes.substr(std::min(from, node->bytes.size()));
}

// The journal's points of interest under chunk `index`, `path` its parent's: each one's type by its entry's hash.
void readTypes(const Cr2w& journal, std::size_t index, const std::string& path, int depth, std::unordered_map<std::uint32_t, std::string>& types)
{
    constexpr int kMostDepth = 16;
    if (index >= journal.chunks.size() || depth > kMostDepth)
        return;
    const auto& [kind, entry] = journal.chunks[index];
    const std::string own = (path.empty() ? "" : path + "/") + std::string(textOf(entry.field("id"))); // the base game's root has no name
    const auto chunkOf = [&](const Node* handle) { return static_cast<std::size_t>(journal.whole(handle)) - 1; }; // from 1: 0 is none
    if (const Node* data = entry.field("mappinData"); data && kind.contains("PointOfInterest"))
        if (const std::size_t variant = chunkOf(data->field("typedVariant")); variant < journal.chunks.size())
            if (const Node* name = journal.chunks[variant].second.field("variant")) {
                std::string type = journal.name(*name);
                if (constexpr std::string_view kEnd = "Variant"; type.ends_with(kEnd))
                    type.resize(type.size() - kEnd.size());
                types[journalHash(own)] = type;
            }
    if (const Node* entries = entry.field("entries"))
        for (const Node& child : entries->items)
            readTypes(journal, chunkOf(&child), own, depth + 1, types);
}

} // namespace

std::vector<PointOfInterest> readPoints(const Archives& archives, const MapPins& pins, std::string& error)
{
    std::unordered_map<std::uint32_t, std::string> types;
    for (const std::string& path : pins.journals) {
        std::vector<std::string> segments = archives.read(nameHash(path), error);
        const auto journal = segments.empty() ? std::nullopt : readCr2w(std::move(segments[0]), error);
        for (std::size_t i = 0; journal && i < journal->chunks.size(); ++i)
            if (journal->chunks[i].first == "gameJournalRootFolderEntry")
                readTypes(*journal, i, "", 0, types);
    }
    std::vector<std::string> segments = archives.read(nameHash(pins.file), error);
    const auto file = segments.empty() ? std::nullopt : readCr2w(std::move(segments[0]), error);
    const Node* points = file && !file->chunks.empty() ? file->chunks[0].second.field("cookedData") : nullptr;
    std::vector<PointOfInterest> found;
    for (std::size_t i = 0; points && i < points->items.size(); ++i) {
        const Node& point = points->items[i];
        const Node* place = point.field("position");
        const std::uint32_t entry = file->whole(point.field("journalPathHash"));
        const auto type = types.find(entry);
        if (place && type != types.end())
            found.push_back({entry, type->second, file->number(place->field("X")), file->number(place->field("Y")), file->number(place->field("Z"))});
    }
    if (found.empty() && error.empty())
        error = "no point of interest in it";
    return found;
}

} // namespace xm::red4
