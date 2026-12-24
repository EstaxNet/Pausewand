// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 3: the player's own movement keys, read from the game's bindings file (its input.settings:
// "[section]" lines, then "IK_E=(Action=GI_AxisLeftY,State=Axis,Value=1)" ones), for what the module moves itself.
#pragma once

#include <string_view>
#include <vector>

namespace xm::red3 {

// Each a list of virtual keys (VK_...): any one held counts. Empty when the file binds none.
struct Bindings {
    std::vector<int> forward, back, left, right, up, fast;

    bool found() const { return !forward.empty() && !back.empty() && !left.empty() && !right.empty(); }
};

// The on-foot section's ([Exploration]) keys: its movement axes' (GI_AxisLeftY 1 forward, -1 back; GI_AxisLeftX 1 right,
// -1 left), Jump's (up) and Sprint's (faster); keyboard keys only, each once, in the file's order.
Bindings parseBindings(std::string_view text);

// The virtual key of one of the engine's key names ("IK_E", "IK_LShift"); 0 for a pad's or the mouse's, or one unknown.
int virtualKey(std::string_view name);

} // namespace xm::red3
