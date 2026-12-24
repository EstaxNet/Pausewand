// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The memory_values module's Add items and Inventory pages (messages, params, items, give, inventory, archives and
// pictures lines): a catalog read from the game's own tables and texts in memory, its pictures from its archives, items
// given by its function.

#include <cstdint>
#include <functional>
#include <string>

struct PwHost;

namespace catalog {

// The pages the manifest's lines give; `saveLoaded` tells whether a save is loaded (items are given only then).
void addPages(const PwHost* host, std::function<bool()> saveLoaded);
// The summonkeep line's function detoured, once the bases are found (the worker's start).
void hookSummonKeep();
// At each of the worker's passes: the catalog read once the game has it, the items carried while their page is open.
void pass();
// The items line keeping an item (its label), the item named by `textCategory` (its kind's, an items line's first
// names=) and its row's id, tried without its upgrade level then its affinity as a lot gives it; "" when no line keeps
// it, or the catalog is not read yet. Any thread.
std::string itemGroup(int textCategory, std::int32_t id);
// That item's picture's key (its icon), "" without one or before the catalog is read. Any thread.
std::string itemPictureKey(int textCategory, std::int32_t id);
// The picture of that key for a drawing page, null while not read. The render thread.
void* itemPicture(const std::string& key);

} // namespace catalog
