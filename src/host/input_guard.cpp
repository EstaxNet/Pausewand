#include "host/input_guard.hpp"
#include "host/iat.hpp"
#include "host/log.hpp"

#include <xinput.h>

#include <atomic>

namespace xm {
namespace {

std::atomic<bool> g_blocked{false};
std::atomic<bool> g_pretendActive{false};
std::atomic<long long> g_cursor{-1}; // client x in the high half, y in the low half; -1: none
std::atomic<long> g_dx{0}, g_dy{0}, g_wheel{0};
std::atomic<bool> g_rawMouse{false};
HWND g_window = nullptr;
WNDPROC g_gameProc = nullptr;

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using GetForegroundWindowFn = HWND(WINAPI*)();
using GetCursorPosFn = BOOL(WINAPI*)(LPPOINT);
GetAsyncKeyStateFn g_getAsyncKeyState = nullptr;
GetKeyStateFn g_getKeyState = nullptr;
GetKeyboardStateFn g_getKeyboardState = nullptr;
GetRawInputDataFn g_getRawInputData = nullptr;
XInputGetStateFn g_xinputGetState = nullptr;
GetForegroundWindowFn g_getForegroundWindow = nullptr;
GetForegroundWindowFn g_getActiveWindow = nullptr;
GetForegroundWindowFn g_getFocus = nullptr;
GetCursorPosFn g_getCursorPos = nullptr;

// Logs once each input path the game actually uses.
void seen(std::atomic<bool>& once, const char* what)
{
    if (!once.exchange(true))
        log("game reads its input through {}", what);
}

SHORT WINAPI getAsyncKeyState(int key)
{
    static std::atomic<bool> once;
    seen(once, "GetAsyncKeyState");
    return g_blocked ? 0 : g_getAsyncKeyState(key);
}

// The low bit (caps lock, etc.) stays: only the "pressed" state is hidden.
SHORT WINAPI getKeyState(int key)
{
    static std::atomic<bool> once;
    seen(once, "GetKeyState");
    const SHORT state = g_getKeyState(key);
    return g_blocked ? static_cast<SHORT>(state & 1) : state;
}

BOOL WINAPI getKeyboardState(PBYTE keys)
{
    static std::atomic<bool> once;
    seen(once, "GetKeyboardState");
    const BOOL result = g_getKeyboardState(keys);
    if (result && g_blocked)
        for (int i = 0; i < 256; ++i)
            keys[i] &= 1;
    return result;
}

UINT WINAPI getRawInputData(HRAWINPUT handle, UINT command, LPVOID data, PUINT size, UINT headerSize)
{
    static std::atomic<bool> once;
    seen(once, "Raw Input");
    const UINT result = g_getRawInputData(handle, command, data, size, headerSize);
    if (g_blocked && command == RID_INPUT && data && result != static_cast<UINT>(-1)) {
        // What the game would have seen moves the menu's pointer instead.
        const auto& input = *static_cast<RAWINPUT*>(data);
        if (input.header.dwType == RIM_TYPEMOUSE && result >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
            g_rawMouse = true;
            if (!(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                g_dx += input.data.mouse.lLastX;
                g_dy += input.data.mouse.lLastY;
            }
            if (input.data.mouse.usButtonFlags & RI_MOUSE_WHEEL)
                g_wheel += static_cast<SHORT>(input.data.mouse.usButtonData);
        }
        neutralize(*static_cast<RAWINPUT*>(data), result);
    }
    return result;
}

DWORD WINAPI xinputGetState(DWORD index, XINPUT_STATE* state)
{
    static std::atomic<bool> once;
    seen(once, "XInput");
    const DWORD result = g_xinputGetState(index, state);
    if (g_blocked && result == ERROR_SUCCESS) {
        state->Gamepad = {};
        // A changing packet number: otherwise the game thinks the state is unchanged and keeps the last one.
        state->dwPacketNumber ^= 0x40000000;
    }
    return result;
}

// The game checks every frame whether it is in front: while "active", the answer is yes.
HWND WINAPI getForegroundWindow()
{
    return g_pretendActive ? g_window : g_getForegroundWindow();
}

// Same question asked another way (Unreal 5.6 asks both before taking the mouse).
HWND WINAPI getActiveWindow()
{
    return g_pretendActive ? g_window : g_getActiveWindow();
}

HWND WINAPI getFocus()
{
    return g_pretendActive ? g_window : g_getFocus();
}

// While "active", the game sees the virtual cursor: the player's real cursor is never moved.
BOOL WINAPI getCursorPos(LPPOINT point)
{
    const long long cursor = g_cursor;
    if (!g_pretendActive || cursor < 0 || !point)
        return g_getCursorPos(point);
    POINT client{static_cast<LONG>(cursor >> 32), static_cast<LONG>(cursor & 0xFFFFFFFF)};
    ClientToScreen(g_window, &client);
    *point = client;
    return TRUE;
}

// Classic keyboard and mouse messages, in case the game does not use Raw Input.
// WM_SYSKEYDOWN passes: Alt+F4 must always close the game.
LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    // While made active, the real deactivations (the player using another window) are held back:
    // otherwise the game drops its keyboard focus and ignores the posted keys.
    if (g_pretendActive && ((message == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
                            || (message == WM_ACTIVATEAPP && !wParam) || message == WM_KILLFOCUS))
        return 0;
    if (g_blocked && message == WM_MOUSEWHEEL && !g_rawMouse)
        g_wheel += GET_WHEEL_DELTA_WPARAM(wParam);
    if (g_blocked) {
        switch (message) {
        case WM_KEYDOWN:
        case WM_CHAR:
        case WM_DEADCHAR:
        case WM_UNICHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            return 0;
        }
    }
    return CallWindowProcW(g_gameProc, window, message, wParam, lParam);
}

} // namespace

void neutralize(RAWINPUT& input, UINT bytes)
{
    if (input.header.dwType == RIM_TYPEKEYBOARD && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
        auto& key = input.data.keyboard;
        key.Flags |= RI_KEY_BREAK;
        if (key.Message == WM_KEYDOWN)
            key.Message = WM_KEYUP;
        else if (key.Message == WM_SYSKEYDOWN)
            key.Message = WM_SYSKEYUP;
    } else if (input.header.dwType == RIM_TYPEMOUSE && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
        auto& mouse = input.data.mouse;
        // Each press bit has its release bit right above it; the wheel is cleared.
        constexpr USHORT downs = RI_MOUSE_BUTTON_1_DOWN | RI_MOUSE_BUTTON_2_DOWN | RI_MOUSE_BUTTON_3_DOWN
            | RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN;
        constexpr USHORT ups = downs << 1;
        mouse.usButtonFlags = static_cast<USHORT>((mouse.usButtonFlags & ups) | ((mouse.usButtonFlags & downs) << 1));
        mouse.usButtonData = 0;
        if (!(mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
            mouse.lLastX = mouse.lLastY = 0;
    }
}

PointerMotion takePointerMotion()
{
    return {g_dx.exchange(0), g_dy.exchange(0), static_cast<int>(g_wheel.exchange(0)), g_rawMouse};
}

void reportUnguardedInputs()
{
    // GameInput goes through COM objects, outside the import table: it will need its own blocking.
    if (GetModuleHandleW(L"GameInput.dll"))
        log("GameInput.dll is loaded: input read through GameInput is not hidden from the game");
}

void setInputBlocked(bool blocked)
{
    g_blocked = blocked;
}

void setGameActive(bool active)
{
    if (!g_window)
        return;
    g_pretendActive = active;
    // Back to its real state: active still when the player has the game in front.
    const bool shown = active || g_getForegroundWindow() == g_window;
    PostMessageW(g_window, WM_ACTIVATEAPP, shown, 0);
    PostMessageW(g_window, WM_ACTIVATE, shown ? WA_ACTIVE : WA_INACTIVE, 0);
    log("game window {}", active ? "made active for posted input" : "back to its real state");
}

void setVirtualCursor(int x, int y)
{
    g_cursor = static_cast<long long>(x) << 32 | static_cast<unsigned>(y);
}

void installInputGuard(HWND window)
{
    g_window = window;
    // Read before it is replaced: a message can arrive as soon as it is.
    g_gameProc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window, GWLP_WNDPROC));
    if (!g_gameProc || !SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&windowProc)))
        log("failed: game window procedure not replaced");

