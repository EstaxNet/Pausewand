// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A view at a character's eyes, whatever the engine: where their head is, its swing softened. Header only.

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <utility>

namespace xm::modules {

inline constexpr double kCmPerMetre = 100; // an eyes= option is in centimetres, some games in metres

// The head's place around the character, its swing softened: the character's own place, which moves evenly, is not. One per
// view, asked once a picture, always on the same thread.
class Steadied {
public:
    using Three = std::array<double, 3>;

    // `cut`: between two pictures, in the game's units: the head went elsewhere, nothing to smooth.
    explicit Steadied(double cut) : cut_(cut) {}

    Three at(const Three& head, const Three& actor) { return at(head, actor, std::chrono::steady_clock::now()); }

    Three at(const Three& head, const Three& actor, std::chrono::steady_clock::time_point now)
    {
        const double part = 1 - std::exp(-std::chrono::duration<double>(now - std::exchange(at_, now)).count() / kSettle);
        const Three around{head[0] - actor[0], head[1] - actor[1], head[2] - actor[2]};
        // Written so that a place that was no number, once, is left behind at the next picture.
        const bool elsewhere = !(std::hypot(around[0] - last_[0], around[1] - last_[1], around[2] - last_[2]) <= cut_);
        Three eyes;
        for (std::size_t i = 0; i < eyes.size(); ++i) {
            last_[i] = elsewhere ? around[i] : last_[i] + (around[i] - last_[i]) * part;
            eyes[i] = actor[i] + last_[i];
        }
        return eyes;
    }

private:
    static constexpr double kSettle = 0.06; // seconds: all but 1/e of the swing gone by then

    double cut_;
    Three last_{};
    std::chrono::steady_clock::time_point at_;
};

} // namespace xm::modules
