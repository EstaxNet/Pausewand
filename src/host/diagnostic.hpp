// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/menu.hpp"
#include "host/d3d12_overlay.hpp"

#include <filesystem>
#include <string>

namespace xm {

// A bug report, on the player's action: the versions, the game's executable (size and date), Pausewand's build, the
// modules installed, the settings kept and the log's last two sessions, the player's own folder and user name left out.
// Written in <dir>\Pausewand\diagnostics as a backup. Without `onGitHub`, copied to the clipboard, to paste where help
// is asked. With it, Pausewand's public bug page opens in the player's browser, in front of the game, with the ticket
// written (the player's words, the game, the versions, the modules, the log's errors and its end, each line once): the
// player reads it and sends it. Pausewand itself sends nothing. Done on a thread of its own; each outcome said in a
// banner.
void reportBug(const std::filesystem::path& dir, const Menu& menu, const GameShown& game, const std::string& what, bool onGitHub);

} // namespace xm
