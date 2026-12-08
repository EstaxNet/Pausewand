#pragma once

// A multiplier line's choice row on a player module's page: its factors' texts ("×1", "×2"...), kept for as long as
// the module lives since the host points to them, and the row's default line. Header only.

#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <string>
#include <vector>

namespace xm::modules {

// The row's line when the manifest gives none.
inline constexpr const char* kFactorChoiceLine = "The game's own values times the factor chosen, after each load too; ×1 gives them back.";

class FactorChoice {
public:
    FactorChoice() = default;
    // Not moved: the host keeps pointers to the options' texts, which a short string holds inside itself.
    FactorChoice(const FactorChoice&) = delete;
    FactorChoice& operator=(const FactorChoice&) = delete;

    // The choice among `factors` on `page`, bound to `chosen` (the first factor, the game's own, at first).
    void add(const PwHost* host, PwPage* page, const std::string& label, int* chosen, const std::vector<float>& factors)
    {
        for (const float factor : factors)
            names_.push_back(xm::syntax::factorName(factor));
        for (const std::string& name : names_)
            options_.push_back(name.c_str());
        host->choice(page, label.c_str(), chosen, options_.data(), static_cast<int>(options_.size()));
    }

private:
    std::vector<std::string> names_;
    std::vector<const char*> options_;
};

} // namespace xm::modules
