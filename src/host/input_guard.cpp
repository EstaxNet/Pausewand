// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/input_guard.hpp"

#include "core/executable.hpp"
#include "host/iat.hpp"
#include "host/log.hpp"

#include <xinput.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace xm {
namespace {

std::atomic<bool> g_blocked{false};
std::atomic<bool> g_pretendActive{false};
std::atomic<long long> g_cursor{-1}; // client x in the high half, y in the low half; -1: none
std::atomic<long> g_dx{0}, g_dy{0}, g_wheel{0};
std::atomic<bool> g_closeAsked = false;
std::atomic<bool> g_rawMouse{false};
std::atomic<bool> g_rawSeen{false}; // the game read its mouse through Raw Input at least once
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
using SetCursorFn = HCURSOR(WINAPI*)(HCURSOR);
SetCursorFn g_setCursor = nullptr;
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using SetForegroundWindowFn = BOOL(WINAPI*)(HWND);
ClipCursorFn g_clipCursor = nullptr;
SetCursorPosFn g_setCursorPos = nullptr;
SetForegroundWindowFn g_setForegroundWindow = nullptr;
using SetWindowPosFn = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
SetWindowPosFn g_setWindowPos = nullptr;
// The cursor the game last asked for: none shown while the menu is open (it draws its own pointer), given back after.
std::atomic<HCURSOR> g_gameCursor{nullptr};
std::atomic<bool> g_gameCursorKnown{false};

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
            g_rawSeen = true;
            // Places, not motion (a remote desktop, a tablet): the menu's pointer follows Windows' cursor. Their clicks may
            // come without that flag, and without motion.
            if (!(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (input.data.mouse.lLastX || input.data.mouse.lLastY)) {
                g_rawMouse = true;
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

// ---- DirectInput 8 (a CryEngine game reads its keyboard and mouse so): the methods of dinput8's own device class,
// replaced in its virtual table, so that devices the game made before the menu loaded are covered too.

constexpr std::size_t kGetCapabilities = 3, kGetDeviceState = 9, kGetDeviceData = 10;
using DiGetCapabilities = HRESULT(WINAPI*)(void*, DIDEVCAPS*);
using DiGetDeviceState = HRESULT(WINAPI*)(void*, DWORD, void*);
using DiGetDeviceData = HRESULT(WINAPI*)(void*, DWORD, DIDEVICEOBJECTDATA*, DWORD*, DWORD);

// One per table: the ANSI and wide interfaces, keyboards and mice, may each have their own.
struct DiTable {
    void** table = nullptr;
    DiGetCapabilities capabilities = nullptr;
    DiGetDeviceState state = nullptr;
    DiGetDeviceData data = nullptr;
};
DiTable g_di[8]; // twice when an overlay wraps DirectInput: its tables and dinput8's own

// The hooked table of a device; for one whose table is not (a wrapper copying dinput8's entries after they were
// hooked), the first one, dinput8's own (hookDirectInputIfLoaded): its originals are what that wrapper copied.
const DiTable& tableOf(void* device)
{
    void** table = *static_cast<void***>(device);
    for (const DiTable& entry : g_di)
        if (entry.table == table)
            return entry;
    return g_di[0];
}

// DI8DEVTYPE_KEYBOARD, DI8DEVTYPE_MOUSE, or another kind (a joystick, left alone).
BYTE deviceType(const DiTable& entry, void* device)
{
    DIDEVCAPS caps{};
    caps.dwSize = sizeof(caps);
    return SUCCEEDED(entry.capabilities(device, &caps)) ? static_cast<BYTE>(GET_DIDEVICE_TYPE(caps.dwDevType)) : 0;
}

HRESULT WINAPI diGetDeviceState(void* device, DWORD size, void* data)
{
    static std::atomic<bool> once;
    seen(once, "DirectInput");
    const DiTable& entry = tableOf(device);
    const HRESULT result = entry.state(device, size, data);
    // A keyboard's 256 keys, or a mouse's DIMOUSESTATE(2): nothing pressed, no motion (seen by the menu instead).
    if (g_blocked && SUCCEEDED(result) && data) {
        const BYTE type = size == 256 || size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2) ? deviceType(entry, device) : 0;
        if (type == DI8DEVTYPE_MOUSE && (size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2))) {
            // Its motion moves the menu's pointer, unless the game reads the mouse through Raw Input too (counted there).
            if (!g_rawSeen) {
                const auto* mouse = static_cast<const DIMOUSESTATE*>(data);
                g_dx += mouse->lX;
                g_dy += mouse->lY;
                g_wheel += mouse->lZ;
                g_rawMouse = true;
            }
            std::memset(data, 0, size);
        } else if (type == DI8DEVTYPE_KEYBOARD && size == 256) {
            std::memset(data, 0, size);
        }
    }
    return result;
}

HRESULT WINAPI diGetDeviceData(void* device, DWORD objectSize, DIDEVICEOBJECTDATA* events, DWORD* count, DWORD flags)
{
    static std::atomic<bool> once;
    seen(once, "DirectInput");
    const DiTable& entry = tableOf(device);
    const HRESULT result = entry.data(device, objectSize, events, count, flags);
    if (g_blocked && SUCCEEDED(result) && events && count && *count) {
        const BYTE type = deviceType(entry, device);
        // A buffered mouse's motion moves the menu's pointer, as its state's does (Raw Input counted apart).
        if (type == DI8DEVTYPE_MOUSE && !g_rawSeen) {
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(events);
            for (DWORD i = 0; i < *count; ++i) {
                const auto* event = reinterpret_cast<const DIDEVICEOBJECTDATA*>(bytes + std::size_t{i} * objectSize);
                const auto value = static_cast<LONG>(event->dwData);
                if (event->dwOfs == DIMOFS_X)
                    g_dx += value;
                else if (event->dwOfs == DIMOFS_Y)
                    g_dy += value;
                else if (event->dwOfs == DIMOFS_Z)
                    g_wheel += value;
            }
            g_rawMouse = true;
        }
        if (type == DI8DEVTYPE_KEYBOARD || type == DI8DEVTYPE_MOUSE)
            *count = static_cast<DWORD>(keepReleases(events, *count, objectSize, type == DI8DEVTYPE_KEYBOARD));
    }
    return result;
}

// DirectInput as a game asks for it; null on failure.
IDirectInput8W* directInputAsked(HMODULE dinput, REFIID version)
{
    using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
    const auto create = reinterpret_cast<Create>(GetProcAddress(dinput, "DirectInput8Create"));
    IDirectInput8W* input = nullptr; // the ANSI interface has the same layout up to CreateDevice
    return create && SUCCEEDED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, version, reinterpret_cast<void**>(&input), nullptr))
               ? input
               : nullptr;
}

