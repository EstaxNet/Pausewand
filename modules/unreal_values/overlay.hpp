// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the Overlay page (common/overlay) shows in an Unreal game: the objects the manifest's detect lines name around the
// player, the camera, the game's own cursor and the map's marker, read here; shown, hidden and heard there.

#include "objects.hpp"
#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"
#include "unreal/inventory.hpp"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

struct PwHost;

namespace unrealoverlay {

using Marker = std::function<std::optional<std::array<double, 3>>(const xm::unreal::Reader&, std::uintptr_t pawn)>;
// None when it could not be asked yet (what the player carries not read, the recipes' object not there).
using Missing = std::function<std::optional<std::unordered_set<std::uintptr_t>>(const xm::unreal::Reader&, std::uintptr_t pawn)>;

// What the rest of the module gives the page; an empty function leaves its rows out.
using Hostile = std::function<std::function<bool(std::uintptr_t character)>(const xm::unreal::Reader&, std::uintptr_t pawn, double rangeCm)>;

struct Sources {
    // How a command's class and words are read (a bar that is a library's function).
    objects::Calls calls;
    // The inventory's catalog (item titles), empty until it is read.
    std::function<std::vector<xm::unreal::CatalogItem>()> catalog;
    // A test of the characters the game lists as the player's enemies now (for "hostile" lines), made once per look;
    // none without the game's list (no hostiles line): a hostile line's conditions alone say who is an enemy.
    Hostile hostile;
    // Instead of that test, the game's own number for each character (a hostiles line of the native form).
    std::optional<xm::ManifestAttitude> attitude;
    // The marker set on the game's map: the "Map marker" switch.
    Marker marker;
    // The item definitions the player's recipes lack: the "Herbalist" switch. Game calls: every 30 s at most.
    Missing missing;
    // Whether a game is played: a world that stays, not the title's. Any thread.
    std::function<bool()> playing;
    // The marks hidden while the game shows its mouse cursor (its map, its menus): a manifest's "overlayhide cursor".
    bool hideWithCursor = false;
    // Nor while one of these functions of the character answers true: "overlayhide <Function>()".
    std::vector<std::string> hideWhile;
    // The game has a world map (worldmap lines): the "Radar / minimap" choice can offer the minimap.
    bool minimap = false;
};

// A thing of a +map line met around the player: its actor's name (the same from one session to the next), its line,
// its place (centimetres), its title (an item's; "" none), and whether it is used up (its line's conditions no longer
// hold: a chest opened).
struct Thing {
    std::string id;
    std::size_t line = 0;
    std::array<double, 3> at{};
    std::string title;
    bool usedUp = false;
    std::uintptr_t definition = 0; // its item's, which titles it (the inventory's icon of it); 0 none
};

// The +map lines' things loaded now (the last pass), when that pass was (GetTickCount64; 0 none yet), and how many whole
// walks of the object table were done by then (a thing missing across two more was weighed again: gone). Any thread.
std::vector<Thing> things(unsigned long long& when, unsigned& walks);

// Adds the page and starts looking, through `holder` (which outlives the module). Nothing without detect lines, or
// with a menu older than SDK 1.2. The things are passed over while the overlay is off too, when a line is +map.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestDetect>& lines, Sources sources);

} // namespace unrealoverlay
