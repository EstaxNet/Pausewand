// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's each lines: one switch per label, on the Player page.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"
#include "objects.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace eaches {

// Adds a switch per label to `page` and starts applying them through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestEach>& lines, objects::Finder object, PwPage* page);

// "Loot around me": the lines with loot= look once at all there is around. Any thread, after start.
void lootAround();

} // namespace eaches
