// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A choice given to the game through a command (its speed, a factor): given when it changes, and again after a load. The
// game's own option is not given while nothing else was: what the game holds by itself (a slowed scene, its clock) is
// left alone. Header only; the worker's.

#include <chrono>
#include <functional>
#include <utility>

namespace xm::modules {

class GivenChoice {
public:
    using Clock = std::chrono::steady_clock;

    // Gives option `chosen` (0 or more) through `run` when it is not the one last given; `own` is the game's own option.
    // False when the game refused it: once, until it takes one.
    bool give(float chosen, float own, const std::function<bool()>& run, Clock::time_point now = Clock::now())
    {
        if (std::exchange(asked_, chosen) != chosen)
            retry_ = {};
        if (chosen == set_)
            return true;
        if (chosen == own && !away_) {
            set_ = chosen;
            return true;
        }
        if (now < retry_) // each try can hold the worker for a while: a game paused, or in its own menu
            return true;
        if (run()) {
            set_ = chosen;
            away_ = chosen != own; // the own given back once: what the game holds is its again
            return true;
        }
        retry_ = now + kRetry;
        return std::exchange(set_, kRefused) == kRefused;
    }

    // Whether the last try was refused: said already.
    bool refused() const { return set_ == kRefused; }

    // After a load the game holds its own again: a choice away from it is given again at the next pass.
    void again()
    {
        if (away_)
            set_ = kNothing;
    }

private:
    static constexpr float kNothing = -1, kRefused = -2; // no option is below 0
    static constexpr auto kRetry = std::chrono::seconds(5);

    float set_ = kNothing;   // the option last given to the game
    float asked_ = kNothing; // the option last asked: another one is tried at once, whatever the last one's wait
    bool away_ = false;      // an option other than the game's own is in the game: the own is then given back too
    Clock::time_point retry_; // a refused option is tried again from then
};

} // namespace xm::modules
