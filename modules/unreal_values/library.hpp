// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Function libraries of the game that tell of its characters, or do to them, what no field does (xm::libraryCall).
// The holder's thread.

#include "objects.hpp"
#include "unreal/manifest.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace library {

struct Question {
    const xm::ManifestCall* call;
    std::uintptr_t object; // {this}
};

// What each answers, as a number (none when it gives none, or its object is gone), all asked in one pass of the game's
// thread: a call of its own waits for a frame each. Empty when the game took none (paused, loading): what was known holds.
std::vector<std::optional<float>> numbers(const xm::unreal::Reader& ue, const objects::Calls& calls, std::uintptr_t pawn,
                                          const std::vector<Question>& questions);

// Calls them in order about that object; false when one could not be.
bool run(const xm::unreal::Reader& ue, const objects::Calls& calls, std::uintptr_t pawn, const std::vector<xm::ManifestCall>& steps,
         std::uintptr_t object);

} // namespace library
