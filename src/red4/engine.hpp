// REDengine 4: the game's own functions, found through the engine's registry and run on the game's thread.
#pragma once

#include <filesystem>
#include <string>

namespace xm::red4 {

// Reads the engine's functions from the game's address file (beside its executable, the manifest's addresses line) and
// hooks the running state's tick; "" when ready, else what is missing.
std::string install(const std::filesystem::path& addresses);

// Runs one call ("gameTransactionSystem.GiveItemByTDBID(player, Items.money, 1000)", red4/manifest) at the game's next
// tick; `out` says why it could not run, or that the function returned false. False when no tick took it within
// `timeoutMs` (the game not running: its main menu, a load; then it never runs), it was refused or it faulted.
bool run(const std::string& call, std::string& out, int timeoutMs);

// How many times the game stopped ticking for a while since the hook: a load, a menu, a pause. What the game holds
// (a switch's state) may have been remade since.
unsigned stalls();

} // namespace xm::red4
