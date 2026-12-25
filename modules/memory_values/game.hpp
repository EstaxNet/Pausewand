// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's access to the game: its memory (read and written through the process's own handle), the
// manifest's bases found by their signatures, the places followed from them, and the jobs run beside the game (its
// worker) or in it (the tick line's function). Shared by the module's parts.

#include "../common/module.hpp"
#include "memory/manifest.hpp"

#include <pausewand.h>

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
// The map's byte as the saved positions name it.
inline std::string mapName(std::uint32_t area) { return std::format("{:02X}", area >> kMapShift); }

// An item's ids to look up, in order: its own, then without its level (hundreds), then without its affinity too (a
// weapon's ten thousands): an upgraded or infused item is named and pictured as its plain row.
constexpr std::int32_t kLevelIds = 100, kAffinityIds = 10000;
constexpr std::array<std::int32_t, 3> itemIdsTried(std::int32_t id)
{
    return {id, id - id % kLevelIds, id - id % kAffinityIds};
}

bool readBytes(std::uintptr_t address, void* out, std::size_t size);
bool writeBytes(std::uintptr_t address, const void* in, std::size_t size);
std::optional<std::uintptr_t> readPointer(std::uintptr_t address);
template <typename T>
std::optional<T> readAs(std::uintptr_t address)
{
    T value{};
    return readBytes(address, &value, sizeof(value)) ? std::optional(value) : std::nullopt;
}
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
std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place);
std::optional<std::uint32_t> valueAt(const xm::memory::Place& place, xm::memory::Kind kind);
bool setValue(const xm::memory::Place& place, xm::memory::Kind kind, std::uint32_t value);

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
// the game did not take dropped (dropStaleGameJobs).
void onGameThread(std::function<void()> job, bool always = false); // `always`: never dropped, run whenever the game takes it
void dropStaleGameJobs();
void askGame();   // the game is asked something now: left a moment to do it, the menu open or not (+menuopen lines)
bool gameAsked(); // in that moment, or with jobs the game has not run yet
extern std::atomic<bool> g_paused; // a +menuopen line is in the game: it stands still (written by the worker)
extern std::atomic<bool> g_fullWidth; // a +fullwidth patch was on as the game started: no black bands (written by the worker)
void hookTick();
bool tickHooked(); // gives run on the game's own thread (synchronous with its state)
void setWorkerThread(); // the worker's id, for the log

} // namespace game
