#pragma once

// Teleport for Unreal games: positions of the character saved with their map (in Pausewand.pak, teleport/<game>.txt),
// named, gone back to, and the point before the last teleport; through K2_GetActorLocation and K2_SetActorLocation,
// called on the holder's thread.

#include "unreal/holder.hpp"

#include <pausewand.h>

#include <string>

namespace positions {

// Adds the World page's rows (save, back to the last point, the saved positions) and reads the positions kept in `file`.
// `host` and `holder` live as long as the game.
void add(const PwHost& host, xm::unreal::Holder& holder, PwPage* world, std::string file);

} // namespace positions
