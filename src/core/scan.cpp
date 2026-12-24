// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/scan.hpp"

#include <algorithm>
#include <bit>
#include <type_traits>

namespace xm {
namespace {

template <class T>
bool kept(T was, T is, Change change, T target)
{
    switch (change) {
    case Change::Equal:
        if constexpr (std::is_floating_point_v<T>)
            return is > target - 1 && is < target + 1;
        else
            return is == target;
    case Change::Decreased: return is < was;
    case Change::Increased: return is > was;
    case Change::Unchanged: return is == was;
    case Change::Changed: return is != was;
    }
    return false;
}

} // namespace

std::size_t filterWords(std::span<std::uint32_t> before, std::span<const std::uint32_t> now,
                        std::span<std::uint64_t> alive, ValueType type, Change change, std::uint32_t target)
{
    std::size_t count = 0;
    for (std::size_t block = 0; block < alive.size(); ++block) {
        std::uint64_t keep = 0;
        // Only live bits are visited: later filters run fast.
        for (std::uint64_t bits = alive[block]; bits; bits &= bits - 1) {
            const int bit = std::countr_zero(bits);
            const std::size_t i = block * 64 + static_cast<std::size_t>(bit);
            const bool ok = type == ValueType::Float
                ? kept(std::bit_cast<float>(before[i]), std::bit_cast<float>(now[i]), change, std::bit_cast<float>(target))
                : kept(std::bit_cast<std::int32_t>(before[i]), std::bit_cast<std::int32_t>(now[i]), change,
                       std::bit_cast<std::int32_t>(target));
            if (ok)
                keep |= std::uint64_t{1} << bit;
        }
        alive[block] = keep;
        count += static_cast<std::size_t>(std::popcount(keep));
    }
    std::copy(now.begin(), now.end(), before.begin());
    return count;
}

} // namespace xm
