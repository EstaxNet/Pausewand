#pragma once

#include <cstddef>
#include <cstdint>

namespace xm {

enum class PixelLayout { Rgba8, Bgra8, Rgb10a2 };
// Srgb: SDR, written as is. Pq: HDR10, PQ-coded BT.2020.
enum class PixelEncoding { Srgb, Pq };

// Converts `count` pixels, taken every `step` pixels from `src`, to 8-bit BGRA sRGB for an image file.
// HDR10 is brought back to SDR with `paperWhite` nits as white; brighter highlights are clipped.
void toBgra8(const std::uint8_t* src, PixelLayout layout, PixelEncoding encoding, float paperWhite, std::size_t count,
             std::size_t step, std::uint8_t* out);

} // namespace xm
