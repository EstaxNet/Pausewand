// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The player's movement keys in a REDengine 4 game, from its user settings file (UserSettings.json, its
// /key_bindings/SettingsLocomotion group): what the free camera moves with.

#include <string_view>
#include <vector>

namespace xm::red4 {

struct Bindings {
    std::vector<int> forward, back, left, right, up, down, fast; // virtual keys

    bool found() const { return !forward.empty() && !back.empty() && !left.empty() && !right.empty(); }
};

// The locomotion group's keys: forward, back, left, right; jump up, crouch (hold or toggle) down, sprint (hold or
// toggle) faster. Each option's "value", else its "default_value"; keys the engine names (IK_E), none for others.
Bindings parseBindings(std::string_view json);

} // namespace xm::red4
