// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Overlay page's marker icons, drawn with the menu's canvas (SDK 1.2).

#include <cstdint>
#include <string>

struct PwHost;
typedef struct PwCanvas PwCanvas;

namespace icons {

// The icon `name` at (x, y), `r` its radius, in `color`, on a disc of `shade`: chest, gem, sword, swords, leaf, bag,
// pin; a ring for any other name. `scale`: the menu's (1 at 1080 pixels of height).
void draw(const PwHost& host, PwCanvas* canvas, const std::string& name, float x, float y, float r, std::uint32_t color,
          std::uint32_t shade, float scale);

} // namespace icons
