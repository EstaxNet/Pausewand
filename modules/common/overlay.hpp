#pragma once

// The Overlay page for an engine whose axes are right-handed with z up (CryEngine, REDengine 3 and 4): markers over the points
// its mark lines find around the player, an arrow at the screen's edge for the closest out of view, a radar, a threat
// alert, a session summary, a treasure detector. Drawn by the menu's overlay (SDK 1.2) while the menu is closed; the
// camera and the points read through the engine's own Source.

#include "map_page.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;

namespace overlay {

// The view: its place, the direction it looks, its up (unit vectors), its vertical field of view in radians.
struct View {
    double place[3], ahead[3], up[3], fov;
};

// A point a mark line found: where, what (its title, empty for the line's label), the thing's own id (with it, the
// session summary counts a point gone while near), and its kind.
struct Point {
    double x = 0, y = 0, z = 0;
    std::string title;
    std::string id;
    std::size_t line = 0;
    bool stolen = false, locked = false, hostile = false, treasure = false;
    float bar = -1; // a health bar's fill, 0 to 1; -1 none
    float posture = -1; // under it, what is left before the enemy staggers, 0 to 1; -1 none
};

// One switch of the page: its label, its icon (chest, gem, sword, swords, leaf, bag, scales, or another word for a ring),
// and whether it is told the page's Minimum value.
struct Mark {
    std::string label, icon;
    bool minimum = false;
};

struct Source {
    std::vector<Mark> marks;
    // Where the camera is; none, `error` saying why, when it cannot be read (a loading screen).
    std::function<std::optional<View>(std::string& error)> view;
    // The points of mark `line` within `range` metres (worth `minimum` or more), line set to `line`; false and why if not.
    std::function<bool(std::size_t line, double range, int minimum, std::vector<Point>& points, std::string& error)> points;
    std::function<bool()> ready;                 // a save is in and its loading over: nothing drawn before
    std::function<bool()> hides;                 // true while nothing may be drawn over the game; may be empty
    std::function<void(const std::string&)> say; // to the log
    // True while a crosshair is wanted at the screen's centre (a bow drawn), asked at each frame: cheap; may be empty.
    std::function<bool()> crosshair;
    // True while a crosshair's switch is on: the overlay is drawn then, its marks' switches off too; may be empty.
    std::function<bool()> crosshairOn;
    // The Map tab's route: its first stop in the view's frame (mappage::goal), guided to even with the overlay off, and
    // taken off once the camera is there (mappage::reached); may be empty.
    std::function<std::optional<mappage::Goal>()> goal;
    std::function<void(const mappage::Goal&)> reached;
    std::function<double()> widest; // the game's picture's widest aspect now, 0 any (screen::Frame::widest); may be empty
    bool minimap = false; // the game has a Map tab (mappage::add): offer the Minimap switch, drawn by mappage::drawMinimap
};

// Adds the page and starts its threads. Nothing without marks, or with a menu older than SDK 1.2.
void start(const PwHost* host, Source source);

} // namespace overlay
