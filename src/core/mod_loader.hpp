// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A game started through me3 (ModEngine 3), the mod loader of FromSoftware's games: what it was told to load, read in the
// environment variable it leaves the game for the DLLs it loads. Its files replace the game's own, and a mod with its own
// servers may be played online.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm {

struct ModLoader {
    bool online = false;               // online play left on (start_online): the menu then stays off, as with an anti-cheat
    std::vector<std::string> packages; // the folders whose files replace the game's, the last one's first (UTF-8)
};

// me3's configuration (JSON), read; none when it is not one.
std::optional<ModLoader> modLoaderOf(std::string_view config);

// This process's; none when the game was not started through me3.
std::optional<ModLoader> modLoader();

} // namespace xm
