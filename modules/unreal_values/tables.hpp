// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's tablescale lines: a field of every row of a DataTable at the game's own value times a slider's factor,
// the game's own given back at x1.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace tables {

// Adds a slider per label to `page`, and starts keeping the rows' fields through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestTableScale>& lines, PwPage* page);

} // namespace tables
