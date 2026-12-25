// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's literal lines: one switch (or choice of factors) per label, on the Player page.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace literals {

// Adds a row per label to `page` and keeps the blueprints' constants changed through `holder`, which outlives the
// module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestLiteral>& lines, PwPage* page);

} // namespace literals
