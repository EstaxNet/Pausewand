// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// An entry of a TMap whose keys are a byte or an int ("Stats[6]": a stats component's map of floats), as the value
// lines and the Overlay page's paths name them.

#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>
#include <utility>
#include <cstdint>
#include <functional>

namespace xm::unreal {

// A field's name with a key, "Stats[10]": the name and the key; none without a key, a bad one or a negative one.
inline std::optional<std::pair<std::string_view, int>> keyedName(std::string_view name)
{
    const std::size_t open = name.find('[');
    int key = -1;
    const char* const end = name.data() + name.size() - 1; // the closing bracket
    if (open == std::string_view::npos || !name.ends_with(']') ||
        std::from_chars(name.data() + open + 1, end, key) != std::from_chars_result{end, std::errc{}} || key < 0)
        return std::nullopt;
    return std::pair{name.substr(0, open), key};
}

// The address of the value of key `key` in the TMap at `field`, or 0. An element is the pair (key, then the value at
// +4), then the hash links: 16 bytes. `data` receives where the map keeps its elements (the game may build them again
// elsewhere), once they are read.
// shortcut: the elements are read as packed, holes of removed entries are not skipped; fine for a fixed table, to
// revisit for a map the game adds to and removes from.
inline std::uintptr_t mapEntry(const std::function<bool(std::uintptr_t, void*, std::size_t)>& read, std::uintptr_t field, int key,
                               std::uintptr_t& data)
{
    constexpr std::uintptr_t kElement = 16, kValue = 4;
    std::uintptr_t elements = 0;
    std::int32_t count = 0;
    if (!read(field, &elements, 8) || !read(field + 8, &count, 4))
        return 0;
    data = elements; // 0 for an empty map: watched all the same, so that its first elements are found
    for (std::int32_t i = 0; elements && i < std::min(count, 4096); ++i) {
        std::int32_t stored = 0;
        if (!read(elements + kElement * static_cast<std::uintptr_t>(i), &stored, 4))
            continue; // never taken for key 0
        if ((key < 256 ? (stored & 0xFF) : stored) == key)
            return elements + kElement * static_cast<std::uintptr_t>(i) + kValue;
    }
    return 0;
}

// The address of the value of key `key` in the TArray at `field` whose elements are pairs of a byte key and a 4-byte
// value at +4 ("Stats[10]": an item's stats, an array of (stat, value)), or 0.
// shortcut: the 8-byte element is assumed (a byte enum and a float); read the inner structure's size if a game's pairs
// are wider.
inline std::uintptr_t arrayEntry(const std::function<bool(std::uintptr_t, void*, std::size_t)>& read, std::uintptr_t field, int key)
{
    constexpr std::uintptr_t kElement = 8, kValue = 4;
    std::uintptr_t elements = 0;
    std::int32_t count = 0;
    if (!read(field, &elements, 8) || !read(field + 8, &count, 4) || !elements)
        return 0;
    for (std::int32_t i = 0; i < std::min(count, 1024); ++i) {
        std::uint8_t stored = 0;
        if (read(elements + kElement * static_cast<std::uintptr_t>(i), &stored, 1) && stored == key)
            return elements + kElement * static_cast<std::uintptr_t>(i) + kValue;
    }
    return 0;
}

// Where object `index` of a TArray of objects at `field` is kept ("Presets[2]", from 0), or 0 when it has fewer.
inline std::uintptr_t objectEntry(const std::function<bool(std::uintptr_t, void*, std::size_t)>& read, std::uintptr_t field, int index)
{
    std::uintptr_t elements = 0;
    std::int32_t count = 0;
    if (!read(field, &elements, 8) || !read(field + 8, &count, 4) || !elements || index < 0 || index >= count)
        return 0;
    return elements + sizeof(std::uintptr_t) * static_cast<std::uintptr_t>(index);
}

} // namespace xm::unreal
