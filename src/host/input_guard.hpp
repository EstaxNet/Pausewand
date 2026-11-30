#pragma once

#include <windows.h>

namespace xm {

// Hides the keyboard, mouse and gamepad from the game while the menu is open.
// Releases always pass through, so no key stays held down on the game side.
void installInputGuard(HWND window);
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

// Turns presses into releases and clears movement. `bytes`: size read by GetRawInputData.
void neutralize(RAWINPUT& input, UINT bytes);

} // namespace xm
