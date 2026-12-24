// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/pixels.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace xm {
namespace {

// ST.2084: PQ code (0..1) to nits.
float pqToNits(float code)
{
    const float e = std::pow(code, 1.0f / 78.84375f);
    const float y = std::max(e - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * e);
    return std::pow(y, 1.0f / 0.1593017578125f) * 10000.0f;
}

std::uint8_t toSrgb8(float linear)
{
    const float c = std::clamp(linear, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return static_cast<std::uint8_t>(s * 255.0f + 0.5f);
}

// An IEEE half float.
float halfToFloat(std::uint16_t h)
{
    const int exponent = h >> 10 & 31, mantissa = h & 1023;
    const float magnitude = exponent == 0    ? std::ldexp(static_cast<float>(mantissa), -24)
                            : exponent == 31 ? 65504.0f // infinity and NaN: brightest
                                             : std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
    return h & 0x8000 ? -magnitude : magnitude;
}

} // namespace

void toBgra8(const std::uint8_t* src, PixelLayout layout, PixelEncoding encoding, float paperWhite, std::size_t count,
             std::size_t step, std::uint8_t* out)
{
    std::array<float, 1024> nits{};
    if (encoding == PixelEncoding::Pq)
        for (std::size_t i = 0; i < nits.size(); ++i)
            nits[i] = pqToNits(static_cast<float>(i) / 1023.0f) / paperWhite;

    const std::size_t size = layout == PixelLayout::Rgba16f ? 8 : 4;
    for (std::size_t i = 0; i < count; ++i, out += 4) {
        const std::uint8_t* pixel = src + i * step * size;
        if (layout == PixelLayout::Rgba16f) {
            std::uint16_t half[3];
            std::memcpy(half, pixel, sizeof(half));
            const float scale = encoding == PixelEncoding::ScRgb ? 80.0f / paperWhite : 1.0f;
            out[2] = toSrgb8(halfToFloat(half[0]) * scale);
            out[1] = toSrgb8(halfToFloat(half[1]) * scale);
            out[0] = toSrgb8(halfToFloat(half[2]) * scale);
        } else if (layout == PixelLayout::Rgb10a2) {
            std::uint32_t packed = 0;
            std::memcpy(&packed, pixel, 4);
            const std::uint32_t r = packed & 1023, g = packed >> 10 & 1023, b = packed >> 20 & 1023;
            if (encoding == PixelEncoding::Pq) {
                // BT.2020 to BT.709, in linear light.
                const float lr = nits[r], lg = nits[g], lb = nits[b];
                out[2] = toSrgb8(1.6605f * lr - 0.5876f * lg - 0.0728f * lb);
                out[1] = toSrgb8(-0.1246f * lr + 1.1329f * lg - 0.0083f * lb);
                out[0] = toSrgb8(-0.0182f * lr - 0.1006f * lg + 1.1187f * lb);
            } else {
                out[2] = static_cast<std::uint8_t>(r >> 2);
                out[1] = static_cast<std::uint8_t>(g >> 2);
                out[0] = static_cast<std::uint8_t>(b >> 2);
            }
        } else {
            const bool bgra = layout == PixelLayout::Bgra8;
            out[0] = pixel[bgra ? 0 : 2];
            out[1] = pixel[1];
            out[2] = pixel[bgra ? 2 : 0];
        }
        out[3] = 255;
    }
}

} // namespace xm
