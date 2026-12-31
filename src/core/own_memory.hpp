// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The game's memory, read and written through the process's own handle: a page that is not there (an object freed
// meanwhile) fails the call instead of crashing the game. Header only; for sources that include windows.h without its min
// and max macros.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace xm::own_memory {

inline bool readBytes(std::uintptr_t address, void* out, std::size_t size)
{
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, &done) && done == size;
}

inline bool writeBytes(std::uintptr_t address, const void* in, std::size_t size)
{
    SIZE_T done = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), in, size, &done) && done == size;
}

template <typename T>
std::optional<T> readAs(std::uintptr_t address)
{
    T value{};
    return readBytes(address, &value, sizeof(value)) ? std::optional(value) : std::nullopt;
}

// Whether `value` could be where an object lies: aligned, in the addresses a process has.
inline bool couldPoint(std::uintptr_t value)
{
    constexpr std::uintptr_t kLowest = 0x10000, kHighest = 0x7FFFFFFFFFFF;
    return value >= kLowest && value <= kHighest && value % alignof(void*) == 0;
}

inline std::optional<std::uintptr_t> readPointer(std::uintptr_t address)
{
    return readAs<std::uintptr_t>(address);
}

// The word `inner` bytes after `pointed`, 0 if there is none: for a read made at each of a game's calls, on something
// maybe shorter than that. In the page pointed to it is read at once (the caller guards it); past it, where the memory
// may end, through the system, without a fault: even a guarded one is an error in the player's log.
inline std::uintptr_t wordBehind(std::uintptr_t pointed, std::uintptr_t inner)
{
    constexpr std::uintptr_t kPage = 0x1000;
    const std::uintptr_t at = pointed + inner;
    if (pointed / kPage == (at + sizeof(at) - 1) / kPage)
        return *reinterpret_cast<const std::uintptr_t*>(at);
    return readPointer(at).value_or(0);
}

} // namespace xm::own_memory
