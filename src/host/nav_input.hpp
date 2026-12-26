// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/menu.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xm {

struct NavFrame {
    std::optional<Nav> nav;  // held directions repeat
    bool toggle = false;
    std::vector<Nav> pressed; // one-shot grid keys: check, group, quantity
    std::string text;         // typed this frame, UTF-8, in the player's keyboard layout
    bool click = false;       // left mouse button pressed
    bool held = false;        // left mouse button down now (a drag)
    bool rightClick = false;
    Shortcut shortcut = 0;    // a key that can be a shortcut pressed this frame, with Ctrl, Shift and Alt held
};

// Whether a key types a character in some layout: digits, letters, the numeric keypad, punctuation (OEM keys).
bool typesText(int key);

// Polls the keyboard and gamepad, without relying on the game's messages.
class NavInput {
public:
    // `typing`: a text row is being edited, so minus and plus are text, not a quantity.
    NavFrame poll(double now, bool focused, bool typing = false);
    // The key that opens and closes the menu (Pausewand.ini [keys] menu), with the modifiers it needs; Insert by default.
    // Never one that types (readMenuKey), nor a row's shortcut (reserveShortcut).
    void setMenuKey(Shortcut key) { menuKey_ = key; }
    Shortcut menuKey() const { return menuKey_; }
    // Whether a key, a mouse or a gamepad button that may just have closed the menu was still down at the last poll.
    bool closingHeld() const;

private:
    Repeater repeater_;
    bool toggleHeld_ = false;
    static constexpr Shortcut kInsert = 0x2D; // VK_INSERT
    Shortcut menuKey_ = kInsert;
    std::array<bool, 256> keys_{}; // last state of each virtual key, to find presses
    std::uint16_t buttons_ = 0;
    bool triggers_[2] = {};
    bool focused_ = false;
};

} // namespace xm
