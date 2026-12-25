// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// UTF-8 to and from the UTF-16 Windows and the games use. A character neither can say comes out as U+FFFD.

#include <string>
#include <string_view>

namespace xm {

std::wstring widened(std::string_view utf8);
std::string narrowed(std::wstring_view utf16);
std::string narrowed(std::u16string_view utf16); // a game's own texts

} // namespace xm
