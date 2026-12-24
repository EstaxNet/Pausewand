// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace xm {

// IDA-style signature: "48 8B ?? 05". A wildcard byte is -1.
// Returns an empty pattern if the text is invalid.
std::vector<int> parsePattern(std::string_view text);

// First occurrence of the pattern in memory, or nullptr.
const std::uint8_t* findPattern(std::span<const std::uint8_t> memory, std::span<const int> pattern);

} // namespace xm
