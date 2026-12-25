// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's block lines: one switch per label, on the Player page.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace blocks {

// Adds a switch per label to `page`; once the game is loaded, finds the functions through `holder` (which outlives the
// module) and has the detour drop their calls about the player while the switch is on.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestBlock>& lines, PwPage* page);

} // namespace blocks
