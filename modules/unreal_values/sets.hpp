#pragma once

// The manifest's set lines: one switch per label, on the Player page.

#include "core/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace sets {

// Adds a switch per label to `page` and keeps its fields set through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestSet>& lines, PwPage* page);

} // namespace sets
