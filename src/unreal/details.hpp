#pragma once

// An item's details (the manifest's detail lines) as the player reads them.

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace xm::unreal {

// One number, or two as a range: whole numbers plain, others with two decimals at most, a comma in the languages that
// write one ("fr", "de", ...). Empty for no number.
inline std::string detailText(const std::vector<double>& values, std::string_view language)
{
    static constexpr std::string_view kCommas[] = {"fr", "de", "es", "it", "pl", "ru"};
    const bool comma = std::ranges::find(kCommas, language) != std::end(kCommas);
    const auto number = [comma](double value) {
        std::string text = std::format("{:.2f}", value);
        while (text.ends_with('0'))
            text.pop_back();
        if (text.ends_with('.'))
            text.pop_back();
        if (comma)
            std::ranges::replace(text, '.', ',');
        return text;
    };
    std::string text;
    for (const double value : values)
        text += (text.empty() ? "" : "\xE2\x80\x93") + number(value); // an en dash
    return text;
}

} // namespace xm::unreal
