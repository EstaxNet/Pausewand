#pragma once

// One request waiting at most on the holder's thread, which may be busy for seconds. One waiting longer than kLostMs was
// dropped (a load): it no longer blocks the next.

#include <windows.h>

#include <atomic>

class OneRequest {
public:
    // Whether one may be made now; it is then taken as made. The asking thread.
    bool ask()
    {
        const unsigned long long now = GetTickCount64();
        if (const unsigned long long asked = askedAt_; asked && now - asked < kLostMs)
            return false;
        askedAt_ = now;
        return true;
    }

    // The request ran. The holder's thread.
    void done() { askedAt_ = 0; }

private:
    static constexpr unsigned long long kLostMs = 2000;
    std::atomic<unsigned long long> askedAt_ = 0; // GetTickCount64, 0 when none waits
};
