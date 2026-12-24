// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Summon page, for a manifest with a summoner line and summon lines: creatures made in front of the player through
// the game's own function, and taken away again.

#include "core/manifest.hpp"
#include "unreal/holder.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;

namespace summons {

// `object` and `argument` are the module's own: the object a command's class names, and a command's word as a call
// takes it ({pawn}, {object:Class}).
struct Calls {
    std::function<std::uintptr_t(const xm::unreal::Reader&, const std::string& objectClass, std::uintptr_t pawn)> object;
    std::function<std::string(const xm::unreal::Reader&, const std::string& word, std::uintptr_t pawn)> argument;
    // Kills a creature through the game's own death; false when it cannot (no enemies line): Remove destroys it then.
    // `pawn`: the player's character, as the holder has it (looked for anew, it would be a walk of the object table).
    std::function<bool(const xm::unreal::Reader&, std::uintptr_t character, std::uintptr_t pawn)> kill;
    // Whether a creature is dead though still there (a body left lying): no longer counted. None: not known (its health
    // not readable yet). Empty: none is.
    std::function<std::optional<bool>(const xm::unreal::Reader&, std::uintptr_t character)> dead;
    // Whether kill calls the game's own death function (the enemies line's "once ... kill"): called again every
    // kDyingRetryMs only while the creature is there, kDyingMs in all (a game's death took 10 to 21 s, each call starting
    // it again). Else it is hit again each second while it lives (a game took one hit of three in a frame).
    bool killsOnce = false;
};
using Kill = decltype(Calls::kill);
using Dead = decltype(Calls::dead);

// The summontable line, and the offsets from a texture down to its Direct3D one (the inventory's icon line): the tiles'
// pictures and names. No table or no offsets: no pictures (and no names without a table).
struct Pictures {
    std::optional<xm::Manifest::SummonTable> table;
    std::vector<std::int32_t> iconPath;
};

// Adds the page under the menu's root and summons through `holder`, which outlives the module.
// `unsummon`: a call on an object reached from a creature (its spawner), made once it is dead or gone.
void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestCall& summoner, const std::optional<xm::ManifestCall>& unsummon,
           const std::vector<xm::ManifestSummon>& lines, Calls calls, Pictures pictures);

} // namespace summons
