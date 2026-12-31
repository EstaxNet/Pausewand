// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What every engine's Overlay page shares: its rows (the switches and choices, one switch per mark line) and what it
// draws at each frame the menu is closed: a marker where the camera sees each point, an arrow at the screen's edge for
// the closest out of view of each line, the radar, the session summary and the threat alert. The engine's module reads
// the points and the camera, and gives them here in metres.

#include "overlay_alerts.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;
typedef struct PwCanvas PwCanvas;

namespace screen {

// The page's choices and switches, written by the menu's thread, read by the others through the functions below.
// The corner map choice: nothing, a radar, or a minimap (they show the same surroundings, so at most one at a time).
enum SideView { kSideNone = 0, kSideRadar = 1, kSideMinimap = 2 };

struct Switches {
    bool on = false, arrows = true, detector = false, summary = false, threat = false;
    int sideView = kSideNone; // the corner map: none, radar or minimap (one at a time)
    int range = 1;            // 50 m
    int minimum = 0;          // Any
    int minimapZoom = 1;      // the minimap's zoom choice (×1 by default)
    int sideSpot = 0;         // where the radar or minimap sits (overlay::spotOf)
    std::unique_ptr<bool[]> shown; // one per mark line

    bool isOn();
    bool minimapOn();    // the corner map set to the minimap, read thread-safely (worker and render threads)
    bool radarOn();      // the corner map set to the radar, read thread-safely
    bool marksWanted();  // the overlay, radar or minimap wants the lines' points
    bool lineShown(std::size_t line);
    bool detectorOn(); // with the overlay on
    bool threatOn();   // with the overlay on
    double rangeMetres();
    int minimumValue();
    double minimapZoomScale(); // the minimap zoom choice: 0.5, 1 or 2 times its usual reach
    int sideSpotNow();         // where the radar or minimap sits (overlay::spotOf)
};

// The page's rows: the mark lines' switches (each with its description), then the module's own switches after them
// (the map's marker...), the Minimum value choice and the sounds' switches only when they apply.
struct Line {
    std::string label, description;
    bool onAtFirst = true;
};
struct Extra {
    const char* label;
    const char* description;
    bool* value;
};
struct Page {
    std::vector<Line> lines;
    std::vector<Extra> extras;
    bool minimum = true;  // the Minimum value choice
    int minimumAtFirst = 0;
    bool threat = true;   // the Threat alert switch
    bool detector = true; // the Treasure detector switch
    bool minimap = false; // the Minimap switch (a game with a map tab)
};
void addPage(const PwHost* host, Switches& switches, const Page& page);

// The colors (0xAABBGGRR): a line's own, in the page's order; theft; an enemy.
std::uint32_t lineColor(std::size_t line);
inline constexpr std::uint32_t kTheftColor = 0xFF3030F0;
inline constexpr std::uint32_t kHostileColor = 0xFF3030FF;
inline constexpr std::uint32_t kNeutralColor = 0xFF5AE0FF; // yellow: a character neither for nor against the player
inline constexpr std::uint32_t kFriendColor = 0xFF5AD25A;  // green

// The camera at this frame: its place, the direction it looks and its up (unit vectors), its focal length in pixels
// (the screen's distance at which one unit across is one pixel: from the field of view the engine keeps), and whether
// the world's axes turn the other way (Unreal's: y to the right of x seen from above).
struct Camera {
    double place[3], ahead[3], up[3];
    double focal;
    bool leftHanded = false;
};

// A point to mark, in metres: its line (its closest gets the arrow and the label), color, icon (overlay_icons), the
// name its label says near or when it is its line's closest, a value said after the name (-1 none), its marks.
struct Mark {
    double x = 0, y = 0, z = 0;
    std::size_t line = 0;
    std::uint32_t color = 0;
    std::string icon, name;
    int value = -1;
    bool stolen = false, locked = false;
    bool missing = false; // circled in gold (an ingredient a recipe lacks)
    bool pinned = false;  // the map's marker: its arrow whatever the arrows switch, at the radar's edge when far
    bool goal = false;    // the route's goal (pinned too): its own arrow, larger, in a disc, with its distance
    float bar = -1;       // a health bar's fill, 0 to 1, -1 none
    float posture = -1;   // a thinner bar under it (what is left before a stagger), 0 to 1, -1 none
};

// One frame: the camera, the radar's middle (the player: the marks' distances are from it), the marks, the session so
// far and the closest enemy (metres, negative for none).
struct Frame {
    Camera camera;
    double centre[3] = {};
    std::vector<Mark> marks;
    std::vector<alerts::SummaryLine> summary;
    double walkedMetres = 0;
    float enemyMetres = -1;
    // The game's picture's widest aspect (width over height), 0 any: on a wider screen the game draws black bands at its
    // sides, and the arrows and the edge of the view are the picture's, not the screen's.
    double widest = 0;
};

// The radar (when its switch is on), then, only when `overlayOn`, the overlay's markers, arrows, summary and threat.
void draw(const PwHost& host, PwCanvas* canvas, Switches& switches, Frame frame, bool overlayOn);

// The route's goal (the Map tab's first stop) as a mark of its own line `line` (past the page's): its pin, always its
// arrow, its name with the stops left after it.
Mark goalMark(double x, double y, double z, const std::string& name, std::size_t count, std::size_t line);

// Only the marks, each with its arrow when pinned (the route's goal with the overlay off): no radar, summary or alert.
void drawMarksOnly(const PwHost& host, PwCanvas* canvas, const Frame& frame);

} // namespace screen
