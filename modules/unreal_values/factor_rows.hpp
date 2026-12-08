#pragma once

// The rows of the manifest's factors (scale, tablescale and tilt lines): a choice "×<lowest>" ... "×<highest>" by step,
// at ×1 at first, among the page's switches, keeping a float at the factor chosen for the code that reads it.

#include <string>

struct PwHost;
struct PwPage;

namespace factor_rows {

// A choice row for `label` on `page`, with its line, `value` kept at its factor ten times a second (on a thread of its own, started
// with the first row).
void add(const PwHost* host, PwPage* page, const std::string& label, float* value, double lowest, double highest, double step);
// The same factor as a slider (a scale line ending in `slider`: any number of the range), with its line; the host
// writes `value` itself.
void addSlider(const PwHost* host, PwPage* page, const std::string& label, float* value, double lowest, double highest, double step);

} // namespace factor_rows
