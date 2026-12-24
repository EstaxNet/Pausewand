// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Chances by rank (a loot table's rarities, Common first) weighed toward the higher ranks, and ranks a table leaves at 0
// given chances of their own: what a weights line of a manifest does to each row it reaches.

#include <vector>

namespace xm {

// The row's chances reweighed, their total kept. `seeds[rank]` (0: none) is given, as a share of the total, to a rank at
// 0 in the row; together at most kMostSeeded of it, the others sharing what is left. Each other rank above 0 is weighed
// by `factor` to the power of its rank, and by nothing else. The row as it is when it totals 0.
std::vector<double> reweigh(const std::vector<double>& chances, double factor, const std::vector<double>& seeds);

constexpr double kMostSeeded = 0.95; // of a row's total: something is always left for the ranks the game allows

} // namespace xm
