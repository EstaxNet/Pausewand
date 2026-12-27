// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Whether the player has a paid add-on of the game's, asked of the Steam library the game itself loaded. Header only.

#include <windows.h>

#include <cstdint>

namespace xm::modules {

// Owned and installed, both, as Steam says it; false too when the game does not run through Steam.
// shortcut: this version of Steam's interface only, look the others up if a game's library exports another.
inline bool steamAddOnInstalled(std::uint32_t app)
{
    const HMODULE steam = GetModuleHandleW(L"steam_api64.dll");
    if (!steam)
        return false;
    using Apps = void* (*)();
    using Installed = bool (*)(void* apps, std::uint32_t app);
    const auto apps = reinterpret_cast<Apps>(GetProcAddress(steam, "SteamAPI_SteamApps_v008"));
    const auto installed = reinterpret_cast<Installed>(GetProcAddress(steam, "SteamAPI_ISteamApps_BIsDlcInstalled"));
    void* const interfaceNow = apps ? apps() : nullptr; // null before the game starts Steam's library
    return interfaceNow && installed && installed(interfaceNow, app);
}

} // namespace xm::modules
