// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <windows.h>

#include <cstddef>

namespace xm {

// Hides the keyboard, mouse and gamepad from the game while the menu is open.
// Releases always pass through, so no key stays held down on the game side. `gameModule`: the module whose code made
// the swapchain, when it is not the executable (a game whose code is in a DLL): its imports are hooked too.
void installInputGuard(HWND window, HMODULE gameModule = nullptr);
// Hooks DirectInput 8 keyboards and mice, once, if the game has loaded dinput8.dll.
void hookDirectInputIfLoaded();
// Whether a module is the game's own code: in the executable's folder, not the executable, not a graphics layer.
bool isGameCode(HMODULE module);
void setInputBlocked(bool blocked);
// Logs the input paths the game has loaded that are not blocked.
void reportUnguardedInputs();
// Makes the game believe its window is in front (activation messages, GetForegroundWindow),
// so that it accepts posted keys without taking the player's real focus. Creator tool.
void setGameActive(bool active);
// While the game is active, the cursor position it reads (GetCursorPos), in window client pixels.
void setVirtualCursor(int x, int y);

struct PointerMotion {
    long dx = 0, dy = 0; // Raw Input mouse counts
    int wheel = 0;       // in WHEEL_DELTA units of 120, up positive
    bool raw = false;    // the game reads its mouse through Raw Input: dx and dy are meaningful
};
// The mouse motion and wheel kept from the game while blocked, since the last call.
PointerMotion takePointerMotion();

// Whether the game's window was asked to close (Alt+F4) since the last call.
bool takeCloseAsked();

// Turns presses into releases and clears movement. `bytes`: size read by GetRawInputData.
void neutralize(RAWINPUT& input, UINT bytes);

// DirectInput buffered events (DIDEVICEOBJECTDATA, `size` bytes each): only the releases kept, packed at the start;
// for a mouse its motion is dropped too. Returns how many are left.
std::size_t keepReleases(void* events, std::size_t count, std::size_t size, bool keyboard);

} // namespace xm
