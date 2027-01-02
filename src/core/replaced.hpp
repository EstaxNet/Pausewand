// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// A text with each `what` in it replaced; `by` is not read again, so it may hold `what`.
#pragma once

#include <string>
#include <string_view>

namespace xm {

inline std::string replaced(std::string text, std::string_view what, std::string_view by)
{
    for (std::size_t at = 0; !what.empty() && (at = text.find(what, at)) != std::string::npos; at += by.size())
        text.replace(at, what.size(), by);
    return text;
}

} // namespace xm
