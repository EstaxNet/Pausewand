// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Free camera and photo mode for Unreal games, through the engine's own functions only (no per-game discovery):
// a CameraActor spawned where the view is, the player's view switched to it, moved from the keyboard; the game's
// widgets hidden; the world slowed almost to a stop by the caller (the engine's pause freezes the camera too).
// Found on an open-world RPG (Unreal 5.5), 27 November 2026.

#include <functional>
#include <string>

namespace camera {

struct Switches {
    const bool* freeCamera; // the menu's switches, read at each pass
    const bool* hideInterface;
    const bool* fly; // the character itself flies: held in the air, moved from the keyboard, the game's camera kept
};

// What the camera needs from the menu's host.
struct Host {
    std::function<bool()> menuOpen;          // the keys are then the menu's
    std::function<void(bool)> holdInput;      // the game gets no keyboard nor mouse while the camera is free
    std::function<void(long&, long&)> motion; // the mouse motion since the last call, while held
    void* window = nullptr;                   // the game's: its keys are read only while it is in front
    std::function<void(const std::string&)> log, notify;
};

// Starts the thread that follows the switches. ProcessEvent's slot must be known.
// `inputSettingsKeys`: without Enhanced Input mappings, the player's keys are read from the input settings (the
// manifest's movekeys line), else keys by position as before. `lettersByPlace`: its `+byplace`. `enhancedLettersTyped`:
// `movekeys typed`, a letter in the Enhanced Input mappings is the key that types it, not a QWERTY place.
void start(Switches switches, int processEventSlot, Host host, bool inputSettingsKeys = false, bool lettersByPlace = false,
           bool enhancedLettersTyped = false);

} // namespace camera
