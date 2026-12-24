// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once
// A regeneration's choice of rates, the same in every kit: Off first, then each rate as "<n>% a second".

#include "core/i18n.hpp"

#include <string>
#include <vector>

namespace xm::modules {

// The options' texts, in English (translated when shown, so the player's settings keep the same names in any language).
template <typename Rate>
std::vector<std::string> rateNames(const std::vector<Rate>& rates)
{
    std::vector<std::string> names{"Off"};
    for (const Rate rate : rates)
        names.push_back(xm::later("{}% a second", rate));
    return names;
}

} // namespace xm::modules
