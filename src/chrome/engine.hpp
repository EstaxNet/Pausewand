// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "chrome/manifest.hpp"

// A Chrome Engine game (C-Engine) asked through the functions its engine's library exports by name, each called on the
// game's own thread at its next tick; a fault in the game's code is caught and said, never the game's end. Places are the
// game's: metres, y up.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::chrome {

using Vec3 = std::array<float, 3>;

// The engine's functions found and its tick detoured, once: "" when done, else what failed; none while the game has not
// loaded its libraries yet.
std::optional<std::string> install();

// The first match of a signature in the code of the game's library; 0 without one.
std::uintptr_t findInGame(const std::string& signature);

// What the manifest tells of the game's library: where the player's object is now (0: none), and the functions moving it
// and asking for a character (0: not there). Set once; until then, what is asked below finds no character.
struct GameParts {
    std::function<std::uintptr_t()> player;
    std::uintptr_t teleport = 0, summoner = 0, setHour = 0;
    std::function<std::uintptr_t()> clock;   // the game's clock object
    std::size_t clockDay = 0, clockChangedDay = 0; // offsets in it (chrome/manifest, Clock)
};
void setGameParts(GameParts parts);

// Whether the game ticks and has its character in a level that is not loading.
bool ready();
// How many times the game stopped ticking for two seconds or more: a load that ready() may not have seen.
unsigned stalls();

// Where the character stands, and in which level. This and what follows: false, `why` saying it, when the game refused.
struct Here {
    std::string level;
    Vec3 at{};
};
bool readHere(Here& here, std::string& why);

// The view: its place, where it looks and its up (unit vectors), its field of view from top to bottom in degrees.
struct Camera {
    Vec3 place{}, ahead{}, up{};
    float fov = 0;
};
bool readCamera(Camera& camera, std::string& why);

// The character moved there by the game's own teleport.
bool teleport(const Vec3& to, std::string& why);

// What a mark line shows within `range` metres of the player, the dead left out: each one's presets as the game says them
// ("Character;Guard;Tier;Tier_2") and its health's share, -1 unknown (no health= on the line, one that cannot be hurt).
struct Found {
    std::uintptr_t id = 0;
    Vec3 at{};
    std::string presets;
    float health = -1;
};
bool readAround(const MarkLine& mark, float range, std::vector<Found>& found, std::string& why);

// `count` of a character asked for a few metres in front of the view, side by side, on the ground found there.
bool summon(const std::string& character, int count, float spacing, std::string& why);

// The game's clock set to that hour (0 to 24) of the day it is; the weather held at the engine's number, or left to the
// game (kNaturalWeather, chrome/manifest).
bool setHour(float hour, std::string& why);
bool setWeather(int weather, std::string& why);

} // namespace xm::chrome
