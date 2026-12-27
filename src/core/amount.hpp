// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Whole numbers of a game changed, the same in every kit: an amount typed by the player added to what there is, a product
// rounded. Header only.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xm {

// `now` plus the amount, kept between 0 (a negative amount takes away what there is, no more) and an int's most.
inline std::int32_t amountAdded(std::int32_t now, int amount)
{
    const long long sum = std::max(0LL, static_cast<long long>(now) + amount);
    return static_cast<std::int32_t>(std::min<long long>(sum, INT32_MAX));
}

// `value` rounded to an int, kept in its range: a product past it would wrap to a negative amount.
inline std::int32_t wholeOf(double value)
{
    return static_cast<std::int32_t>(std::llround(std::clamp<double>(value, INT32_MIN, INT32_MAX)));
}

} // namespace xm
