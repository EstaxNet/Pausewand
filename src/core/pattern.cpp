// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/pattern.hpp"

#include <algorithm>
#include <charconv>

namespace xm {

std::vector<int> parsePattern(std::string_view text)
{
    std::vector<int> pattern;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(" \t");
        if (start == std::string_view::npos)
            break;
        text.remove_prefix(start);
        const std::string_view token = text.substr(0, text.find_first_of(" \t"));
        text.remove_prefix(token.size());

        if (token == "?" || token == "??") {
            pattern.push_back(-1);
            continue;
        }
        unsigned value = 0; // unsigned: from_chars then rejects "-1"
        const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value, 16);
        if (token.size() != 2 || error != std::errc{} || end != token.data() + token.size())
            return {};
        pattern.push_back(static_cast<int>(value));
    }
    return pattern;
}

const std::uint8_t* findPattern(std::span<const std::uint8_t> memory, std::span<const int> pattern)
{
    if (pattern.empty())
        return nullptr;
    const auto found = std::search(memory.begin(), memory.end(), pattern.begin(), pattern.end(),
                                   [](std::uint8_t byte, int wanted) { return wanted < 0 || byte == wanted; });
    return found == memory.end() ? nullptr : &*found;
}

} // namespace xm
