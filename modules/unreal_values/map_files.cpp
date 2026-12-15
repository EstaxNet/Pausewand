#include "map_files.hpp"

#include "cry/pak.hpp"
#include "unreal/containers.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>

namespace mapfiles {
namespace {

using xm::unreal::containers::Bytes;

// ---- Virtual textures: the most detailed level's tiles first in the chunk, one after the other, in Morton order (the
// column's and the row's bits in turn). A tile: BC3 blocks, its border around it, packed with zlib.

constexpr int kVirtualTile = xm::ManifestWorldMap::kChunkTile, kBorder = 4, kWithBorder = kVirtualTile + 2 * kBorder; // pixels
constexpr std::size_t kTileBytes = static_cast<std::size_t>(kWithBorder) * kWithBorder; // BC3: a byte a pixel
constexpr int kPixel = 4;                                                                // bytes, RGBA

std::size_t mortonIndex(unsigned column, unsigned row)
{
    std::size_t index = 0;
    for (unsigned bit = 0; bit < 16; ++bit)
        index |= static_cast<std::size_t>(column >> bit & 1) << (2 * bit) | static_cast<std::size_t>(row >> bit & 1) << (2 * bit + 1);
    return index;
}

// The check value ending a zlib stream (Adler-32), as its 4 bytes.
std::array<std::uint8_t, 4> checkOf(std::span<const std::uint8_t> plain)
{
    constexpr std::uint32_t kPrime = 65521;
    std::uint32_t low = 1, high = 0;
    for (const std::uint8_t byte : plain) {
        low = (low + byte) % kPrime;
        high = (high + low) % kPrime;
    }
    return {static_cast<std::uint8_t>(high >> 8), static_cast<std::uint8_t>(high), static_cast<std::uint8_t>(low >> 8), static_cast<std::uint8_t>(low)};
}

struct VirtualTexture {
    Bytes bytes;
    std::vector<std::size_t> starts; // each tile's place in the bytes, in order
};

// Where each of the first `count` tiles starts: the table saying it is in another file, so they are unpacked one after
// the other, each ending with its check value.
std::vector<std::size_t> tileStarts(const Bytes& bytes, std::size_t count)
{
    std::vector<std::size_t> starts;
    for (std::size_t at = 0; starts.size() < count && at < bytes.size();) {
        const auto rest = std::span(bytes).subspan(at);
        const auto plain = xm::cry::unzlib(rest, kTileBytes);
        if (!plain)
            break;
        const auto end = std::ranges::search(rest, checkOf(*plain));
        if (end.empty())
            break;
        starts.push_back(at);
        at += static_cast<std::size_t>(end.end() - rest.begin());
    }
    return starts;
}

// The map's file, read once (empty when it cannot be).
const VirtualTexture& textureOf(const PwHost* host, const xm::ManifestWorldMap& line)
{
    static std::mutex lock; // guards `read`: each such map has its loader's thread; what is read never changes after
    static std::map<std::string, VirtualTexture> read; // by path
    const std::lock_guard guard(lock);
    const auto [found, first] = read.try_emplace(line.path);
    if (!first)
        return found->second;
    namespace containers = xm::unreal::containers;
    const auto id = containers::chunkId(std::string_view(line.path).substr(xm::ManifestWorldMap::kChunk.size()));
    auto bytes = id ? containers::chunk(containers::folder(), *id, containers::gameOodle()) : std::nullopt;
    if (bytes) {
        const std::size_t count = static_cast<std::size_t>(line.columns) * line.rows * (line.tile / kVirtualTile) * (line.tile / kVirtualTile);
        found->second.starts = tileStarts(*bytes, count);
        found->second.bytes = std::move(*bytes);
    }
    host->log(host, std::format("map: {} tiles read from {}", found->second.starts.size(), line.path).c_str());
    return found->second;
}

// ---- The database: the game's file, opened in memory by the SQLite Windows carries (winsqlite3.dll, Windows 10 on).

struct Sqlite {
    HMODULE dll = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template <class F>
    F* function(const char* name) const
    {
        return dll ? reinterpret_cast<F*>(GetProcAddress(dll, name)) : nullptr;
    }
    int (*open)(const char*, void**) = function<int(const char*, void**)>("sqlite3_open");
    int (*close)(void*) = function<int(void*)>("sqlite3_close");
    int (*deserialize)(void*, const char*, unsigned char*, long long, long long, unsigned) =
        function<int(void*, const char*, unsigned char*, long long, long long, unsigned)>("sqlite3_deserialize");
    int (*prepare)(void*, const char*, int, void**, const char**) = function<int(void*, const char*, int, void**, const char**)>("sqlite3_prepare_v2");
    int (*step)(void*) = function<int(void*)>("sqlite3_step");
    int (*finalize)(void*) = function<int(void*)>("sqlite3_finalize");
    const unsigned char* (*text)(void*, int) = function<const unsigned char*(void*, int)>("sqlite3_column_text");
    double (*number)(void*, int) = function<double(void*, int)>("sqlite3_column_double");
    bool complete() const { return open && close && deserialize && prepare && step && finalize && text && number; }
};

constexpr int kRow = 100; // SQLITE_ROW

} // namespace

std::vector<std::uint8_t> tile(const PwHost* host, const xm::ManifestWorldMap& line, int column, int row)
{
    const VirtualTexture& texture = textureOf(host, line);
    const int across = line.tile / kVirtualTile; // virtual tiles in one of the map's, each way
    const std::size_t stride = static_cast<std::size_t>(line.tile) * kPixel;
    std::vector<std::uint8_t> out(stride * line.tile);
    for (int y = 0; y < across; ++y)
        for (int x = 0; x < across; ++x) {
            const std::size_t index = mortonIndex(static_cast<unsigned>(column * across + x), static_cast<unsigned>(row * across + y));
            const auto packed = index < texture.starts.size() ? std::span(texture.bytes).subspan(texture.starts[index]) : std::span<const std::uint8_t>();
            const auto blocks = packed.empty() ? std::nullopt : xm::cry::unzlib(packed, kTileBytes);
            if (!blocks)
                return {};
            std::string error;
            const auto pixels = xm::cry::decodePixels(xm::cry::PixelKind::Bc3, {reinterpret_cast<const char*>(blocks->data()), blocks->size()},
                                                      kWithBorder, kWithBorder, error);
            if (pixels.empty())
                return {};
            for (int down = 0; down < kVirtualTile; ++down)
                std::memcpy(out.data() + (static_cast<std::size_t>(y) * kVirtualTile + down) * stride + static_cast<std::size_t>(x) * kVirtualTile * kPixel,
                            pixels.data() + (static_cast<std::size_t>(down + kBorder) * kWithBorder + kBorder) * kPixel,
                            static_cast<std::size_t>(kVirtualTile) * kPixel);
        }
    for (std::size_t alpha = 3; alpha < out.size(); alpha += kPixel)
        out[alpha] = 0xFF; // the game uses it for something else: the map is opaque
    return out;
}

std::vector<Place> places(const PwHost* host, const std::string& path, const std::vector<xm::ManifestWorldMap::PinKind>& kinds)
{
    namespace containers = xm::unreal::containers;
    std::vector<Place> found;
    const auto fail = [&](const std::string& why) {
        host->log(host, std::format("map: {} not read: {}", path, why).c_str());
        return std::vector<Place>{};
    };
    const Sqlite sqlite;
    if (!sqlite.complete())
        return fail("no winsqlite3.dll");
    auto bytes = containers::file(containers::folder(), path, containers::gameOodle());
    if (!bytes)
        return fail("no such file in the game's .pak files");
    void* opened = nullptr;
    if (sqlite.open(":memory:", &opened) != 0)
        return fail("SQLite does not open");
    const std::unique_ptr<void, int (*)(void*)> database(opened, sqlite.close); // closed before the bytes go
    constexpr unsigned kReadOnly = 4; // SQLITE_DESERIALIZE_READONLY
    if (sqlite.deserialize(database.get(), "main", bytes->data(), static_cast<long long>(bytes->size()), static_cast<long long>(bytes->size()), kReadOnly) != 0)
        return fail("not a SQLite database");
    for (std::size_t kind = 0; kind < kinds.size(); ++kind)
        for (const xm::ManifestWorldMap::PinTable& table : kinds[kind].tables) {
            // The names are the manifest's, letters, digits and _ only (checked when it was read).
            void* statement = nullptr;
            for (const std::string_view columns : {"XPos, YPos, ZPos, *", "LocationX, LocationY, LocationZ, *"})
                if (!statement) {
                    const std::string text = std::format("SELECT {} FROM {}{}", columns, table.table,
                                                         table.column.empty() ? "" : " WHERE " + table.column + " <> 0");
                    sqlite.prepare(database.get(), text.c_str(), -1, &statement, nullptr);
                }
            if (!statement) {
                host->log(host, std::format("map: no table {} with a place in {}", table.table, path).c_str());
                continue;
            }
            while (sqlite.step(statement) == kRow) {
                const auto* name = reinterpret_cast<const char*>(sqlite.text(statement, 3)); // the table's first column
                const std::array<double, 3> at{sqlite.number(statement, 0), sqlite.number(statement, 1), sqlite.number(statement, 2)};
                if (name && std::string_view(name).starts_with(table.prefix) && at != std::array<double, 3>{}) // all 0: a row never placed
                    found.push_back({kind, name, at});
            }
            sqlite.finalize(statement);
        }
    host->log(host, std::format("map: {} places from {}", found.size(), path).c_str());
    return found;
}

} // namespace mapfiles
