// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A value of the game kept at a line's while its switch is on, the same rule in every kit: written again at each pass where
// the game has another (a load remakes the object), the game's own given back once when switched off. Header only; the
// worker's. `off`: what is given back when the game's own was never seen, the game holding the line's already when switched
// on (a setting it saved so, last session).

#include <optional>

namespace xm::modules {

template <typename Value>
class HeldValue {
public:
    // One pass: `read()` gives the value there (none: not made yet, a load), `write(value)` sets it, false when it failed.
    template <typename Read, typename Write>
    void pass(bool on, const Value& wanted, Read read, Write write, const std::optional<Value>& off = {})
    {
        if (!on) {
            const std::optional<Value>& back = own_ ? own_ : off;
            if (given_ && back && !write(*back) && read())
                return; // there, the write failed: tried again at the next pass
            given_ = false;
            own_.reset(); // read again at the next switching on: an older one would undo the game's own since
            return;
        }
        const std::optional<Value> now = read();
        if (!now)
            return; // written once it is there
        if (*now != wanted) {
            if (!own_) // already the line's value when switched on: the game's own taken when it differs
                own_ = now;
            write(wanted);
        }
        given_ = true;
    }

    // The line's value is in the game.
    bool given() const { return given_; }

private:
    std::optional<Value> own_; // the game's own, the first value seen that is not the line's
    bool given_ = false;
};

} // namespace xm::modules
