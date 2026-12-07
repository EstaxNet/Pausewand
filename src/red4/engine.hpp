// REDengine 4: the game's own functions, found through the engine's registry and run on the game's thread.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace xm::red4 {

// Reads the engine's functions from the game's address file (beside its executable, the manifest's addresses line) and
// hooks the running state's tick; "" when ready, else what is missing.
std::string install(const std::filesystem::path& addresses);

// Runs calls ("gameTransactionSystem.GiveItemByTDBID(player, Items.money, 1000)", red4/manifest) at the game's next
// tick, maybe with its condition ("<call> if <getter> < 999": nothing done when it does not hold, true); `out` says why
// it could not run, or that the function returned false (a Bool result false refuses it). False when no tick took it within
// `timeoutMs` (the game not running: its main menu, a load; then it never runs), it was refused or it faulted.
// Several calls (a row's) run one after the other at the same tick, what one keeps ("$w = ...") given to the next ones;
// false at the first refused, `out` saying which and why.
bool run(const std::vector<std::string>& calls, std::string& out, int timeoutMs);

// How many times the game stopped ticking for a while since the hook: a load, a menu, a pause. What the game holds
// (a switch's state) may have been remade since.
unsigned stalls();

// Whether the game has its character (a save loaded, not its menus or a load): asked at the game's next tick, false when
// none came within `timeoutMs`. Nothing is run before: a call at the game's start once closed it.
bool characterReady(int timeoutMs);

// Whether the game's time stands still (its pause menu, the menu open over it: gameTimeSystem.IsPausedState); true when
// it cannot tell. What the game updates as it runs (a status effect being applied) waits while it is.
bool gamePaused(int timeoutMs);

} // namespace xm::red4
