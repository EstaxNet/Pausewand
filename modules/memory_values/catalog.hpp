#pragma once

// The memory_values module's Add items and Inventory pages (messages, params, items, give, inventory, archives and
// pictures lines): a catalog read from the game's own tables and texts in memory, its pictures from its archives, items
// given by its function.

#include <functional>

struct PwHost;

namespace catalog {

// The pages the manifest's lines give; `saveLoaded` tells whether a save is loaded (items are given only then).
void addPages(const PwHost* host, std::function<bool()> saveLoaded);
// The summonkeep line's function detoured, once the bases are found (the worker's start).
void hookSummonKeep();
// At each of the worker's passes: the catalog read once the game has it, the items carried while their page is open.
void pass();

} // namespace catalog
