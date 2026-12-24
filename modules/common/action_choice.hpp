// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A choice row whose options are actions (the time of day, the weather): the one chosen is done once the choice has
// stayed on it a moment, or when the menu closes, so that going past options to reach one does none of them. A value the
// menu restores from the player's settings (the menu closed) is not done, but for a choice the game undoes at each load
// (the weather): its first option leaves the game its own, any other is given again once the player is in a world, after
// each load, travel and start of the game. Header only.

#include "clock.hpp"
#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace xm::modules {

// When a choice's value is to be done: given the value at each look, whether the menu is open and the time.
class ChoiceSettle {
public:
    static constexpr long long kSettleMs = 1000; // the value this long unchanged, menu open: chosen

    explicit ChoiceSettle(int value) : done_(value), seen_(value) {}

    // The value to do now: none while it moves, or when it was not the player's.
    std::optional<int> look(int value, bool menuOpen, long long nowMs)
    {
        const bool openSince = menuOpen || wasOpen_; // open at this look or the last: a change then closed in between counts
        wasOpen_ = menuOpen;
        if (value != seen_) {
            seen_ = value, changedAt_ = nowMs;
            touched_ = touched_ || openSince; // the player's only when the menu was open: else restored settings
        }
        if (!touched_) {
            if (!menuOpen)
                done_ = value; // restored, or left as it was: nothing to do
            return std::nullopt;
        }
        if (menuOpen && nowMs - changedAt_ < kSettleMs)
            return std::nullopt;
        touched_ = false;
        // Back on the one done and left there a moment, menu open: chosen again (the clock to that hour once more); back
        // on it and the menu closed at once: left as it was.
        if (value == done_ && !menuOpen)
            return std::nullopt;
        done_ = value;
        return value;
    }

private:
    int done_, seen_;
    long long changedAt_ = 0;
    bool touched_ = false;
    bool wasOpen_ = false; // the menu at the last look
};

// When a choice the game undoes at each load is given again: some time after the player came into a world.
class ChoiceAgain {
public:
    // Several times: the game may still be loading, and put the save's own back after the first ones (seen up to 46 s
    // after the character came); giving it once more changes nothing.
    static constexpr std::array<long long, 4> kAfterMs{3000, 10000, 30000, 60000};

    // Whether to give it now. `world`: which world the player is in, another number after each load (or when the game
    // takes its own back, for a kit that knows), 0 in none. `lost`: the game has just put another in its place.
    bool look(std::uint64_t world, long long nowMs, bool lost = false)
    {
        enter(world, nowMs);
        if (!world_ || nowMs - cameAt_ < kAfterMs[0])
            return false;
        if (given_ < kAfterMs.size() && nowMs - cameAt_ >= kAfterMs[given_]) {
            ++given_;
            return true;
        }
        return lost;
    }

    // The world the player is in, nothing given (the menu open).
    void enter(std::uint64_t world, long long nowMs)
    {
        if (world != world_)
            world_ = world, cameAt_ = nowMs, given_ = 0;
    }

    // Just chosen by the player in this world: not given again before the next one (it would undo what they did since,
    // another button changing the weather).
    void chosen() { given_ = kAfterMs.size(); }

private:
    std::uint64_t world_ = 0;
    long long cameAt_ = 0;
    std::size_t given_ = 0; // of kAfterMs, since the player came into this world
};

using World = std::function<std::uint64_t()>; // what ChoiceAgain::look is told

// One option of an action choice: its text (translated when shown) and what it does (the module's own thread); `again`:
// given again by itself, so nothing said on screen. `lost`: the game has put another in its place while playing, for a
// kit that can read it (asked often: answers from what was last read, once for each reading).
struct ChoiceAction {
    std::string label;
    std::function<void(bool again)> act;
    std::function<bool()> lost = nullptr;
};

// A choice row on `page` doing its options' actions (ChoiceSettle), looked at from its own thread. One whose pick has an
// option of the game's own: that one first (doing nothing when no line gives it: the game changes it back by itself),
// the others given again in each `world`, and when `lost`.
inline void addActionChoice(const PwHost* host, PwPage* page, const xm::syntax::Pick& pick, std::vector<ChoiceAction> actions, World world)
{
    if (actions.empty())
        return;
    if (pick.own) {
        const auto own = std::ranges::find(actions, pick.own, &ChoiceAction::label);
        if (own == actions.end())
            actions.insert(actions.begin(), {pick.own, [](bool) {}});
        else
            std::rotate(actions.begin(), own, own + 1);
    } else {
        world = nullptr;
    }
    struct State {
        std::vector<ChoiceAction> actions;
        std::vector<const char*> names;
        int value = 0; // the menu's row (written by the menu's thread)
    };
    const auto state = std::make_shared<State>();
    state->actions = std::move(actions);
    for (const ChoiceAction& action : state->actions)
        state->names.push_back(action.label.c_str());
    host->choice(page, pick.label, &state->value, state->names.data(), static_cast<int>(state->names.size()));
    host->describe(page, pick.description);
    std::thread([host, state, world = std::move(world)] {
        constexpr auto kLookEvery = std::chrono::milliseconds(100);
        ChoiceSettle settle(std::atomic_ref(state->value).load());
        ChoiceAgain again;
        for (;; std::this_thread::sleep_for(kLookEvery)) {
            const int value = std::atomic_ref(state->value).load();
            const bool open = host->menuOpen();
            const long long now = nowMs();
            const auto chosen = settle.look(value, open, now);
            if (value < 0 || static_cast<std::size_t>(value) >= state->actions.size())
                continue;
            const ChoiceAction& action = state->actions[static_cast<std::size_t>(value)];
            const bool kept = world && value > 0;
            const std::uint64_t in = kept ? world() : 0;
            if (kept) // the menu open too: the world known once the choice is made
                again.enter(in, now);
            if (chosen) {
                action.act(false);
                again.chosen();
            } else if (kept && !open && again.look(in, now, action.lost && action.lost())) {
                action.act(true);
            }
        }
    }).detach();
}

// A page's buttons, one per line (its label, its pick=), each doing `act(line, again)` (ChoiceAction): `act` captures
// nothing, the host keeping only the line. `describe` gives a label's explanation. The lines of a pick are one action
// choice instead (addActionChoice, told `world`), where the first of them is, each option doing its line's. The lines
// outlive the module.
template <typename Line, typename Describe, typename Act>
void addActions(const PwHost* host, PwPage* page, const std::vector<Line>& lines, World world, Describe describe, Act act)
{
    static_assert(std::is_empty_v<Act>);
    std::vector<std::string> added;
    for (const Line& line : lines) {
        if (line.pick.empty()) {
            host->action(page, line.label.c_str(), [](void* user) { Act{}(*static_cast<const Line*>(user), false); }, const_cast<Line*>(&line));
            host->describe(page, describe(line.label));
            continue;
        }
        const xm::syntax::Pick* pick = xm::syntax::pickNamed(line.pick);
        if (!pick || std::ranges::contains(added, line.pick))
            continue;
        added.push_back(line.pick);
        std::vector<ChoiceAction> actions;
        for (const Line& option : lines)
            if (option.pick == line.pick)
                actions.push_back({option.label, [&option, act](bool again) { act(option, again); }});
        addActionChoice(host, page, *pick, std::move(actions), world);
    }
}

} // namespace xm::modules