// DirectInput from its library's class factory: dinput8's own, where an overlay that wraps DirectInput8Create (Epic's)
// gives its wrapper to the menu, and the game made its devices before; null on failure.
IDirectInput8W* directInputItself(HMODULE dinput, REFIID version)
{
    using GetClassObject = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
    const auto classObject = reinterpret_cast<GetClassObject>(GetProcAddress(dinput, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    if (!classObject || FAILED(classObject(CLSID_DirectInput8, IID_IClassFactory, reinterpret_cast<void**>(&factory))))
        return nullptr;
    IDirectInput8W* input = nullptr;
    const HRESULT made = factory->CreateInstance(nullptr, version, reinterpret_cast<void**>(&input));
    factory->Release();
    if (FAILED(made))
        return nullptr;
    if (SUCCEEDED(input->Initialize(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION)))
        return input;
    input->Release();
    return nullptr;
}

// Replaces GetDeviceState and GetDeviceData in the table of a device of that kind (keyboard or mouse), ANSI or wide,
// unless that table is hooked already, or a copy of a hooked one (ours would be kept as its original, and call itself).
// Releases `input`; nothing for null.
void hookDirectInput(IDirectInput8W* input, REFIID version, REFGUID kind)
{
    if (!input)
        return;
    IDirectInputDevice8W* device = nullptr;
    if (SUCCEEDED(input->CreateDevice(kind, &device, nullptr))) {
        void** table = *reinterpret_cast<void***>(device);
        DiTable* entry = nullptr;
        for (DiTable& slot : g_di)
            if (slot.table == table || (!slot.table && !entry))
                entry = &slot;
        DWORD protection = 0;
        if (entry && !entry->table && table[kGetDeviceState] != reinterpret_cast<void*>(&diGetDeviceState)
            && VirtualProtect(table + kGetCapabilities, (kGetDeviceData - kGetCapabilities + 1) * sizeof(void*), PAGE_READWRITE, &protection)) {
            entry->capabilities = reinterpret_cast<DiGetCapabilities>(table[kGetCapabilities]);
            entry->state = reinterpret_cast<DiGetDeviceState>(table[kGetDeviceState]);
            entry->data = reinterpret_cast<DiGetDeviceData>(table[kGetDeviceData]);
            entry->table = table;
            std::atomic_ref(table[kGetDeviceState]).store(reinterpret_cast<void*>(&diGetDeviceState));
            std::atomic_ref(table[kGetDeviceData]).store(reinterpret_cast<void*>(&diGetDeviceData));
            VirtualProtect(table + kGetCapabilities, (kGetDeviceData - kGetCapabilities + 1) * sizeof(void*), protection, &protection);
            log("DirectInput {} hooked ({})", &kind == &GUID_SysMouse ? "mice" : "keyboards", &version == &IID_IDirectInput8W ? "wide" : "ANSI");
        }
        device->Release(); // the table lives in dinput8.dll, which the game keeps loaded
    }
    input->Release();
}

HCURSOR WINAPI setCursor(HCURSOR cursor)
{
    g_gameCursorKnown = true;
    const HCURSOR previous = g_gameCursor.exchange(cursor);
    if (g_blocked) {
        g_setCursor(nullptr);
        return previous;
    }
    return g_setCursor(cursor);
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

// Whether the game is only made to believe it is in front, the player using another window: their mouse and their window
// are theirs. A game that thinks it is in front takes the mouse back at each frame, and keeps its window over all the
// others (2026-12-30: the player had to kill one).
bool playerElsewhere()
{
    return g_pretendActive && GetForegroundWindow() != g_window;
}

BOOL WINAPI clipCursor(const RECT* area)
{
    return playerElsewhere() ? TRUE : g_clipCursor(area);
}

BOOL WINAPI setCursorPos(int x, int y)
{
    return playerElsewhere() ? TRUE : g_setCursorPos(x, y);
}

BOOL WINAPI setForegroundWindow(HWND window)
{
    return playerElsewhere() ? TRUE : g_setForegroundWindow(window);
}

// Moved and sized as asked, but not put over the player's window.
BOOL WINAPI setWindowPos(HWND window, HWND after, int x, int y, int width, int height, UINT flags)
{
    return g_setWindowPos(window, after, x, y, width, height, playerElsewhere() ? flags | SWP_NOZORDER | SWP_NOACTIVATE : flags);
}

// Classic keyboard and mouse messages, in case the game does not use Raw Input.
// WM_SYSKEYDOWN passes: Alt+F4 must always close the game.
LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    // While made active, the real deactivations (the player using another window) are held back:
    // otherwise the game drops its keyboard focus and ignores the posted keys.
    if (g_pretendActive && ((message == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
                            || (message == WM_ACTIVATEAPP && !wParam) || message == WM_KILLFOCUS)) {
        // The game, not told, would not let the mouse out, nor another window over its own.
        ClipCursor(nullptr);
        SetWindowPos(g_window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return 0;
    }
    if (message == WM_CLOSE)
        g_closeAsked = true;
    if (g_blocked && message == WM_MOUSEWHEEL && !g_rawMouse && !g_rawSeen)
        g_wheel += GET_WHEEL_DELTA_WPARAM(wParam);
    // The game's cursor hidden while the menu is open, over the window's inside; given back at the next one after.
    if (message == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {
        if (g_blocked) {
            SetCursor(nullptr);
            return TRUE;
        }
        if (g_gameCursorKnown) { // a game that sets its cursor itself: its own back, whatever its procedure does
            const LRESULT result = CallWindowProcW(g_gameProc, window, message, wParam, lParam);
            SetCursor(g_gameCursor);
            return result;
        }
    }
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

bool takeCloseAsked()
{
    return g_closeAsked.exchange(false);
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
    if (blocked && !g_blocked)
        hookDirectInputIfLoaded();
    const bool changed = blocked != g_blocked.exchange(blocked);
    // The cursor shown again or hidden at once, by the window's own thread (a cursor belongs to its thread's input).
    if (changed && g_window)
        PostMessageW(g_window, WM_SETCURSOR, reinterpret_cast<WPARAM>(g_window), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
}

void setGameActive(bool active)
{
    if (!g_window)
        return;
    g_pretendActive = active;
    // Back to its real state: active still when the player has the game in front.
    const bool shown = active || GetForegroundWindow() == g_window;
    PostMessageW(g_window, WM_ACTIVATEAPP, shown, 0);
    PostMessageW(g_window, WM_ACTIVATE, shown ? WA_ACTIVE : WA_INACTIVE, 0);
    log("game window {}", active ? "made active for posted input" : "back to its real state");
}

void setVirtualCursor(int x, int y)
{
    g_cursor = static_cast<long long>(x) << 32 | static_cast<unsigned>(y);
}

// The input functions in a module's imports (the executable's for null): whether it reads keys, a mouse or a gamepad
// through them, rather than only asks for the window in front or the cursor.
static bool hookInputImports(void* module)
{
    bool reads = false;
    reads |= hookImport("user32.dll", "GetAsyncKeyState", 0, &getAsyncKeyState, g_getAsyncKeyState, module);
    reads |= hookImport("user32.dll", "GetRawInputData", 0, &getRawInputData, g_getRawInputData, module);
    reads |= hookImport("user32.dll", "GetKeyState", 0, &getKeyState, g_getKeyState, module);
    reads |= hookImport("user32.dll", "GetKeyboardState", 0, &getKeyboardState, g_getKeyboardState, module);
    hookImport("user32.dll", "GetForegroundWindow", 0, &getForegroundWindow, g_getForegroundWindow, module);
    hookImport("user32.dll", "GetCursorPos", 0, &getCursorPos, g_getCursorPos, module);
    hookImport("user32.dll", "GetActiveWindow", 0, &getActiveWindow, g_getActiveWindow, module);
    hookImport("user32.dll", "GetFocus", 0, &getFocus, g_getFocus, module);
    hookImport("user32.dll", "SetCursor", 0, &setCursor, g_setCursor, module);
    hookImport("user32.dll", "ClipCursor", 0, &clipCursor, g_clipCursor, module);
    hookImport("user32.dll", "SetCursorPos", 0, &setCursorPos, g_setCursorPos, module);
    hookImport("user32.dll", "SetForegroundWindow", 0, &setForegroundWindow, g_setForegroundWindow, module);
    hookImport("user32.dll", "SetWindowPos", 0, &setWindowPos, g_setWindowPos, module);
    // XInputGetState is ordinal 2 in xinput1_3 and 1_4; xinput9_1_0 is imported by name.
    reads |= hookImport("xinput1_4.dll", "XInputGetState", 2, &xinputGetState, g_xinputGetState, module);
    reads |= hookImport("xinput1_3.dll", "XInputGetState", 2, &xinputGetState, g_xinputGetState, module);
    reads |= hookImport("xinput9_1_0.dll", "XInputGetState", 0, &xinputGetState, g_xinputGetState, module);
    return reads;
}

// The menu's own library, in the game's folder too: it reads the keys the game must not get.
static HMODULE ourselves()
{
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<const wchar_t*>(&hookInputImports), &module);
    return module;
}

void installInputGuard(HWND window, HMODULE gameModule)
{
    g_window = window;
    // Read before it is replaced: a message can arrive as soon as it is.
    g_gameProc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window, GWLP_WNDPROC));
    if (!g_gameProc || !SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&windowProc)))
        log("failed: game window procedure not replaced");

    // The executable's imports; when it reads no input itself it only starts the game, whose code is in a DLL (a
    // CryEngine game: a small launcher, then the engine's DLL): that DLL's imports too. Only then: elsewhere the swapchain's
    // maker is often not the game but a layer (Streamline's sl.dlss_g.dll, an overlay), whose imports must stay its own.
    // When that one reads none either (a renderer apart from its engine), each of the game's libraries.
    if (!hookInputImports(nullptr) && !(isGameCode(gameModule) && hookInputImports(gameModule)))
        for (const HMODULE library : executable::modules())
            if (library != ourselves() && isGameCode(library))
                hookInputImports(library);
    hookDirectInputIfLoaded();
}

void hookDirectInputIfLoaded()
{
    // Only in a game that loaded DirectInput itself: the menu never brings it into another. Tried again each time the
    // menu blocks input (a game that loads it after making its swapchain, devices not ready yet), until a table is
    // hooked. One thread at a time: two hooking the same table would keep each other's replacement as the original.
    static std::atomic<bool> done{false};
    static std::mutex hooking;
    if (done)
        return;
    const std::lock_guard lock(hooking);
    if (done)
        return;
    if (const HMODULE dinput = GetModuleHandleW(L"dinput8.dll")) {
        for (const GUID* version : {&IID_IDirectInput8W, &IID_IDirectInput8A})
            for (const GUID* kind : {&GUID_SysKeyboard, &GUID_SysMouse}) {
                hookDirectInput(directInputItself(dinput, *version), *version, *kind); // first: tableOf falls back on it
                hookDirectInput(directInputAsked(dinput, *version), *version, *kind);
            }
        done = g_di[0].table != nullptr;
    }
}

bool isGameCode(HMODULE module)
{
    if (!module || module == GetModuleHandleW(nullptr))
        return false;
    wchar_t exe[MAX_PATH] = {}, path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    GetModuleFileNameW(module, path, MAX_PATH);
    const std::wstring_view folder(exe, std::wstring_view(exe).find_last_of(L'\\') + 1);
    const std::wstring_view name = std::wstring_view(path).substr(std::wstring_view(path).find_last_of(L'\\') + 1);
    // In the game's folder (an overlay is not: Steam's, a capture tool's), and not a graphics layer: a proxy exports the
    // graphics entry points (ReShade's dxgi.dll, Streamline's interposer), Streamline's plugins are named sl.*.
    return _wcsnicmp(path, folder.data(), folder.size()) == 0 && _wcsnicmp(name.data(), L"sl.", 3) != 0 &&
           !GetProcAddress(module, "CreateDXGIFactory1") && !GetProcAddress(module, "D3D12CreateDevice") &&
           !GetProcAddress(module, "D3D11CreateDevice");
}

std::size_t keepReleases(void* events, std::size_t count, std::size_t size, bool keyboard)
{
    auto* bytes = static_cast<std::uint8_t*>(events);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* event = reinterpret_cast<const DIDEVICEOBJECTDATA*>(bytes + i * size);
        // A key or button let go; for a mouse, buttons only (DIMOFS_BUTTON0 on): its axes are motion.
        const bool release = !(event->dwData & 0x80) && (keyboard || event->dwOfs >= DIMOFS_BUTTON0);
        if (release) {
            if (kept != i)
                std::memmove(bytes + kept * size, event, size);
            ++kept;
        }
    }
    return kept;
}

} // namespace xm
