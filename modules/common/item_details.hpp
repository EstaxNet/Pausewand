// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The text beside an item's tile, the same in every engine: its weight and value (each when known), then the game's
// description. Header only.

#include "core/i18n.hpp"

#include <format>
#include <string>

namespace xm::modules {

inline std::string itemDetails(const std::string& weight, const std::string& value, const std::string& description)
{
    std::string details;
    if (!weight.empty())
        details += std::format("{}: {}", xm::tr("Weight"), weight);
    if (!value.empty())
        details += std::format("{}{}: {}", details.empty() ? "" : "\n", xm::tr("Value"), value);
    return details.empty() || description.empty() ? details + description : details + "\n\n" + description;
}

} // namespace xm::modules
