// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "chrome/engine.hpp"

#include <cmath>
#include <cstdint>
#include <unordered_map>

namespace xm::chrome {

// The objects seen emptied. A game may close again, once the player is far, one that was emptied before the save was
// loaded: only near it does it tell the truth. Not locked: one thread's.
class EmptiedSeen {
public:
    // Whether the object at `place` is emptied, the player at `player`; `now`: what it says itself.
    bool emptied(std::uintptr_t object, const Vec3& place, const Vec3& player, bool now)
    {
        if (now) {
            seen_[object] = place;
            return true;
        }
        const auto kept = seen_.find(object);
        if (kept == seen_.end())
            return false;
        // Elsewhere, it is another object at the freed one's address.
        if (metres(place, kept->second) < kSamePlace && metres(place, player) > kTruthWithin)
            return true;
        seen_.erase(kept); // filled again
        return false;
    }

private:
    static constexpr float kTruthWithin = 10.0f; // metres
    static constexpr float kSamePlace = 0.5f;    // metres
    static float metres(const Vec3& a, const Vec3& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

    std::unordered_map<std::uintptr_t, Vec3> seen_;
};

} // namespace xm::chrome
