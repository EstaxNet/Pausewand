// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A character moved far: the ground there comes a few seconds later, and until then it falls. Kept near the place it was
// sent to until something holds it.

#include <chrono>
#include <optional>

namespace xm::memory {

enum class Landing { Wait, Lift, Done };

// Metres above the place the character is lifted to: a place's height in the game's data may be a metre under its ground.
inline constexpr double kLandingLift = 1.5;

class Lander {
public:
    using Time = std::chrono::steady_clock::time_point;

    explicit Lander(Time now) : m_since(now), m_until(now + kLongest) {}

    // At each look: how far under the place the character is, and how far aside (metres).
    Landing look(Time now, double under, double aside)
    {
        m_arrived = m_arrived || aside <= kAside;
        if (!m_arrived) // still read where it was: the game has not taken the move yet
            m_since = now;
        if (m_lastUnder && under - *m_lastUnder > kSinking) // still falling: nothing holds it yet
            m_since = now;
        m_lastUnder = under;
        m_looksAside = m_arrived && aside > kAside ? m_looksAside + 1 : 0;
        if (m_looksAside >= kLooksAside || now >= m_until)
            return Landing::Done; // it walked off (one look alone: its tile changed between two reads), or no ground ever came
        if (m_arrived && m_looksAside == 0 && under > (m_lifted ? kFallenAgain : kFallen)) {
            m_since = now;
            m_lifted = true;
            return Landing::Lift;
        }
        return now - m_since >= kHeld ? Landing::Done : Landing::Wait;
    }

    // Not there at this look (a load): what holds it is counted from its return. Whether it is given up: the player went back
    // to the title screen, no character will come.
    bool gone(Time now)
    {
        m_since = now;
        m_lastUnder.reset();
        return now >= m_until;
    }

private:
    static constexpr double kFallen = 0.5, kAside = 2;  // metres; a free fall takes a third of a second for the first
    // Once lifted, let fall further: the ground may be under the place (saved while riding, a treasure on a ledge), and
    // lifted before it reaches it, the character would never stand.
    static constexpr double kFallenAgain = 2;
    static constexpr double kSinking = 0.02; // metres lower than at the last look: falling
    static constexpr std::chrono::seconds kHeld{1}, kLongest{60};
    static constexpr int kLooksAside = 3;

    Time m_since, m_until;
    bool m_arrived = false, m_lifted = false;
    std::optional<double> m_lastUnder; // at the last look
    int m_looksAside = 0;
};

} // namespace xm::memory
