#pragma once

#include "core/manifest.hpp"

#include <array>
#include <functional>
#include <optional>

// Teleport for Unreal games: positions of the character saved with their map (in Pausewand.pak, teleport/<game>.txt),
// named, gone back to, and the point before the last teleport; through K2_GetActorLocation and K2_SetActorLocation,
// called on the holder's thread.

#include "unreal/holder.hpp"

#include <pausewand.h>

#include <string>

namespace positions {

// Adds the World page's rows (save, back to the last point, the saved positions) and reads the positions kept in `file`.
// `host` and `holder` live as long as the game.
// With `marker`, "Go to the map marker" too; `isSet`, when given, says whether the player has one set.
using MarkerSet = std::function<bool(const xm::unreal::Reader&, std::uintptr_t pawn)>;
void add(const PwHost& host, xm::unreal::Holder& holder, PwPage* world, std::string file,
         std::optional<xm::ManifestMarker> marker = std::nullopt, MarkerSet isSet = {});

// Where the marker set on the game's map is (its altitude 0 when the map gives none); none without one, or without a
// marker line. The holder's thread.
std::optional<std::array<double, 3>> markerPlace(const xm::unreal::Reader& ue, std::uintptr_t pawn);

// The character moved to `place` (centimetres, as the game's places), the point before kept as the way back; false with
// the reason in `why`. The holder's thread.
bool goTo(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place, std::string& why);

// The character moved straight down from where it is until it meets a floor (or a roof), kSettleCm at most: a place
// whose altitude is not the ground's (a shelter's volume, its middle). "" on success, else why (no floor met: put back
// where it was). The holder's thread.
std::string settle(const xm::unreal::Reader& ue, std::uintptr_t pawn);

// The game's own travel to `place` (`travel`: "" once on its way, or why not); the character's place before it kept as
// the way back only when it went (as goTo keeps it). The holder's thread.
std::string leaving(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place,
                    const std::function<std::string()>& travel);

} // namespace positions
