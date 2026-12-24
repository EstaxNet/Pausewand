// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A name in lower case (ASCII letters), to compare names an engine writes in any case. Header only.

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace xm {

inline std::string lowered(std::string_view text)
{
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

} // namespace xm
