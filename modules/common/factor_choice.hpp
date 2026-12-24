// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A multiplier's row on a player module's page: the factor the player chose among its steps or typed, kept for as long as
// the module lives since the host points to it, and the row's default line. Header only.

#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <atomic>
#include <string>
#include <vector>

namespace xm::modules {

// The factor that leaves the game its own values.
inline constexpr float kOwnFactor = 1;

// The row's line when the manifest gives none.
inline constexpr const char* kFactorChoiceLine = "The game's own values times the factor chosen, after each load too; ×1 gives them back.";

// The factors from `lowest` to `highest` by `step` (a range the manifest checked holds 1 in whole steps).
inline std::vector<float> rangeFactors(double lowest, double highest, double step)
{
    std::vector<float> factors;
    const auto count = static_cast<long long>(xm::syntax::rangeCount(lowest, highest, step)); // checked: at most kMostFactors
    for (long long i = 0; i < count; ++i)
        factors.push_back(static_cast<float>(lowest + static_cast<double>(i) * step));
    return factors;
}

class FactorChoice {
public:
    FactorChoice() = default;
    // Not moved: the host writes into it.
    FactorChoice(const FactorChoice&) = delete;
    FactorChoice& operator=(const FactorChoice&) = delete;

    // The row on `page`, at kOwnFactor until the player chooses.
    void add(const PwHost* host, PwPage* page, const std::string& label, const std::vector<float>& steps)
    {
        host->factor(page, label.c_str(), &factor_, steps.data(), static_cast<int>(steps.size()));
    }

    // The factor chosen, any thread.
    float factor() const { return std::atomic_ref(factor_).load(); }
    // The row shows this one instead (what the game has, the one chosen refused).
    void show(float factor) { std::atomic_ref(factor_).store(factor); }

private:
    mutable float factor_ = kOwnFactor; // the menu's (std::atomic_ref takes no const)
};

} // namespace xm::modules
