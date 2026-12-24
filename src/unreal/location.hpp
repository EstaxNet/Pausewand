// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Where an object sits in a function's parameters, given by hand when no parameter names it (inside a structure, or
// behind a pointer): "+0x20", the pointer-sized word at that offset; "+0x8>+0x10", the word at 0x10 in what the word at
// 0x8 points to. A block line takes one in place of a parameter's name; the trace prints them so.

#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace xm::unreal {

constexpr std::int32_t kFarthestOffset = 0x10000; // a written offset past this is a mistake

struct Location {
    std::int32_t offset = 0;
    std::int32_t inner = -1; // after following the pointer at `offset`; -1: the word at `offset` itself
};

inline std::optional<Location> parseLocation(std::string_view text)
{
    const auto number = [](std::string_view part) -> std::optional<std::int32_t> {
        if (!part.starts_with("+0x") || part.size() == 3)
            return std::nullopt;
        std::int32_t value = -1;
        const auto [end, failure] = std::from_chars(part.data() + 3, part.data() + part.size(), value, 16);
        if (failure != std::errc{} || end != part.data() + part.size() || value < 0 || value > kFarthestOffset)
            return std::nullopt;
        return value;
    };
    const std::size_t arrow = text.find('>');
    const auto first = number(text.substr(0, arrow));
    if (!first)
        return std::nullopt;
    if (arrow == std::string_view::npos)
        return Location{*first, -1};
    const auto second = number(text.substr(arrow + 1));
    return second ? std::optional(Location{*first, *second}) : std::nullopt;
}

// The pointer at `offset` in an object of `size` bytes, null when it cannot be read; none past the object's end (another
// object's memory: a character of a class without that place). `read(address, out, bytes)`.
template <class Read>
std::optional<std::uintptr_t> pointerAt(const Read& read, std::uintptr_t object, std::int32_t size, std::int32_t offset)
{
    std::uintptr_t pointed = 0;
    if (offset < 0 || offset + static_cast<std::int32_t>(sizeof(pointed)) > size)
        return std::nullopt;
    if (!read(object + static_cast<std::uintptr_t>(offset), &pointed, sizeof(pointed)))
        pointed = 0;
    return pointed;
}

inline std::string locationText(const Location& at)
{
    return at.inner < 0 ? std::format("+0x{:X}", at.offset) : std::format("+0x{:X}>+0x{:X}", at.offset, at.inner);
}

} // namespace xm::unreal
