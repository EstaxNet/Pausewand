// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/tick_queue.hpp"

#include <memory>
#include <utility>

namespace xm {

void TickQueue::ticked()
{
    std::deque<std::function<void()>> work;
    {
        const std::lock_guard guard(lock_);
        const auto now = std::chrono::steady_clock::now();
        if (ticks_ && now - last_ > kStall)
            ++stalls_;
        last_ = now;
        ++ticks_;
        work.swap(work_);
    }
    working_ = std::this_thread::get_id();
    for (auto& job : work)
        job();
    working_ = std::thread::id{};
    if (!work.empty())
        done_.notify_all();
}

bool TickQueue::run(std::function<void()> job, std::chrono::milliseconds timeout, std::string& error)
{
    if (working_.load() == std::this_thread::get_id()) {
        job();
        return true;
    }
    enum class State { queued, running, done, cancelled };
    auto state = std::make_shared<State>(State::queued); // under lock_
    std::unique_lock guard(lock_);
    work_.push_back([this, job = std::move(job), state] {
        {
            const std::lock_guard lock(lock_);
            if (*state == State::cancelled)
                return;
            *state = State::running;
        }
        job();
        const std::lock_guard lock(lock_);
        *state = State::done;
    });
    if (done_.wait_for(guard, timeout, [&] { return *state == State::done; }))
        return true;
    if (*state == State::running) {
        done_.wait(guard, [&] { return *state == State::done; });
        return true;
    }
    *state = State::cancelled;
    error = ticks_ ? "the game did not tick in time" : "the game is not running yet";
    return false;
}

bool TickQueue::ticking() const
{
    const std::lock_guard guard(lock_);
    return ticks_ && std::chrono::steady_clock::now() - last_ < kStall;
}

} // namespace xm
