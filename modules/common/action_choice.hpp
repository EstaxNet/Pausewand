#pragma once

// A choice row whose options are actions (the time of day, the weather): the one chosen is done once the choice has
// stayed on it a moment, or when the menu closes, so that going past options to reach one does none of them. A value the
// menu restores from the player's settings (the menu closed) is never done. Header only.

#include "clock.hpp"
#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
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

// One option of an action choice: its text (translated when shown) and what it does (the module's own thread).
struct ChoiceAction {
    std::string label;
    std::function<void()> act;
};

// A choice row on `page` doing its options' actions (ChoiceSettle), looked at from its own thread.
inline void addActionChoice(const PwHost* host, PwPage* page, const char* label, const char* description, std::vector<ChoiceAction> actions)
{
    if (actions.empty())
        return;
    struct State {
        std::vector<ChoiceAction> actions;
        std::vector<const char*> names;
        int value = 0; // the menu's row (written by the menu's thread)
    };
    const auto state = std::make_shared<State>();
    state->actions = std::move(actions);
    for (const ChoiceAction& action : state->actions)
        state->names.push_back(action.label.c_str());
    host->choice(page, label, &state->value, state->names.data(), static_cast<int>(state->names.size()));
    host->describe(page, description);
    std::thread([host, state] {
        constexpr auto kLookEvery = std::chrono::milliseconds(100);
        ChoiceSettle settle(std::atomic_ref(state->value).load());
        for (;; std::this_thread::sleep_for(kLookEvery)) {
            const int value = std::atomic_ref(state->value).load();
            if (const auto chosen = settle.look(value, host->menuOpen(), nowMs());
                chosen && *chosen >= 0 && static_cast<std::size_t>(*chosen) < state->actions.size())
                state->actions[static_cast<std::size_t>(*chosen)].act();
        }
    }).detach();
}

// A page's buttons, one per line (its label, its pick=), each doing `act(line)`: `act` captures nothing, the host keeping
// only the line. `describe` gives a label's explanation. The lines of a pick are one action choice instead, where the
// first of them is, each option doing its line's. The lines outlive the module.
template <typename Line, typename Describe, typename Act>
void addActions(const PwHost* host, PwPage* page, const std::vector<Line>& lines, Describe describe, Act act)
{
    static_assert(std::is_empty_v<Act>);
    std::vector<std::string> added;
    for (const Line& line : lines) {
        if (line.pick.empty()) {
            host->action(page, line.label.c_str(), [](void* user) { Act{}(*static_cast<const Line*>(user)); }, const_cast<Line*>(&line));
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
                actions.push_back({option.label, [&option, act] { act(option); }});
        addActionChoice(host, page, pick->label, pick->description, std::move(actions));
    }
}

} // namespace xm::modules
