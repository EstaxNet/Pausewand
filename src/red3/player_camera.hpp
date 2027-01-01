// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// REDengine 3: the camera that follows the player's character, as the engine's director asks it where it is before each
// picture (ICamera's second virtual function). The scenes, the dialogues and the free camera have cameras of their own, and
// the director blends from one to the other by itself: what is changed here is seen only while the game follows the character.

#include <cstddef>
#include <string>

namespace xm::red3 {

// What the camera answers (read in the engine's own, 2027-01-01): angles in degrees, yaw 0 looking along +y and growing to
// the left, lengths in metres.
struct PlayerCamera {
    float place[4];
    float roll, pitch, yaw;
    std::byte unknown[0x14];
    float fov, nearest, farthest;      // 0x30; the planes it draws between
    bool ownNearest, ownFarthest;      // those planes are the camera's own choice, else the game's
};
static_assert(offsetof(PlayerCamera, fov) == 0x30 && offsetof(PlayerCamera, ownNearest) == 0x3C);

// `moved` called on the game's thread with each answer, to change it in place. Once, for the game's life; "" when done, else
// what is missing. Seconds of reading the executable: from a worker.
std::string followPlayerCamera(void (*moved)(PlayerCamera&));

} // namespace xm::red3
