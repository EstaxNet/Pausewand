// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Enemies' health, for super damage: the rule the player module applies to the game's characters.

namespace xm::unreal {

// Super damage: a character still alive that lost health since the last look (`previous`) has it set to 0 (tried in
// an open-world RPG: the game runs its death a few seconds later). One already dead, or healed, is left to the game.
inline bool killedByHit(float previous, float now)
{
    return now > 0.0f && now < previous;
}

} // namespace xm::unreal
