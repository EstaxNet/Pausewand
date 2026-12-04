#pragma once

// The manifest's set lines, and the menu's own: one switch per label, on the page each is added to.

#include "core/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace sets {

// Adds a switch per label to `page`; every add comes before start.
void add(const PwHost* host, const std::vector<xm::ManifestSet>& lines, PwPage* page);
// Fields given their own value plus `*degrees` (read at each walk; 0: their own back): no switch.
void addDegrees(const PwHost* host, const std::vector<xm::ManifestSet>& lines, float* degrees);
// Keeps the fields of the switches on set, on a thread of its own with a copy of `holder`'s reader.
void start(xm::unreal::Holder& holder);

} // namespace sets
