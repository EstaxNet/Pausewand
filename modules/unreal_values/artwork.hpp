// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The game picture of the menu's right panel, for a manifest with an artwork line.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

struct PwHost;

namespace artwork {

// Finds or loads the texture through `holder` (which outlives the module), then hands it to the menu. Nothing on a
// runtime older than SDK 1.1.
void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestArtwork& line);

} // namespace artwork
