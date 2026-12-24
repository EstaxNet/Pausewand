// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A path as text, for a message or the log. Header only.

#include <filesystem>
#include <string>

namespace xm {

// In UTF-8, whatever the path holds: path::string() throws for a name outside Windows' ANSI code page (a user's folder in
// another script), which would end the game where nothing catches it.
inline std::string utf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

} // namespace xm
