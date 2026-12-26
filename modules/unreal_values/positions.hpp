// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "unreal/manifest.hpp"

#include <array>
#include <chrono>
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

// The character's movement component (ACharacter::CharacterMovement); 0 for a pawn without one. The holder's thread.
std::uintptr_t movementOf(const xm::unreal::Reader& ue, std::uintptr_t pawn);

// The engine's EMovementMode, as SetMovementMode takes it and MovementMode holds it.
enum MovementMode : std::uint8_t { kHeldStill = 0, kWalking = 1, kFalling = 3, kFlying = 5 };

// The component walking again, or held where it is, with no gravity; false when the game did not take it.
bool setWalking(const xm::unreal::Reader& ue, std::uintptr_t movement, bool walking);

// A teleported character held in the air (movement mode none) this long, while the place's ground streams in: landed
// before it, he would fall through (seen in one game: he came back to his last rest point, the game saving meanwhile).
inline constexpr auto kGroundWait = std::chrono::seconds(6);

// Held by whoever is moving the character: a teleport's move, a step of Fly's. teleports: how many moves were teleports',
// so that Fly goes on from the new place.
std::mutex& moving();
unsigned teleports();

// goTo with no gravity until the ground has had time to stream in, then walking again (on the holder's thread, kGroundWait
// later). `settled`: before walking, moved straight down onto the floor under it (a place whose altitude is not the
// ground's: a fall from it would hurt). The holder's thread.
bool goHeld(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place, std::string& why, bool settled = false);

// Why another teleport is refused when endArrival is false.
inline constexpr const char* kStillHeld = "still held above the map marker, the game takes no call";

// Ends a go to the map marker still waiting for its ground: the character back where it was, walking. Before any other
// teleport, given up when false: the game took none of these calls (stuck in a load), the go still tries to end itself.
// The holder's thread.
bool endArrival(const xm::unreal::Reader& ue);

// Whether such a go holds this movement component: it alone lets it walk again. The holder's thread.
bool arriving(std::uintptr_t movement);

// The game's own travel to `place` (`travel`: "" once on its way, or why not); the character's place before it kept as
// the way back only when it went (as goTo keeps it). The holder's thread.
std::string leaving(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place,
                    const std::function<std::string()>& travel);

} // namespace positions
