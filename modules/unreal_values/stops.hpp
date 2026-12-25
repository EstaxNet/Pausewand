// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's stop lines: one switch per label, on the Player page.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <vector>

struct PwHost;
struct PwPage;

namespace stops {

// Adds a switch per label to `page` and keeps the functions stopped through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestStop>& lines, PwPage* page);

// While one lives (on the holder's thread, around a call the player asked for), the stopped functions run again: a
// button that needs one ("Next phase" while the clock is frozen) still works.
class Lift {
public:
    Lift();
    ~Lift();
    Lift(const Lift&) = delete;
    Lift& operator=(const Lift&) = delete;
};

} // namespace stops
