// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/path_text.hpp" // utf8, for the paths logged

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace xm {

// UTF-8 log, shared by every process that loads the ASI.
void openLog(const std::filesystem::path& path);
void logLine(std::string_view text);
// From now on, a fatal-looking exception in any thread of the process (an access violation...) is logged with its
// module, address and call stack, so that a player's log names where a crash happened. Some are caught after (the
// game's or the menu's guarded reads): a line is no crash by itself, the last ones before the log ends are.
void logExceptions();

template <class... Args>
void log(std::format_string<Args...> format, Args&&... args)
{
    logLine(std::format(format, std::forward<Args>(args)...));
}

} // namespace xm
