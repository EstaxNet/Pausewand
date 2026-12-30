// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's Add items and Inventory pages (messages, params, items, give, inventory, archives and
// pictures lines): a catalog read from the game's own tables and texts in memory, its pictures from its archives, items
// given by its function.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>

struct PwHost;

namespace catalog {

// The pages the manifest's lines give; `saveLoaded` tells whether a save is loaded (items are given only then).
void addPages(const PwHost* host, std::function<bool()> saveLoaded);
// The summonkeep line's function detoured, once the bases are found (the worker's start).
void hookSummonKeep();
// At each of the worker's passes: the catalog read once the game has it, the items carried while their page is open.
void pass();
// An item as a lot gives it.
struct LotItem {
    int category = -1;   // its kind's texts (an items line's first names=), -1 without
    std::int32_t id = 0; // its row's, looked for without its upgrade level then its affinity
};
// The items line keeping an item (its label); "" when no line keeps it, or the catalog is not read yet. Any thread.
std::string itemGroup(const LotItem& item);
// That item's picture's key (its icon), "" without one or before the catalog is read. Any thread.
std::string itemPictureKey(const LotItem& item);
// The picture of that key for a drawing page, null while not read. The render thread.
void* itemPicture(const std::string& key);

// What the catalog tells of an item, for auto loot: its items line's label ("" when none keeps it), its value= and weight=
// (none without). By its id as the game's pick-ups give it (its kind and row), or as a lot's. None when no line names it.
// Any thread.
struct Known {
    std::uint32_t id = 0; // its row's, the same for each of its upgrade levels
    std::string group;
    std::optional<float> value, weight;
};
std::optional<Known> known(std::uint32_t item);
std::optional<Known> known(const LotItem& item);
bool isRead(); // the catalog is there. Any thread
// How many of each item the character carries, by Known's id; none without the inventory line or while it is unread.
std::optional<std::map<std::uint32_t, int>> carriedCounts();

} // namespace catalog
