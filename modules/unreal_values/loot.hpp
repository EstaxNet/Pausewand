// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Auto loot page of the each lines with loot=: what the player chose, and what the listed catalog tells of an item.
// eaches.cpp finds what lies around and takes it.

#include "core/loot_rules.hpp"
#include "unreal/inventory.hpp"
#include "unreal/manifest.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;

namespace autoloot {

// The page, when a line has loot=; `carried` the game's inventory, null without one; `around` is what "Loot around me" does, on the render thread.
void add(const PwHost* host, const std::vector<xm::ManifestEach>& lines, const std::optional<xm::ManifestInventory>& inventory, xm::unreal::Inventory* carried,
         std::function<void()> around);

// What the player chose, now; nothing on until the page is there. Any thread.
xm::loot::Rules rules();

// The end of "Loot around me", and each look of auto loot: how many items were taken (AutoLootPage's). The holder's thread.
void answer(int taken);
bool tell(int taken);

// What a limit goes by of what the character carries, on the holder's thread: `count` before a look (with `around`, "Loot
// around me", a list read long ago does), `spare` before an object, the weight they may still take (none: any), then `took`
// once the item last let through was taken: on the game's thread too, the holder waiting.
void count(const xm::unreal::Reader& ue, const xm::loot::Rules& rules, bool around);
void spare(std::optional<float> room);
void took();

// Whether the player's choices let the listed catalog's item of that id be taken, `count` together, `quest` a quest's; one
// it does not list is Miscellaneous. After `count`, on the holder's thread or the game's, the holder waiting.
bool takesListed(const std::string& id, bool quest, int count, const xm::loot::Rules& rules);

// Whether that field of the object's (a bool, a number, a list) says yes; no when unread, or without a field. The holder's
// thread.
bool says(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& field);

// Whether taking from the object, or the object itself, is a theft, by the line's owned=; unread: perhaps one, so yes.
bool theft(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object);

// Whether the line leaves the object alone, by its leave= (a lock, a quest's hook); a field unread: left.
bool leaves(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object);

// Whether the player's choices let `count` items of that class, or of that definition, be taken. One the catalog leaves out is a quest's.
bool takesNamed(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t itemClass, int count, const xm::loot::Rules& rules);

// Whether the player's choices let an object that is itself an item (no bag) be taken. The holder's thread.
bool takes(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object, const xm::loot::Rules& rules);

} // namespace autoloot
