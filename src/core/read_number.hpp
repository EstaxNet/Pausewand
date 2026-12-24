// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A text read as one number. Header only.

#include <charconv>
#include <string_view>
#include <system_error>
#include <type_traits>

namespace xm {

// The whole of `text` as a number, into `out`; false for anything else ("", "5x", one past the type's range). Takes inf
// and nan, as std::from_chars does: what cannot use them asks std::isfinite.
template <typename Number>
bool readNumber(std::string_view text, Number& out, int base = 10)
{
    const char* const last = text.data() + text.size();
    std::from_chars_result read;
    if constexpr (std::is_floating_point_v<Number>)
        read = std::from_chars(text.data(), last, out);
    else
        read = std::from_chars(text.data(), last, out, base);
    return read.ec == std::errc{} && read.ptr == last;
}

} // namespace xm
