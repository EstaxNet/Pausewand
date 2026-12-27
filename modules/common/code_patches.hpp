// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A patch line's bytes written into the game's code while its switch is on, the code's own read first and given back when
// off, for the kits whose manifests have that line (memory/manifest). The game's code stays where it is, so once each way
// is enough. Header only; the worker's.

#include "module.hpp"

#include "core/detour.hpp"
#include "core/own_memory.hpp"
#include "memory/manifest.hpp"

#include <cstdint>
#include <format>
#include <vector>

namespace xm::modules {

struct PatchState {
    bool on = false;                    // the menu's switch (read through atomic_ref)
    bool applied = false;               // the worker's: the line's bytes are in the code
    bool refused = false;               // the worker's: the code cannot be written, not tried again until the switch goes back
    std::vector<std::uint8_t> original; // the worker's: the code's own bytes, read before the first write
};

// One pass of `line`, wanted `on` or off; `addressOf(place)` says where its code lies, once found.
template <typename AddressOf>
void applyPatch(const memory::CodePatch& line, PatchState& state, bool on, AddressOf addressOf)
{
    if (on == state.applied)
        state.refused = false;
    if (on == state.applied || state.refused)
        return;
    const auto at = addressOf(line.place);
    if (!at)
        return; // its base not found yet
    if (state.original.empty()) {
        state.original.resize(line.bytes.size());
        if (!own_memory::readBytes(*at, state.original.data(), state.original.size())) {
            state.original.clear();
            return;
        }
    }
    const std::vector<std::uint8_t>& bytes = on ? line.bytes : state.original;
    const detour::Patched patched = detour::writePatch(*at, bytes.data(), bytes.size());
    if (patched == detour::Patched::Written) {
        state.applied = on;
        say(std::format("patch {}: {}", line.label, on ? "written" : "given back"));
    } else if (patched == detour::Patched::Refused) {
        state.refused = true;
        say(std::format("patch {}: the game's code cannot be written", line.label));
    }
}

} // namespace xm::modules
