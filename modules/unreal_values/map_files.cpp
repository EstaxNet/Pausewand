// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "map_files.hpp"

#include "cry/pak.hpp"
#include "unreal/containers.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>
#include <optional>
#include <map>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>

namespace mapfiles {
namespace {

using xm::unreal::containers::Bytes;

// ---- Virtual textures: the most detailed level's tiles first in the chunk, one after the other, in Morton order (the
// column's and the row's bits in turn). A tile: BC3 or BC1 blocks (the same for the whole
// texture), its border around it, packed with zlib.

constexpr int kVirtualTile = xm::ManifestWorldMap::kChunkTile, kBorder = 4, kWithBorder = kVirtualTile + 2 * kBorder; // pixels
constexpr std::size_t kBc3Bytes = static_cast<std::size_t>(kWithBorder) * kWithBorder; // a byte a pixel
constexpr std::size_t kBc1Bytes = kBc3Bytes / 2;                                         // half a byte a pixel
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
    std::size_t tileBytes = kBc3Bytes; // unpacked: says which blocks they are
    bool raw = false;                  // the blocks as they are, not packed with zlib
};
constexpr std::size_t kRawSlack = 50;  // a raw texture's file within 1/50 of its levels' total (their payloads, rounding)
constexpr std::size_t kLevelTiles = 4; // a texture level holds 4 times the tiles of the next one
constexpr std::size_t kRawPayload = 4; // shortcut: one game's value; read the codec payload size from the texture's asset if another differs

// Where each of the first `count` tiles starts: the table saying it is in another file, so they are unpacked one after
// the other, each ending with its check value.
std::vector<std::size_t> tileStarts(const Bytes& bytes, std::size_t count, std::size_t tileBytes)
{
    std::vector<std::size_t> starts;
    for (std::size_t at = 0; starts.size() < count && at < bytes.size();) {
        const auto rest = std::span(bytes).subspan(at);
        const auto plain = xm::cry::unzlib(rest, tileBytes);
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

// Tiles not packed: the levels one after the other, the most detailed first, all of them together 4/3 of it. Its tile
// count is a power of 4 and its blocks BC1 or BC3: the one pair that fills the file. The level of `count` tiles is read
// (a picture past the tile loader's budget would be read again and again). False when none fits.
bool rawStarts(std::size_t size, std::size_t count, std::vector<std::size_t>& starts, std::size_t& tileBytes)
{
    for (const std::size_t bytes : {kBc1Bytes, kBc3Bytes})
        for (std::size_t first = 1; first * bytes <= size; first *= kLevelTiles) {
            const double whole = static_cast<double>(first * bytes) * kLevelTiles / (kLevelTiles - 1); // every level together
            if (std::abs(whole - static_cast<double>(size)) > static_cast<double>(size) / kRawSlack || first < count)
                continue;
            std::size_t at = 0, tiles = first;
            for (; tiles > count; tiles /= kLevelTiles)
                at += kRawPayload + tiles * bytes;
            if (tiles != count) // no level of `count` tiles (not a power of 4): the levels' starts would be wrong
                return false;
            if (at + kRawPayload + count * bytes > size)
                return false;
            for (std::size_t i = 0; i < count; ++i)
                starts.push_back(at + kRawPayload + i * bytes);
            tileBytes = bytes;
            return true;
        }
    return false;
}

// A tile's blocks from its bytes on: as they are (raw), or unpacked with zlib; none when there are too few.
std::optional<Bytes> tileBlocks(const VirtualTexture& texture, std::span<const std::uint8_t> packed)
{
    if (packed.empty() || (texture.raw && packed.size() < texture.tileBytes))
        return std::nullopt;
    return texture.raw ? std::optional(Bytes(packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(texture.tileBytes)))
                       : xm::cry::unzlib(packed, texture.tileBytes);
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
        for (const std::size_t tileBytes : {kBc3Bytes, kBc1Bytes})
            if (found->second.starts.empty())
                found->second.starts = tileStarts(*bytes, count, found->second.tileBytes = tileBytes);
        if (found->second.starts.empty()) // Unreal 5: not packed, each level after its 4 bytes of codec payload
            found->second.raw = rawStarts(bytes->size(), count, found->second.starts, found->second.tileBytes);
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

constexpr int kRow = 100, kDone = 101; // SQLITE_ROW, SQLITE_DONE

const Sqlite& sqlite()
{
    static const Sqlite loaded;
    return loaded;
}

// A database in memory, read only. Its bytes outlive it.
class Database {
public:
    // Why it cannot be read; "" when it can.
    std::string open(std::span<std::uint8_t> bytes)
    {
        constexpr unsigned kReadOnly = 4; // SQLITE_DESERIALIZE_READONLY
        if (!sqlite().complete())
            return "no winsqlite3.dll";
        void* opened = nullptr;
        if (sqlite().open(":memory:", &opened) != 0)
            return "SQLite does not open";
        database_.reset(opened);
        const auto size = static_cast<long long>(bytes.size());
        return sqlite().deserialize(opened, "main", bytes.data(), size, size, kReadOnly) == 0 ? "" : "not a SQLite database";
    }
    // `each` called for every row the query gives, with the statement to read its columns from; false when it is refused,
    // or stops before the last row (a damaged database).
    template <class Each>
    bool rows(const std::string& query, Each each) const
    {
        void* statement = nullptr;
        if (sqlite().prepare(database_.get(), query.c_str(), -1, &statement, nullptr) != 0 || !statement)
            return false;
        int result = 0;
        while ((result = sqlite().step(statement)) == kRow)
            each(statement);
        sqlite().finalize(statement);
        return result == kDone;
    }

private:
    struct Close {
        void operator()(void* opened) const { sqlite().close(opened); }
    };
    std::unique_ptr<void, Close> database_;
};

// A text column; "" for none.
std::string textAt(void* statement, int column)
{
    const auto* text = reinterpret_cast<const char*>(sqlite().text(statement, column));
    return text ? text : "";
}

// ---- A save file's property holding packed bytes (an array of them): the engine's chunks one after the other, each a
// mark, the size its blocks have once unpacked, the whole's sizes, each block's two sizes, then the blocks (Oodle). An
// older save of the same game has them as they are, without chunks.

constexpr std::uint64_t kChunkMark = 0x9E2A83C1;
constexpr std::uint64_t kMostImage = 256u << 20; // more: misread

// A save file's bytes, read at once and the file let go before anything is made of them: the game cannot write its save
// while it is open here. None when it cannot be read whole.
std::optional<Bytes> readAtOnce(const std::filesystem::path& file)
{
    const HANDLE opened = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (opened == INVALID_HANDLE_VALUE)
        return std::nullopt;
    LARGE_INTEGER size{};
    DWORD read = 0;
    Bytes bytes;
    if (GetFileSizeEx(opened, &size) && static_cast<std::uint64_t>(size.QuadPart) <= kMostImage)
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
    const bool whole = !bytes.empty() && ReadFile(opened, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
    CloseHandle(opened);
    return whole ? std::optional(std::move(bytes)) : std::nullopt;
}

std::optional<std::uint64_t> wordAt(std::span<const std::uint8_t> bytes, std::size_t at)
{
    std::uint64_t word = 0;
    if (at > bytes.size() || bytes.size() - at < sizeof(word))
        return std::nullopt;
    std::memcpy(&word, bytes.data() + at, sizeof(word));
    return word;
}

// The bytes of `name`'s array, unpacked; empty when there is none, it is cut short (the file being written), or it cannot be.
Bytes unpackedProperty(std::span<const std::uint8_t> save, const std::string& name, const xm::unreal::containers::Oodle& oodle)
{
    const auto after = [&](std::size_t from, const std::string& text) -> std::optional<std::size_t> {
        const auto found = std::ranges::search(save.subspan(from), std::span(reinterpret_cast<const std::uint8_t*>(text.c_str()), text.size() + 1));
        return found.empty() ? std::nullopt : std::optional(static_cast<std::size_t>(found.end() - save.begin()));
    };
    const auto property = after(0, name);
    const auto kind = property ? after(*property, "ByteProperty") : std::nullopt;
    std::uint32_t count = 0;
    constexpr std::size_t kBeforeCount = 1; // a byte: no id
    if (!kind || save.size() - *kind < kBeforeCount + sizeof(count))
        return {};
    std::memcpy(&count, save.data() + *kind + kBeforeCount, sizeof(count));
    std::size_t at = *kind + kBeforeCount + sizeof(count);
    if (count > save.size() - at)
        return {};
    save = save.first(at + count);
    if (wordAt(save, at) != kChunkMark)
        return Bytes(save.begin() + static_cast<std::ptrdiff_t>(at), save.end());
    if (!oodle)
        return {};
    Bytes out;
    while (at < save.size()) {
        constexpr std::size_t kWord = 8;
        const auto whole = wordAt(save, at + 3 * kWord);
        if (wordAt(save, at) != kChunkMark || !whole || *whole > kMostImage - out.size())
            return {};
        std::vector<std::pair<std::uint64_t, std::uint64_t>> blocks; // packed, plain
        std::size_t next = at + 4 * kWord;
        for (std::uint64_t plain = 0; plain < *whole; next += 2 * kWord) {
            const auto packed = wordAt(save, next), size = wordAt(save, next + kWord);
            if (!packed || !size || !*size || *size > *whole - plain)
                return {};
            blocks.emplace_back(*packed, *size);
            plain += *size;
        }
        for (const auto& [packed, size] : blocks) {
            const std::size_t from = out.size();
            if (packed > save.size() - next)
                return {};
            out.resize(from + static_cast<std::size_t>(size));
            if (!oodle(save.subspan(next, static_cast<std::size_t>(packed)), std::span(out).subspan(from)))
                return {};
            next += static_cast<std::size_t>(packed);
        }
        at = next;
    }
    return out;
}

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
            const auto blocks = tileBlocks(texture, packed);
            if (!blocks)
                return {};
            std::string error;
            const auto pixels = xm::cry::decodePixels(texture.tileBytes == kBc1Bytes ? xm::cry::PixelKind::Bc1 : xm::cry::PixelKind::Bc3,
                                                      {reinterpret_cast<const char*>(blocks->data()), blocks->size()},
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
    auto bytes = containers::file(containers::folder(), path, containers::gameOodle());
    if (!bytes)
        return fail("no such file in the game's .pak files");
    Database database;
    if (const std::string why = database.open(*bytes); !why.empty())
        return fail(why);
    for (std::size_t kind = 0; kind < kinds.size(); ++kind)
        for (const xm::ManifestWorldMap::PinTable& table : kinds[kind].tables) {
            // The names are the manifest's, letters, digits and _ only (checked when it was read).
            const auto read = [&](std::string_view columns) {
                const std::string where = table.column.empty() ? "" : " WHERE " + table.column + " <> 0";
                return database.rows(std::format("SELECT {}, * FROM {}{}", columns, table.table, where), [&](void* row) {
                    const std::string name = textAt(row, 3); // the table's first column
                    const std::array<double, 3> at{sqlite().number(row, 0), sqlite().number(row, 1), sqlite().number(row, 2)};
                    if (!name.empty() && name.starts_with(table.prefix) && at != std::array<double, 3>{}) // all 0: a row never placed
                        found.push_back({kind, name, at});
                });
            };
            if (!read("XPos, YPos, ZPos") && !read("LocationX, LocationY, LocationZ"))
                host->log(host, std::format("map: no table {} with a place in {}", table.table, path).c_str());
        }
    host->log(host, std::format("map: {} places from {}", found.size(), path).c_str());
    return found;
}

// A file's name, for the log.
std::string nameOf(const std::filesystem::path& file)
{
    const std::u8string name = file.filename().u8string();
    return {name.begin(), name.end()};
}

std::optional<States> savedStates(const PwHost* host, const std::filesystem::path& file, const std::string& image, const std::string& table)
{
    States states;
    const auto save = readAtOnce(file);
    Bytes bytes = save ? unpackedProperty(*save, image, xm::unreal::containers::gameOodle()) : Bytes{};
    constexpr std::string_view kHeader = "SQLite format 3"; // after the sizes the game writes first
    const auto start = std::ranges::search(bytes, kHeader, [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); });
    Database database;
    std::string why = !save ? "cannot be read now" : start.empty() ? "no whole database in " + image : database.open(std::span(start.begin(), bytes.end()));
    if (why.empty() && !database.rows("SELECT * FROM " + table, [&](void* row) {
            states[textAt(row, 0)] = static_cast<int>(sqlite().number(row, 1));
        }))
        why = "no table " + table + ", or damaged";
    const std::string say = std::format("map: {}: {}", nameOf(file), why.empty() ? std::format("{} states", states.size()) : why);
    static std::string said; // a save that cannot be read is tried again every few seconds: said once
    if (say != said)
        host->log(host, say.c_str());
    said = say;
    return why.empty() ? std::optional(std::move(states)) : std::nullopt;
}

constexpr std::size_t kGuid = 16, kWordDigits = 8, kWordBytes = 4; // a GUID's bytes; an int's hex digits and bytes

// An id's GUID as the engine writes it: its 32 hex digits as four little-endian ints (zeros when it is not 32 digits).
std::array<std::uint8_t, kGuid> guidOf(const std::string& id)
{
    std::array<std::uint8_t, kGuid> guid{};
    for (std::size_t w = 0; w < kGuid / kWordBytes && id.size() == xm::ManifestWorldMap::kIdDigits; ++w) {
        const auto word = static_cast<std::uint32_t>(std::stoul(id.substr(w * kWordDigits, kWordDigits), nullptr, 16));
        std::memcpy(guid.data() + w * kWordBytes, &word, kWordBytes);
    }
    return guid;
}

// A save file that is its unpacked size then an Oodle stream, unpacked; none when it cannot be read or unpacked.
std::optional<Bytes> unpackedSave(const std::filesystem::path& file)
{
    const auto save = readAtOnce(file);
    std::uint32_t size = 0;
    if (!save || save->size() <= sizeof(size))
        return std::nullopt;
    std::memcpy(&size, save->data(), sizeof(size));
    if (size == 0 || size > kMostImage)
        return std::nullopt;
    Bytes unpacked(size);
    const auto oodle = xm::unreal::containers::gameOodle(); // empty when the game carries no Oodle: calling it would throw
    if (!oodle || !oodle(std::span(*save).subspan(sizeof(size)), unpacked))
        return std::nullopt;
    return unpacked;
}

// Which ids the save holds: each one's GUID looked for at every offset (map_files.hpp).
std::optional<std::vector<bool>> idsInSave(const PwHost* host, const std::filesystem::path& file, const std::vector<std::string>& ids)
{
    const auto unpacked = unpackedSave(file);
    if (!unpacked)
        return std::nullopt;
    // Each id's GUID bytes, looked up at every offset of the save by its first int (one hash lookup per byte).
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> byFirst;
    std::vector<std::array<std::uint8_t, kGuid>> guids(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        guids[i] = guidOf(ids[i]);
        std::uint32_t first = 0;
        std::memcpy(&first, guids[i].data(), kWordBytes);
        byFirst[first].push_back(i);
    }
    std::vector<bool> found(ids.size(), false);
    for (std::size_t at = 0; at + kGuid <= unpacked->size(); ++at) {
        std::uint32_t first = 0;
        std::memcpy(&first, unpacked->data() + at, kWordBytes);
        if (const auto hit = byFirst.find(first); hit != byFirst.end())
            for (const std::size_t i : hit->second)
                found[i] = found[i] || std::memcmp(unpacked->data() + at, guids[i].data(), kGuid) == 0;
    }
    host->log(host, std::format("map: {}: {} of {} spawns still there", nameOf(file), std::ranges::count(found, true), ids.size()).c_str());
    return found;
}

} // namespace mapfiles
