// REDengine 4: the game's own functions, found through the engine's registry and run on the game's thread.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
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
// `kept`, when given, is the row's own between its runs (a switch's on then off calls, a hold's passes): what its calls
// keep stays there, holding its references (a modifier kept alive to be removed later) until replaced or released;
// without it, what they keep is given back at the end of the run. `last`, when given, gets the last call's result as a
// number (a show row's value), none when it returns none.
using Bytes = std::array<std::uint8_t, 16>; // a result's first bytes, a handle (object, reference count)
struct KeptValue {
    Bytes bytes{};           // a handle (object, reference count), or a result's first bytes
    std::uintptr_t type = 0; // its type, when the reference is held here (given back by it); 0: none held
};
using Kept = std::map<std::string, KeptValue>;
// `lastBytes`, when given, gets its first 16 bytes (a Vector4's x, y, z, w).
bool run(const std::vector<std::string>& calls, std::string& out, int timeoutMs, Kept* kept = nullptr,
         std::optional<double>* last = nullptr, Bytes* lastBytes = nullptr);
// What `kept` holds given back, at the game's next tick (the module's, when a switch is turned off); emptied.
void release(Kept& kept, int timeoutMs);

// How many times the game stopped ticking for a while since the hook: a load, a menu, a pause. What the game holds
// (a switch's state) may have been remade since.
unsigned stalls();
// Whether the game ticked lately (not its start, a load): asked without waiting. It keeps ticking while paused (calls ran
// with its menu open, 2026-12-07), so a stall is a load.
bool ticking();

// Whether the game has its character (a save loaded, not its menus or a load): asked at the game's next tick, false when
// none came within `timeoutMs`. Nothing is run before: a call at the game's start once closed it.
bool characterReady(int timeoutMs);
// How many times the character's object changed since it was first seen (characterReady): another save loaded, its world
// remade; what a row kept from before belongs to the old one.
unsigned worlds();

// Whether the game's time stands still (its pause menu, the menu open over it: gameTimeSystem.IsPausedState); true when
// it cannot tell. What the game updates as it runs (a status effect being applied) waits while it is.
bool gamePaused(int timeoutMs);

} // namespace xm::red4
