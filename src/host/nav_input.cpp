// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/nav_input.hpp"

#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <initializer_list>

namespace xm {

bool typesText(int key)
{
    return (key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z') || (key >= VK_NUMPAD0 && key <= VK_DIVIDE) ||
           (key >= VK_OEM_1 && key <= VK_OEM_3) || (key >= VK_OEM_4 && key <= VK_OEM_8) || key == VK_OEM_102;
}

namespace {

// The character a key gives in the layout of the window in front, shift, caps lock and AltGr included.
std::string character(int key, HKL layout)
{
    BYTE state[256] = {};
    const auto copy = [&](int code) { state[code] = (GetAsyncKeyState(code) & 0x8000) ? 0x80 : 0; };
    for (const int code : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU})
        copy(code);
    state[VK_CAPITAL] = GetKeyState(VK_CAPITAL) & 1;
    wchar_t text[8] = {};
    // 4: leaves the keyboard state alone, so dead keys of the game's own text input are not disturbed.
    const int count = ToUnicodeEx(static_cast<UINT>(key), MapVirtualKeyExW(static_cast<UINT>(key), MAPVK_VK_TO_VSC, layout), state,
                                  text, 8, 4, layout);
    if (count <= 0 || text[0] < 0x20)
        return {}; // dead key (accents typed in two strokes are not supported), or a control character
    char utf8[32] = {};
    WideCharToMultiByte(CP_UTF8, 0, text, count, utf8, sizeof(utf8) - 1, nullptr, nullptr);
    return utf8;
}

} // namespace

bool NavInput::closingHeld() const
{
    constexpr std::array<std::size_t, 5> kClosing{VK_ESCAPE, VK_BACK, VK_RETURN, VK_LBUTTON, VK_RBUTTON};
    return buttons_ != 0 || keys_[menuKey_ & 0xFF] || std::ranges::any_of(kClosing, [&](std::size_t key) { return keys_[key]; });
}

NavFrame NavInput::poll(double now, bool focused, bool typing)
{
    XINPUT_STATE pad{};
    const bool padOk = focused && XInputGetState(0, &pad) == ERROR_SUCCESS;
    const WORD buttons = padOk ? pad.Gamepad.wButtons : 0;
    const auto key = [&](int code) { return focused && (GetAsyncKeyState(code) & 0x8000) != 0; };
    const auto button = [&](WORD mask) { return (buttons & mask) != 0; };
    const auto buttonPressed = [&](WORD mask) { return button(mask) && !(buttons_ & mask); };

    const bool modifier = button(XINPUT_GAMEPAD_LEFT_SHOULDER);
    // Insert with any modifier; a key of Pausewand.ini's with exactly its own, so Ctrl+F8 stays a row's with menu=F8.
    const Shortcut modifiersHeld = (key(VK_CONTROL) ? kCtrl : 0) | (key(VK_SHIFT) ? kShift : 0) | (key(VK_MENU) ? kAlt : 0);
    const bool menuKeyDown = key(menuKey_ & 0xFF) && (menuKey_ == kInsert || modifiersHeld == (menuKey_ & (kCtrl | kShift | kAlt)));
    const bool toggle = menuKeyDown || (modifier && button(XINPUT_GAMEPAD_DPAD_DOWN));

    std::optional<Nav> held;
    if (!modifier) {
        if (key(VK_UP) || button(XINPUT_GAMEPAD_DPAD_UP))
            held = Nav::Up;
        else if (key(VK_DOWN) || button(XINPUT_GAMEPAD_DPAD_DOWN))
            held = Nav::Down;
        else if (key(VK_LEFT) || button(XINPUT_GAMEPAD_DPAD_LEFT))
            held = Nav::Left;
        else if (key(VK_RIGHT) || button(XINPUT_GAMEPAD_DPAD_RIGHT))
            held = Nav::Right;
        else if (key(VK_RETURN) || button(XINPUT_GAMEPAD_A))
            held = Nav::Select;
        else if (key(VK_ESCAPE) || button(XINPUT_GAMEPAD_B))
            held = Nav::Back;
        else if (key(VK_BACK))
            held = Nav::Erase;
    }

    NavFrame frame{repeater_.update(held, now), toggle && !toggleHeld_};
    toggleHeld_ = toggle;

    // Presses: keys down now and up at the last poll.
    std::array<bool, 256> down{};
    for (int code = 1; code < 256; ++code)
        down[static_cast<std::size_t>(code)] = key(code);
    const auto pressed = [&](int code) { return down[static_cast<std::size_t>(code)] && !keys_[static_cast<std::size_t>(code)]; };
    const bool shift = down[VK_SHIFT];
    // Ctrl or Alt alone are shortcuts, not text; both together are AltGr.
    const bool shortcut = down[VK_CONTROL] != down[VK_MENU];

    // The buttons the player presses, whichever one Windows calls primary.
    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    frame.click = pressed(swapped ? VK_RBUTTON : VK_LBUTTON);
    frame.held = down[swapped ? VK_RBUTTON : VK_LBUTTON];
    frame.rightClick = pressed(swapped ? VK_LBUTTON : VK_RBUTTON);
    if (pressed(VK_SPACE) || buttonPressed(XINPUT_GAMEPAD_X))
        frame.pressed.push_back(Nav::Check);
    if (pressed(VK_DELETE) || (!modifier && buttonPressed(XINPUT_GAMEPAD_Y)))
        frame.pressed.push_back(Nav::Alternate);
    if (pressed(VK_TAB))
        frame.pressed.push_back(shift ? Nav::PrevGroup : Nav::NextGroup);
    if (pressed('K') && !shift && !down[VK_CONTROL] && !down[VK_MENU])
        frame.pressed.push_back(Nav::Bind);
    if (pressed('P') && !shift && !down[VK_CONTROL] && !down[VK_MENU])
        frame.pressed.push_back(Nav::Pin);
    if (pressed('F') && down[VK_CONTROL] && !down[VK_MENU]) // a letter alone types in a grid's search
        frame.pressed.push_back(Nav::Favorite);
    if (pressed('S') && down[VK_CONTROL] && !down[VK_MENU])
        frame.pressed.push_back(Nav::Sort);
    const Shortcut modifiers = (down[VK_CONTROL] ? kCtrl : 0) | (shift ? kShift : 0) | (down[VK_MENU] ? kAlt : 0);
    for (int code = 1; code < 256 && !frame.shortcut; ++code)
        if (pressed(code) && !shortcutName(static_cast<Shortcut>(code | modifiers)).empty())
            frame.shortcut = static_cast<Shortcut>(code | modifiers);
    if (!modifier && buttonPressed(XINPUT_GAMEPAD_RIGHT_SHOULDER))
        frame.pressed.push_back(Nav::NextGroup);
    const bool triggers[2] = {padOk && pad.Gamepad.bLeftTrigger > 128, padOk && pad.Gamepad.bRightTrigger > 128};
    if (triggers[0] && !triggers_[0])
        frame.pressed.push_back(Nav::Less);
    if (triggers[1] && !triggers_[1])
        frame.pressed.push_back(Nav::More);

    if (focused && !shortcut) {
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        for (int code = 1; code < 256; ++code) {
            if (!typesText(code) || !pressed(code))
                continue;
            const std::string typed = character(code, layout);
            // Minus and plus (or equals, plus without shift on a QWERTY keyboard) set the quantity.
            if (typed == "-" && !typing)
                frame.pressed.push_back(Nav::Less);
            else if ((typed == "+" || typed == "=") && !typing)
                frame.pressed.push_back(Nav::More);
            else
                frame.text += typed;
        }
    }

    keys_ = down;
    buttons_ = buttons;
    triggers_[0] = triggers[0];
    triggers_[1] = triggers[1];
    // The game just back in front: what is down now (the click that brought it back) was pressed elsewhere.
    const bool back = focused && !focused_;
    focused_ = focused;
    return back ? NavFrame{} : frame;
}

} // namespace xm
