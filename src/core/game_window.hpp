// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <windows.h>

namespace xm {

// Whether the game is in front: the window in front is the one it draws into, the top-level window holding it (a game
// drawing into a child window), or another window of its own process. A game behind another program is not.
inline bool gameInFront(HWND window)
{
    const HWND front = GetForegroundWindow();
    if (!front)
        return false;
    if (front == window || front == GetAncestor(window, GA_ROOT))
        return true;
    DWORD process = 0;
    GetWindowThreadProcessId(front, &process);
    return process == GetCurrentProcessId();
}

} // namespace xm
