// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Pausewand page's field of view, in every Unreal game: degrees added to the view the camera manager gives, or to
// the fields a manifest's fov lines name (a camera mode's own view). And the black bars, taken away at the same place.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace fov {

// Adds the choice to `page`, and fits the player's camera manager while degrees are added; or, given the manifest's
// fov lines, adds them to those fields instead (before sets::start). While `noBars` is on, the view the camera manager
// computed no longer keeps its aspect ratio, whatever camera it came from.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestSet>& fields, bool* noBars);

} // namespace fov
