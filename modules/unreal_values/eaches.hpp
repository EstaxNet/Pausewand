#pragma once

// The manifest's each lines: one switch per label, on the Player page.

#include "core/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace eaches {

// Adds a switch per label to `page` and starts applying them through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestEach>& lines, PwPage* page);

} // namespace eaches
