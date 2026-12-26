// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's value kept at its place in the game's memory while its switch is on (held_value), whole or some bits of a
// byte, for the kits whose manifests have that line (memory/manifest). Header only; the worker's.

#include "held_value.hpp"

#include "core/own_memory.hpp"
#include "memory/manifest.hpp"

#include <cstdint>
#include <optional>

namespace xm::modules {

// One pass of `line`; `addressOf(place)` says where a place lies now, if it does.
template <typename AddressOf>
void holdAt(const memory::Hold& line, HeldValue<std::uint32_t>& held, bool on, AddressOf addressOf)
{
    const auto read = [&]() -> std::optional<std::uint32_t> {
        std::uint32_t value = 0;
        const std::optional<std::uintptr_t> at = addressOf(line.place);
        return at && own_memory::readBytes(*at, &value, memory::sizeOf(line.kind)) ? std::optional(value) : std::nullopt;
    };
    const auto write = [&](std::uint32_t value) {
        const std::optional<std::uintptr_t> at = addressOf(line.place);
        return at && own_memory::writeBytes(*at, &value, memory::sizeOf(line.kind));
    };
    if (!line.bits) {
        held.pass(on, line.value, read, write, line.off);
        return;
    }
    // A bit:<n>[,<n>...] hold: only those bits kept set, the byte's others as they are.
    const std::uint32_t mask = line.bits;
    if (!read())
        return; // not there (a load, its owner away): switched off meanwhile, the bits' own states are given back once it is
    held.pass(on, mask, [&] { return read().transform([&](std::uint32_t now) { return now & mask; }); },
              [&](std::uint32_t bits) {
                  const auto now = read();
                  return now && write((*now & ~mask) | bits);
              });
}

} // namespace xm::modules
