// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What an open item grid shows, read again while it is open, the same in every kit: the grid asks each time the menu fills
// it, the worker reads at most so often, and no longer once the grid stopped asking. Header only.

#include "clock.hpp"

#include <atomic>

namespace xm::modules {

class GridRefresh {
public:
    static constexpr long long kOpenMs = 3000; // a grid filled within this long is still open

    explicit GridRefresh(long long everyMs = 1000) : everyMs_(everyMs) {}

    // The grid is being filled. Any thread.
    void ask(long long now = nowMs()) { asked_ = now; }

    // Whether to read now. The worker's, as read().
    bool due(long long now = nowMs()) const
    {
        const long long asked = asked_.load();
        return asked != kNever && now - asked < kOpenMs && (read_ == kNever || now - read_ >= everyMs_);
    }

    // It is being read: not due again before `everyMs`.
    void read(long long now = nowMs()) { read_ = now; }

    // What is shown just changed: due again at once while the grid is open. The worker's.
    void readAtOnce() { read_ = kNever; }

private:
    static constexpr long long kNever = -1;

    const long long everyMs_;
    std::atomic<long long> asked_{kNever};
    long long read_ = kNever;
};

} // namespace xm::modules
