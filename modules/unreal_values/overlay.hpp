#pragma once

// The Overlay page: markers over what the manifest's detect lines name around the player, arrows at the screen's edge
// for what is out of view, and a detector's beep. Drawn by the menu's overlay (SDK 1.2) while the menu is closed.

#include "core/manifest.hpp"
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

namespace overlay {

using Marker = std::function<std::optional<std::array<double, 3>>(const xm::unreal::Reader&, std::uintptr_t pawn)>;
// None when it could not be asked yet (what the player carries not read, the recipes' object not there).
using Missing = std::function<std::optional<std::unordered_set<std::uintptr_t>>(const xm::unreal::Reader&, std::uintptr_t pawn)>;

// What the rest of the module gives the page; an empty function leaves its rows out.
using Hostile = std::function<std::function<bool(std::uintptr_t character)>(const xm::unreal::Reader&, std::uintptr_t pawn)>;

struct Sources {
    // The inventory's catalog (item titles), empty until it is read.
    std::function<std::vector<xm::unreal::CatalogItem>()> catalog;
    // A test of the characters the game lists as the player's enemies now (for "hostile" lines), made once per look;
    // none without the game's list (no hostiles line): a hostile line's conditions alone say who is an enemy.
    Hostile hostile;
    // The marker set on the game's map: the "Map marker" switch.
    Marker marker;
    // The item definitions the player's recipes lack: the "Herbalist" switch. Game calls: every 30 s at most.
    Missing missing;
    // The marks hidden while the game shows its mouse cursor (its map, its menus): a manifest's "overlayhide cursor".
    bool hideWithCursor = false;
};

// Adds the page and starts looking, through `holder` (which outlives the module). Nothing without detect lines, or
// with a menu older than SDK 1.2.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestDetect>& lines, Sources sources);

} // namespace overlay
