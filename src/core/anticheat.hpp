// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Pausewand is for single-player play only: a game whose process loads an anti-cheat is one that can be online, and
// the menu then stays off. Anti-cheats are told by the client module they load into the game's process, and so is a mod that
// adds online play.

#include <optional>
#include <string>
#include <string_view>

namespace xm {

// The anti-cheat (or online mod) a module of the game's process belongs to, by its file name ("EasyAntiCheat_EOS.dll"), any case;
// none for any other module.
std::optional<std::string> antiCheatOf(std::string_view moduleName);

} // namespace xm
