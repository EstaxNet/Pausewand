// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's Overlay page (camera, characters and mark lines): markers over the characters around the
// player, drawn by the page every engine's module shares (modules/common/overlay).

#include "catalog.hpp"

#include <cstddef>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace marks {

// The page, its points read once `ready` says a save is in; `markers` the places, in the overlay's axes, of those the
// player set on the game's map (the map marker line).
void start(const PwHost* host, std::function<bool()> ready, std::function<std::vector<std::array<double, 3>>()> markers);

// A point of the game's axes in the overlay's (z up, right-handed); needs the camera line.
std::array<double, 3> onPage(const std::array<float, 3>& game);

// The kill line's Kill nearby enemies, on `page` (the Player page).
void addKill(const PwHost* host, PwPage* page);

// Whether that event flag is set (the eventflags line); none when it does not read. The worker's.
std::optional<bool> flagSet(std::uint32_t flag);

// The +table marks' places (the sites of grace, the foes to defeat): their mark line, their area int (the map, then a tiled map's column and
// row, a dungeon's block), and x, y and z in that area's frame. Read now: the worker's.
struct TablePlace {
    std::size_t line = 0;
    std::uint32_t area = 0;
    double x = 0, y = 0, z = 0;
    std::string name;   // its name= text, "" without
    std::string region; // its region= text, "" without
    bool done = false;  // a rows= row whose flag is set (a foe defeated); one whose flag does not read is left out
};
std::vector<TablePlace> tablePlaces();

// The first text of a category with an id in [from, to), "" none (or not loaded yet). The map's thread only (its texts
// kept there).
std::string firstText(int category, std::int32_t from, std::int32_t to);

// A map file's treasure (the Map tab's, read from the archives): the first +treasure mark line taking it (by its part's
// name and its lot's row, as the overlay gives a treasure to a mark), and its lot's taken flag; none when no mark takes
// it or the lots are not loaded yet. The worker's.
struct TreasureMark {
    std::size_t line = 0;
    std::uint32_t flag = 0;
    std::string name; // its lot's first item's, in the game's language (the treasures line's names=); "" without
    catalog::LotItem item;      // that item
    bool everyTreasure = false; // the mark takes any treasure (no names, no filters): a catch-all
};
std::optional<TreasureMark> treasureMark(const std::string& part, std::uint32_t lot);

// Where the character stands: its area int, and its place in the area's frame; none when they do not read. The worker's,
// as below.
struct Standing {
    std::uint32_t area = 0;
    std::array<float, 3> at{};
};
std::optional<Standing> standing();
// How far from there a place of that map (an area int) lies, in metres, `local` in the map's own frame; none on another map.
std::optional<double> metresFrom(const Standing& own, std::uint32_t map, const std::array<float, 3>& local);

// The things the +gather marks find within `range` metres of the character, not gathered yet: the game's object, and its
// lot's first item.
struct Plant {
    std::uintptr_t object = 0;
    catalog::LotItem item;
};
std::vector<Plant> plantsNear(double range);
// Whether that object, still there, is still to gather. Any thread.
bool toGather(std::uintptr_t object);

} // namespace marks
