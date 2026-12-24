// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// One request waiting at most on the holder's thread, which may be busy for seconds. The holder keeps it through a load or
// a detour not made yet: asked again meanwhile, the copies would all run at once after.

#include <atomic>

class OneRequest {
public:
    // Whether one may be made now; it is then taken as made. The asking thread.
    bool ask() { return !waiting_.exchange(true); }

    // The request ran. The holder's thread.
    void done() { waiting_ = false; }

private:
    std::atomic<bool> waiting_ = false;
};
