// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Work given to a function of the game that comes back at each of its ticks: run there, on the game's own thread, while
// the one who asked waits. Shared by the kits whose calls must be the game's.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace xm {

class TickQueue {
public:
    // The game's thread, at each tick: the work waiting, run in its order.
    void ticked();

    // Another thread: `job` run at the next tick; false when no tick took it within `timeout` (then it never runs: it
    // refers to the caller's stack). Once started, it is waited out. Inside a job (the game's thread): run at once, so that
    // one tick answers all that a job asks.
    bool run(std::function<void()> job, std::chrono::milliseconds timeout, std::string& error);

    // Whether the game ticked in the last two seconds (kStall), and how many times it stopped that long: a load.
    bool ticking() const;
    unsigned stalls() const { return stalls_.load(); }

private:
    static constexpr auto kStall = std::chrono::seconds(2); // no tick for this long: a load, a menu, the game paused
    mutable std::mutex lock_;                               // guards all but stalls_
    std::condition_variable done_;
    std::deque<std::function<void()>> work_;
    std::uint64_t ticks_ = 0; // none: the game is not running yet
    std::chrono::steady_clock::time_point last_;
    std::atomic<unsigned> stalls_{0};
    std::atomic<std::thread::id> working_{}; // the thread running the jobs, while it does
};

} // namespace xm
