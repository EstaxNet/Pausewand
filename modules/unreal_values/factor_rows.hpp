// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The rows of the manifest's factors (scale, tablescale and tilt lines): a multiplier whose steps go from the lowest to the
// highest by step (or are a scale's list of factors), any number between typed, at ×1 at first, among the page's switches,
// keeping a float at the factor chosen for the code that reads it.

#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace factor_rows {

// A choice row for `label` on `page` among `factors` (xm::modules::rangeFactors for a range), with its line, `value` kept
// at its factor ten times a second (on a thread of its own, started with the first row).
void add(const PwHost* host, PwPage* page, const std::string& label, float* value, const std::vector<float>& factors);
// The same factor as a slider (a scale line ending in `slider`: any number of the range), with its line; the host
// writes `value` itself.
void addSlider(const PwHost* host, PwPage* page, const std::string& label, float* value, double lowest, double highest, double step);

// A regen's choice: Off, then each rate ("1% a second"), Off at first, `value` kept at the percent chosen (0 when Off).
void addRates(const PwHost* host, PwPage* page, const std::string& label, float* value, const std::vector<double>& rates);

} // namespace factor_rows
