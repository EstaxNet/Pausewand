// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A float of the game kept at its own times the factor chosen (a choice line's of a place, memory/manifest), the same rule
// in every kit: a value that is neither its own nor the last written is a new one of the game's, multiplied from then on;
// ×1 gives its own back. Header only; the worker's.

#include "factor_choice.hpp"

#include <bit>
#include <cstdint>
#include <optional>

namespace xm::modules {

class MultipliedValue {
public:
    // One pass. `bonus`: a number the game adds to 1 (0.5: half as much again), so that whole is multiplied (never below 0,
    // whatever the game's own bonus). `read()` gives the float's bits (none: not made yet, a load); `write(bits)` sets them, false when it failed.
    template <typename Read, typename Write>
    void pass(float factor, bool bonus, Read read, Write write)
    {
        const std::optional<std::uint32_t> now = read();
        if (!now)
            return; // written once it is there
        if (factor == kOwnFactor) {
            // Given back only over the value written: another one there is the game's own since.
            if (own_ && (*now != written_ || write(*own_)))
                own_.reset(); // read again at the next choice: an older one would undo the game's own since
            return;
        }
        if (!own_ || (*now != *own_ && *now != written_))
            own_ = now;
        const float own = std::bit_cast<float>(*own_);
        const auto wanted = std::bit_cast<std::uint32_t>(bonus ? (1 + own) * factor - 1 : own * factor);
        if (*now != wanted && write(wanted))
            written_ = wanted;
    }

private:
    std::optional<std::uint32_t> own_; // the game's own value's bits, read before the first write
    std::uint32_t written_ = 0;        // the bits last written there
};

} // namespace xm::modules
