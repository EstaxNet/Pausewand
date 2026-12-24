// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <cstddef>
#include <cstdint>

namespace xm {

enum class PixelLayout { Rgba8, Bgra8, Rgb10a2, Rgba16f };
// Srgb: SDR, written as is. Pq: HDR10, PQ-coded BT.2020. ScRgb: linear BT.709 floats, 1.0 being 80 nits.
enum class PixelEncoding { Srgb, Pq, ScRgb };

// Converts `count` pixels, taken every `step` pixels from `src`, to 8-bit BGRA sRGB for an image file.
// HDR10 and scRGB are brought back to SDR with `paperWhite` nits as white; brighter highlights are clipped.
void toBgra8(const std::uint8_t* src, PixelLayout layout, PixelEncoding encoding, float paperWhite, std::size_t count,
             std::size_t step, std::uint8_t* out);

} // namespace xm
