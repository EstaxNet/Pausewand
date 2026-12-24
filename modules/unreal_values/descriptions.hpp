// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the manifest's describe lines say under each switch or button of this module, by the text the player reads in
// English ("Unlimited item use"); the menu translates it like any other text. Filled once, before the pages are built.

#include <map>
#include <string>

namespace descriptions {

inline std::map<std::string, std::string> g_byLabel;

// The manifest's description of that row, else `fallback`.
inline const char* of(const std::string& label, const char* fallback)
{
    const auto found = g_byLabel.find(label);
    return found != g_byLabel.end() ? found->second.c_str() : fallback;
}

} // namespace descriptions
