#pragma once

// Super damage, on the Player page, for a manifest with an enemies line.

#include "core/manifest.hpp"
#include "unreal/holder.hpp"

struct PwHost;
struct PwPage;

namespace enemies {

// Adds the switch to `page` and starts applying them through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEnemies& line, PwPage* page);

} // namespace enemies
