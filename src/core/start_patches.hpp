// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What a manifest's `patch pausewand` lines change in the game's code, kept in the player's store from one run to the next:
// where each lies in that build of the game, and the bytes it replaces. Many games ask for their first films before their
// first picture, when no module runs yet: the host writes there what was left on (host/early_patches), the module then
// takes over (modules/common/start_patches).

#include "core/detour.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::start_patches {

struct Patch {
    bool on = false;                    // its switch, as last left
    std::uint32_t at = 0;               // from the start of the file holding the code, as loaded
    std::vector<std::uint8_t> original; // the code's own bytes there
    std::vector<std::uint8_t> written;  // as many
    std::string from;                   // what it was found by; another manifest's is looked for again

    bool operator==(const Patch&) const = default;
};

struct Found {
    std::string library; // the file holding the game's code, "" for its executable
    std::string build;   // that file's (core/build)
    std::vector<Patch> patches;

    bool operator==(const Found&) const = default;
};

// Its name in the store, by the game's executable ("Game" for Game.exe).
std::string fileOf(std::string_view game);

std::string toText(const Found& found);
// None when a line does not read: nothing is then written before the module has looked for it.
std::optional<Found> read(std::string_view text);

// Writes the patch where the code still has its own bytes, or gives those back where it has the patch's; none when there is
// nothing to do, or when the code has neither (not unpacked yet, another version).
std::optional<detour::Patched> put(std::uintptr_t library, const Patch& patch, bool on);

} // namespace xm::start_patches
