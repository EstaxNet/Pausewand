// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// UTF-8 text cut between its characters, never inside one. Header only.

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace xm {

// Whether a byte starts a character: any but a continuation byte (10xxxxxx).
inline bool startsCharacter(char c)
{
    return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
}

// How many of the text's bytes to keep for `most` at most, whole characters only.
inline std::size_t wholeCharacters(std::string_view text, std::size_t most)
{
    std::size_t length = std::min(text.size(), most);
    while (length > 0 && length < text.size() && !startsCharacter(text[length]))
        --length;
    return length;
}

// The last character removed whole: its continuation bytes, then its first byte.
inline void eraseLastCharacter(std::string& text)
{
    while (!text.empty() && !startsCharacter(text.back()))
        text.pop_back();
    if (!text.empty())
        text.pop_back();
}

} // namespace xm
