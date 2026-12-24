// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The jobs a kit's other threads give its worker (a button's call, a teleport), run in their order. Header only.

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>

namespace xm::modules {

class WorkQueue {
public:
    using Job = std::function<void()>;

    // Any thread.
    void push(Job job)
    {
        {
            const std::lock_guard lock(lock_);
            jobs_.push_back(std::move(job));
        }
        given_.notify_one();
    }

    // The worker: the next job, waited for `most` at most.
    void runNext(std::chrono::milliseconds most)
    {
        Job job;
        {
            std::unique_lock lock(lock_);
            if (!given_.wait_for(lock, most, [this] { return !jobs_.empty(); }))
                return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        job();
    }

    // The worker: the jobs there now, those they give left for the next time; whether there were any.
    bool runAll()
    {
        const std::deque<Job> jobs = take();
        for (const Job& job : jobs)
            job();
        return !jobs.empty();
    }

    // The jobs there now, no longer to run.
    std::deque<Job> take()
    {
        const std::lock_guard lock(lock_);
        return std::exchange(jobs_, {});
    }

private:
    std::mutex lock_;
    std::condition_variable given_;
    std::deque<Job> jobs_; // under lock_
};

} // namespace xm::modules
