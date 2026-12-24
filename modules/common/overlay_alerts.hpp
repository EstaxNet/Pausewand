// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the Overlay pages of every engine share besides their icons: the radar at the screen's left, the threat alert at
// the top, and the sounds of the treasure detector and the threat alert. Drawn with the menu's canvas (SDK 1.2), heard
// through its tone (SDK 1.3).

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct PwHost;
typedef struct PwCanvas PwCanvas;

namespace alerts {

inline constexpr float kLeftPx = 30;     // the radar and what goes under it, from the screen's left, times the menu's scale
inline constexpr float kRadarPx = 80;    // the radar's radius, times the menu's scale
inline constexpr float kLeftTop = 0.25f; // the radar's top, a part of the screen's height

// The page's "Minimum value" choice: items worth less are not marked.
inline constexpr std::array<const char*, 6> kMinimums{"Any", "25", "50", "100", "250", "500"};
inline constexpr std::array<int, 6> kMinimumValues{0, 25, 50, 100, 250, 500};

// A point on the radar: where it is from the player, in the world's units (those of `range`), and its color. A pinned
// one (the map's marker) shows bigger, and at the edge toward it when out of range; the others are left out then.
struct RadarDot {
    double dx, dy;
    std::uint32_t color;
    bool pinned = false;
};

// The radar: the points around the player seen from above, the view's direction up (`yaw`, radians from the world's x
// axis toward its y), `range` at its edge, the player an arrow at its middle, in screen `corner` (0 top-right, 1 top-left,
// 2 bottom-right, 3 bottom-left).
void drawRadar(const PwHost& host, PwCanvas* canvas, const std::vector<RadarDot>& dots, double yaw, double range, float width,
               float height, float scale, int spot);
// Where the summary, at the left, starts: below what is `side` tall (times the scale; 0: nothing) at `spot` when that is
// at the left too, but at the bottom.
float summaryTop(int spot, float side, float height, float scale);

// The session's summary, from `top` down at the screen's left: each line done something with (a count over 0), in its
// color, then the way walked.
struct SummaryLine {
    std::string label; // translated here
    int count;
    std::uint32_t color;
};
void drawSummary(const PwHost& host, PwCanvas* canvas, const std::vector<SummaryLine>& lines, double walkedMetres, float top,
                 float scale);

// The threat alert's text, at the top middle, when an enemy is `metres` away or nearer than the alert's distance (20 m);
// nothing for a negative distance (none seen).
void drawThreat(const PwHost& host, PwCanvas* canvas, float metres, float width, float height, float scale);

// The two sounds, each on its own thread, quiet with the menu open. The detector beeps faster and higher as the closest
// treasure nears, within 30 m; the threat alert beeps twice when an enemy comes within 20 m, again only after none was
// that near for 5 s. Each distance in metres, negative for none.
struct Sounds {
    std::function<bool()> detectorOn, threatOn;
    std::function<float()> treasureMetres, enemyMetres;
};
void startSounds(const PwHost* host, Sounds sounds);

} // namespace alerts
