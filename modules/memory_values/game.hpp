// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's access to the game: its memory (read and written through the process's own handle), the
// manifest's bases found by their signatures, the places followed from them, and the jobs run beside the game (its
// worker) or in it (the tick line's function). Shared by the module's parts.

#include "../common/module.hpp"
#include "core/own_memory.hpp"
#include "memory/manifest.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace game {

// Set once by pw_module_start, before any thread of the module: read-only after.
extern const xm::memory::Manifest* g_manifest; // lives as long as the game: rows point into it

using xm::modules::g_host;
using xm::modules::later;
using xm::modules::say;

// An area line's int with tiles (and a +table place's): its bytes, high to low, the map, the tile's column and row (a
// dungeon's block), a part.
constexpr unsigned kMapShift = 24, kColumnShift = 16, kRowShift = 8, kByteMask = 0xFF;
constexpr std::uint32_t columnOf(std::uint32_t area) { return (area >> kColumnShift) & kByteMask; }
constexpr std::uint32_t rowOf(std::uint32_t area) { return (area >> kRowShift) & kByteMask; }
// A table's three bytes (the map, the tile's column and row) as an area int, its part 0.
constexpr std::uint32_t areaOf(const std::uint8_t (&bytes)[3])
{
    return std::uint32_t{bytes[0]} << kMapShift | std::uint32_t{bytes[1]} << kColumnShift | std::uint32_t{bytes[2]} << kRowShift;
}
// Where a tile's own frame starts, from the map's corner along one axis: `index` its column or its row. A tile of level L
// (the area int's last byte) is 2^L first-level tiles wide, its column and row counted in its own size, its places around
// its middle: shifted by half its extra width.
constexpr std::uint32_t kMostTileLevel = 4; // past it, no tile: another version of a map
constexpr double tileStart(std::uint32_t index, std::uint32_t area, double tile)
{
    const double size = tile * static_cast<double>(1u << std::min(area & kByteMask, kMostTileLevel));
    return index * size + (size - tile) / 2;
}
static_assert(tileStart(7, 0x0A070500, 100) == 7 * 100 && tileStart(3, 0x0A030102, 100) == 3 * 400 + 150);
// The map's byte as the saved positions name it.
inline std::string mapName(std::uint32_t area) { return std::format("{:02X}", area >> kMapShift); }

// An item's ids to look up, in order: its own, then without its level (hundreds), then without its affinity too (a
// weapon's ten thousands): an upgraded or infused item is named and pictured as its plain row.
constexpr std::int32_t kLevelIds = 100, kAffinityIds = 10000;
constexpr std::array<std::int32_t, 3> itemIdsTried(std::int32_t id)
{
    return {id, id - id % kLevelIds, id - id % kAffinityIds};
}

using xm::own_memory::readAs;
using xm::own_memory::readBytes;
using xm::own_memory::readPointer;
using xm::own_memory::writeBytes;
// Whether what is at `data` (a table's row, of that id; a character, id 0) passes every filter of a line.
inline bool holds(const std::vector<xm::memory::ItemFilter>& filters, std::uint64_t id, std::uintptr_t data)
{
    return xm::memory::holdsAll(
        filters, id, [data](std::uint32_t at) { return readAs<std::uint8_t>(data + at); },
        [data](std::uint32_t at) { return readAs<std::uint16_t>(data + at); });
}

// The bases: made before the worker starts, then looked for by it (findAllBases), each usable once found.
void makeBases();
void findAllBases(const std::function<void()>& meanwhile); // `meanwhile` at each look that leaves one missing
std::uintptr_t baseNamed(const std::string& name);

inline constexpr const char* kNoSignature = "its signature was not found"; // why a +code base has no address

// The function of a +code base detoured by `detour` (its address in, "" or why not out); "" or why it is not.
template <typename Detour>
std::string detourNamed(const std::string& name, Detour detour)
{
    const std::uintptr_t code = baseNamed(name);
    return code ? detour(code) : kNoSignature;
}

std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place);
std::optional<std::uint32_t> valueAt(const xm::memory::Place& place, xm::memory::Kind kind);
bool setValue(const xm::memory::Place& place, xm::memory::Kind kind, std::uint32_t value);

// A camera's matrix as the game keeps it: four rows of four floats.
struct Matrix {
    static constexpr std::size_t kFloats = 16, kRightRow = 0, kUpRow = 4, kForwardRow = 8, kPlaceRow = 12; // the rows, in floats
    alignas(16) float at[kFloats] = {}; // aligned as the game's own functions want it
};
// The matrix of that camera, where the camera line says; none unread, or no numbers (a loading screen).
std::optional<Matrix> matrixOf(std::uintptr_t camera);

// A text file's texts by id (FMG, from the messages line's table), none when unread.
using Texts = std::map<std::int32_t, std::u16string>;                  // a text file's texts by id
Texts readTexts(std::uintptr_t fmg);
Texts categoryTexts(int category); // a category's, from the messages line; none before the game has it

// A table's rows (params line): each its id and where its data lies; none before the game has it.
using ParamRows = std::vector<std::pair<std::uint64_t, std::uintptr_t>>;
std::optional<ParamRows> tableRows(std::uintptr_t list, const std::string& table); // from the params list there
std::optional<ParamRows> tableRows(const std::string& table);

// A function of the game and the object it is called on: a +code base and a place holding the object's pointer; none
// before both are there.
struct GameFunction {
    std::uintptr_t code = 0;
    void* object = nullptr;
};
std::optional<GameFunction> gameFunction(const std::string& base, const xm::memory::Place& objectPointer);

// Jobs on the game's own thread once the tick line's function is detoured (hookTick), else on the worker (later); those
// the game did not take in time (dropStaleGameJobs) dropped and said, dropped without a word (nothing the player asked
// for), or kept until it does.
enum class NotTaken { Say, Drop, Keep };
void onGameThread(std::function<void()> job, NotTaken then = NotTaken::Say);
void dropStaleGameJobs();
void askGame();   // the game is asked something now: left a moment to do it, the menu open or not (+menuopen lines)
bool gameAsked(); // in that moment, or with jobs the game has not run yet
extern std::atomic<bool> g_paused; // a +menuopen line is in the game: it stands still (written by the worker)
extern std::atomic<bool> g_fullWidth; // a +fullwidth patch was on as the game started: no black bands (written by the worker)
void hookTick();
bool tickHooked(); // gives run on the game's own thread (synchronous with its state)
void setWorkerThread(); // the worker's id, for the log

} // namespace game
