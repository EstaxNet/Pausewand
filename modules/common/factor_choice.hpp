#pragma once

// A multiplier's choice row on a player module's page: its factors' texts ("×1", "×2"...), kept for as long as the
// module lives since the host points to them, and the row's default line. Header only.

#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace xm::modules {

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
    // Not moved: the host keeps pointers to the options' texts, which a short string holds inside itself.
    FactorChoice(const FactorChoice&) = delete;
    FactorChoice& operator=(const FactorChoice&) = delete;

    // The choice among `factors` on `page`, bound to `chosen`, set first to the factor 1 (the game's own).
    void add(const PwHost* host, PwPage* page, const std::string& label, int* chosen, const std::vector<float>& factors)
    {
        factors_ = factors;
        for (const float factor : factors_)
            names_.push_back(xm::syntax::factorName(factor));
        for (const std::string& name : names_)
            options_.push_back(name.c_str());
        *chosen = static_cast<int>(std::ranges::min_element(factors_, {}, [](float f) { return std::abs(f - 1.0f); }) - factors_.begin());
        host->choice(page, label.c_str(), chosen, options_.data(), static_cast<int>(options_.size()));
    }

    // The factor at `chosen` (clamped to the options).
    float factor(int chosen) const
    {
        return factors_.empty() ? 1.0f : factors_[static_cast<std::size_t>(std::clamp(chosen, 0, static_cast<int>(factors_.size()) - 1))];
    }

private:
    std::vector<float> factors_;
    std::vector<std::string> names_;
    std::vector<const char*> options_;
};

} // namespace xm::modules
