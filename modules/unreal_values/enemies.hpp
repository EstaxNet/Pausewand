// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Super damage, on the Player page, for a manifest with an enemies line.

#include "objects.hpp"
#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

struct PwHost;
struct PwPage;

namespace enemies {

// Adds the switch to `page` and starts applying them through `holder`, which outlives the module.
// `hostiles` names the player's enemies for "Kill nearby enemies" (none: the button kills no one); `object` and
// `argument` are the module's own: the object a command's class names, and a command's word as a call takes it.
using Calls = objects::Calls;
void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEnemies& line, std::optional<xm::ManifestHostiles> hostiles,
           Calls calls, PwPage* page);

// Kills a character through the game's own death: its health (the enemies line's attribute set it owns) set to 0.
// False without an enemies line, or when the character has no such set. `pawn`: the player's character, as the holder
// has it. The holder's thread.
bool kill(const xm::unreal::Reader& ue, std::uintptr_t character, std::uintptr_t pawn);

// Whether a character's health (as kill() finds it) is at 0 or below: dead, its body still there. None when unknown.
std::optional<bool> dead(const xm::unreal::Reader& ue, std::uintptr_t character);

// Whether the game has set the player's character up, where a function of its own tells characters' health: no health told
// of it yet, its other functions may fail on it, and take the game down. Always true elsewhere. The holder's thread.
bool knows(const xm::unreal::Reader& ue, std::uintptr_t pawn);

// Whether a character is one the game lists as the player's enemies now (the hostiles line's function, called once
// here): a test for the characters of this moment. Always false without a hostiles line; empty when the game's list
// could not be asked. The holder's thread.
std::function<bool(std::uintptr_t character)> hostileTest(const xm::unreal::Reader& ue, std::uintptr_t pawn, double rangeCm);

// The enemies the hostiles line's function lists now, as it gives them (characters, or what stands for them); none
// without such a line, when it asks about each character instead, or when it cannot be asked. The holder's thread.
std::unordered_set<std::uintptr_t> listed(const xm::unreal::Reader& ue, std::uintptr_t pawn);

} // namespace enemies
