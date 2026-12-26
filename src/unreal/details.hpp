// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// An item's details (the manifest's detail lines) as the player reads them.

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace xm::unreal {

// A number as the player reads it: to the hundredth, never in scientific notation (2500000 stays 2500000, not 2.5e+06),
// without trailing zeros ("12.5", "3").
inline std::string decimal(double value)
{
    std::string text = std::format("{:.2f}", value);
    while (text.ends_with('0'))
        text.pop_back();
    if (text.ends_with('.'))
        text.pop_back();
    return text == "-0" ? "0" : text;
}

// One number, or two as a range: whole numbers plain, others with two decimals at most, a comma in the languages that
// write one ("fr", "de", ...). Empty for no number.
inline std::string detailText(const std::vector<double>& values, std::string_view language)
{
    static constexpr std::string_view kCommas[] = {"fr", "de", "es", "it", "pl", "ru", "pt", "cs", "hu", "uk", "sr", "tr", "vi"};
    const bool comma = std::ranges::find(kCommas, language) != std::end(kCommas);
    const auto number = [comma](double value) {
        std::string text = decimal(value);
        if (comma)
            std::ranges::replace(text, '.', ',');
        return text;
    };
    std::string text;
    for (const double value : values)
        text += (text.empty() ? "" : "\xE2\x80\x93") + number(value); // an en dash
    return text;
}

// A detail's line added to `text`, under its label in the player's language; none when it has no value but 0 (a quest
// item weighs nothing, a key has no price).
inline void addDetail(std::string& text, std::string_view label, const std::vector<double>& values, std::string_view language)
{
    if (std::ranges::any_of(values, [](double value) { return value != 0; }))
        text += std::format("{}{}: {}", text.empty() ? "" : "\n", label, detailText(values, language));
}

} // namespace xm::unreal
