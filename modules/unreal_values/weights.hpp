// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's weights lines: chances kept in maps of ranked keys (a loot table's rarities) reweighed while their
// slider is off 1 or their switch on, the game's own given back when neither is.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <functional>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace weights {

// The module's object of an owner class (or a path from the character), as for a command.
using Object = std::function<std::uintptr_t(const xm::unreal::Reader&, const std::string& objectClass, std::uintptr_t pawn)>;

// Adds a slider per tilt label and a switch per unlock label to `page`, and starts keeping their chances through
// `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestWeights>& lines, Object object, PwPage* page);

} // namespace weights
