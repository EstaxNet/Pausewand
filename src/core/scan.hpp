// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace xm {

enum class ValueType { Float, Int32 };
enum class Change { Decreased, Increased, Unchanged, Changed, Equal };

// Filters a block of 4-byte words read twice: `alive` (one bit per word) keeps only the words
// whose value changed as requested between `before` and `now`, then `before` receives `now`.
// Bits beyond the block size must be zero. Returns the number of words kept.
// Equal keeps the words equal to `target` (raw bits of a float or an int32); a float matches
// within 1, since the game shows it rounded or truncated.
std::size_t filterWords(std::span<std::uint32_t> before, std::span<const std::uint32_t> now,
                        std::span<std::uint64_t> alive, ValueType type, Change change,
                        std::uint32_t target = 0);

} // namespace xm
