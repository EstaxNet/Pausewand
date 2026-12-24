// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A place as the game's FVector: its bytes, 12 (floats, Unreal 4) or 24 (doubles, Unreal 5), and their text in the
// player's saved positions: hex, two digits a byte. That format is in players' files: it does not change. Header only.

#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace positions {

inline constexpr int kFloats = 12, kDoubles = 24; // an FVector's size

inline std::array<double, 3> vectorOf(const std::vector<std::uint8_t>& bytes)
{
    std::array<double, 3> v{};
    for (std::size_t i = 0; i < v.size(); ++i)
        if (bytes.size() == kDoubles) {
            std::memcpy(&v[i], bytes.data() + 8 * i, 8);
        } else {
            float f = 0;
            std::memcpy(&f, bytes.data() + 4 * i, 4);
            v[i] = f;
        }
    return v;
}

inline std::vector<std::uint8_t> bytesOf(const std::array<double, 3>& v, std::size_t size)
{
    std::vector<std::uint8_t> bytes(size, 0);
    for (std::size_t i = 0; i < v.size(); ++i)
        if (size == kDoubles) {
            std::memcpy(bytes.data() + 8 * i, &v[i], 8);
        } else {
            const float f = static_cast<float>(v[i]);
            std::memcpy(bytes.data() + 4 * i, &f, 4);
        }
    return bytes;
}

inline std::string hexOf(const std::vector<std::uint8_t>& bytes)
{
    std::string text;
    for (const std::uint8_t byte : bytes)
        text += std::format("{:02x}", byte);
    return text;
}

// None for a text that is no FVector (a file edited by hand); a Windows line's end is passed over.
inline std::optional<std::vector<std::uint8_t>> bytesFrom(std::string hex)
{
    if (hex.ends_with('\r'))
        hex.pop_back();
    if (hex.size() != 2 * kFloats && hex.size() != 2 * kDoubles)
        return std::nullopt;
    std::vector<std::uint8_t> bytes(hex.size() / 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const char* const at = hex.data() + 2 * i;
        if (const auto [end, failure] = std::from_chars(at, at + 2, bytes[i], 16); failure != std::errc{} || end != at + 2)
            return std::nullopt;
    }
    return bytes;
}

} // namespace positions
