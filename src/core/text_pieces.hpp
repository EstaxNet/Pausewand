// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Pieces taken out of a text: its parts between separators, an XML element's attribute. Header only.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace xm {

// `text` cut at each `separator`, empty parts kept.
inline std::vector<std::string> partsOf(std::string_view text, char separator)
{
    std::vector<std::string> parts;
    for (std::size_t at = 0; at <= text.size();) {
        const std::size_t end = std::min(text.find(separator, at), text.size());
        parts.emplace_back(text.substr(at, end - at));
        at = end + 1;
    }
    return parts;
}

// The value of attribute `name` in an XML element's text ("name" in `<item name = "x" kindname="y">`: x); "" without it.
inline std::string xmlAttribute(std::string_view element, std::string_view name)
{
    const auto afterSpaces = [&](std::size_t at) {
        while (at < element.size() && std::isspace(static_cast<unsigned char>(element[at])))
            ++at;
        return at;
    };
    const auto isAt = [&](std::size_t at, char c) { return at < element.size() && element[at] == c; };
    for (std::size_t at = element.find(name); at != std::string_view::npos; at = element.find(name, at + 1)) {
        if (at != 0 && !std::isspace(static_cast<unsigned char>(element[at - 1])))
            continue; // the end of another attribute's name
        const std::size_t equal = afterSpaces(at + name.size());
        const std::size_t open = isAt(equal, '=') ? afterSpaces(equal + 1) : element.size();
        const std::size_t close = isAt(open, '"') ? element.find('"', open + 1) : std::string_view::npos;
        if (close != std::string_view::npos)
            return std::string(element.substr(open + 1, close - open - 1));
    }
    return {};
}

} // namespace xm
