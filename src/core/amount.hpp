// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// An amount typed by the player added to what there is, the same in every kit. Header only.

#include <algorithm>
#include <cstdint>

namespace xm {

// `now` plus the amount, kept between 0 (a negative amount takes away what there is, no more) and an int's most.
inline std::int32_t amountAdded(std::int32_t now, int amount)
{
    const long long sum = std::max(0LL, static_cast<long long>(now) + amount);
    return static_cast<std::int32_t>(std::min<long long>(sum, INT32_MAX));
}

} // namespace xm
