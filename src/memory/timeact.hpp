// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A game's animation events file (TAE, version 0x1000D) as loaded in memory: its offsets made pointers, and its events'
// times written in place of their offsets (2026-12-16). For each animation, its events, each when it starts and ends and
// what it does. Pure: the bytes are read by the caller.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace xm::memory {

inline constexpr std::size_t kEventsFileHeader = 0x60;       // the header's size, the least a file holds
inline constexpr std::size_t kEventsFileSizeAt = 0xC;        // where the file's size lies
inline constexpr std::uint32_t kEventsMostBytes = 64u << 20; // no such file is this large: a wrong pointer

struct TimedEvent {
    std::uint64_t endAt = 0; // where its end time lies
    float from = 0, to = 0;  // seconds into the animation
};

// The events of that type whose first int is `first`, in the file in `data`, which lies at `loadedAt` in the game's
// memory; none for anything else than a loaded file.
std::vector<TimedEvent> timedEvents(std::span<const std::uint8_t> data, std::uint64_t loadedAt, std::uint32_t type, std::int32_t first);

} // namespace xm::memory
