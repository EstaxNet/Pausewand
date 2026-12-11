#pragma once

// Pausewand is for single-player play only: a game whose process loads an anti-cheat is one that can be online, and
// the menu then stays off. Anti-cheats are told by the client module they load into the game's process.

#include <optional>
#include <string>
#include <string_view>

namespace xm {

// The anti-cheat a module of the game's process belongs to, by its file name ("EasyAntiCheat_EOS.dll"), any case;
// none for any other module.
std::optional<std::string> antiCheatOf(std::string_view moduleName);

} // namespace xm