    hookImport("user32.dll", "GetAsyncKeyState", 0, &getAsyncKeyState, g_getAsyncKeyState);
    hookImport("user32.dll", "GetRawInputData", 0, &getRawInputData, g_getRawInputData);
    hookImport("user32.dll", "GetKeyState", 0, &getKeyState, g_getKeyState);
    hookImport("user32.dll", "GetKeyboardState", 0, &getKeyboardState, g_getKeyboardState);
    hookImport("user32.dll", "GetForegroundWindow", 0, &getForegroundWindow, g_getForegroundWindow);
    hookImport("user32.dll", "GetCursorPos", 0, &getCursorPos, g_getCursorPos);
    hookImport("user32.dll", "GetActiveWindow", 0, &getActiveWindow, g_getActiveWindow);
    hookImport("user32.dll", "GetFocus", 0, &getFocus, g_getFocus);
    // XInputGetState is ordinal 2 in xinput1_3 and 1_4; xinput9_1_0 is imported by name.
    hookImport("xinput1_4.dll", "XInputGetState", 2, &xinputGetState, g_xinputGetState);
    hookImport("xinput1_3.dll", "XInputGetState", 2, &xinputGetState, g_xinputGetState);
    hookImport("xinput9_1_0.dll", "XInputGetState", 0, &xinputGetState, g_xinputGetState);
}

} // namespace xm
