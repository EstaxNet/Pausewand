// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A game's text file (FMG, version 2) as loaded in memory: its texts by id. Pure: the bytes are read by the caller.
//
// Header: its size at 4, its count of groups at 0xC and of texts at 0x10, the offset of its table of texts' offsets at
// 0x18; groups from 0x28, 16 bytes each (the index of its first offset, its first and last ids). Once loaded, its
// offsets became pointers: either is taken (an offset at or past where the file lies counts from it).

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>

namespace xm::memory {

inline constexpr std::uint32_t kTextsMostBytes = 64u << 20; // no text file is this large: a wrong pointer
inline constexpr std::size_t kTextsHeader = 0x28;           // the header's size, the least a file holds
inline constexpr std::size_t kTextsSizeAt = 4;              // where the file's size lies

// The texts of the file in `data`, which lies at `loadedAt` in the game's memory. A file whose groups do not fit its
// count of texts (not a text file) stops there.
std::map<std::int32_t, std::u16string> parseTexts(std::span<const std::uint8_t> data, std::uint64_t loadedAt);

} // namespace xm::memory
