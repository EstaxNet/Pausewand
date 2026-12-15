#include "core/anticheat.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace xm {
namespace {

// Each anti-cheat's client modules, and the mods adding online play to a game without one, by the start of their file name
// (lower case), and its name as the log says it.
constexpr std::pair<std::string_view, std::string_view> kClients[] = {
    {"easyanticheat", "Easy Anti-Cheat"}, // EasyAntiCheat_x64.dll, EasyAntiCheat_EOS.dll
    {"beclient", "BattlEye"},             // BEClient_x64.dll
    {"eaanticheat", "EA anticheat"},      // EAAntiCheat.GameServiceLauncher.dll
    {"ersc.dll", "Seamless Coop"},        // its own co-op sessions, also with the mod loader's online play off
};

} // namespace

std::optional<std::string> antiCheatOf(std::string_view moduleName)
{
    std::string lower(moduleName);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& [prefix, name] : kClients)
        if (lower.starts_with(prefix))
            return std::string(name);
    return std::nullopt;
}

} // namespace xm
