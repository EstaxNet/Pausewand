// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's each lines: one switch per label, on the Player page.

#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace eaches {

// The module's object of a command class ("Class>Field": one object reached from a class's), for lines on one object.
using Object = std::function<std::uintptr_t(const xm::unreal::Reader&, const std::string& objectClass, std::uintptr_t pawn)>;

// Adds a switch per label to `page` and starts applying them through `holder`, which outlives the module.
void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestEach>& lines, Object object, PwPage* page);

} // namespace eaches
