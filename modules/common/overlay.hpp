// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Overlay page of every engine: markers over the points its mark lines find around the player, an arrow at the
// screen's edge for the closest out of view, a radar or a minimap, a threat alert, a session summary, a treasure
// detector. Drawn by the menu's overlay (SDK 1.2) while the menu is closed. What is shown, when and how is decided here,
// once for every game (overlay_rules.hpp); a kit gives only what it reads from its engine, through a Source.

#include "core/manifest_syntax.hpp"
#include "module.hpp"
#include "overlay_rules.hpp"
#include "overlay_screen.hpp"

#include <chrono>
#include <concepts>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PwHost;

namespace overlay {

// The view: its place (metres), the direction it looks, its up (unit vectors), its field of view in radians: the
// vertical one, or with `wide` the one across the screen.
struct View {
    double place[3], ahead[3], up[3], fov;
    bool wide = false;
    bool leftHanded = false; // the world's axes turn the other way (screen::Camera)
    std::optional<Place> here; // the character's place, for a view that stands away from it; none: the view's own
};

// One switch of the page: its label, its icon (chest, gem, sword, swords, leaf, bag, scales, or another word for a ring),
// whether it is told the page's Minimum value, and what its row says.
struct Mark {
    std::string label, icon;
    bool minimum = false;
    std::string description;
    bool mapOnly = false; // a line of the Map tab alone: no switch here, never asked for
    xm::syntax::MarkSide side = {}; // what its points are to the player: their color
};

// The switch of a kit's mark line, its row said by its describe line, if any.
template <std::derived_from<xm::syntax::MarkSide> Line>
Mark markOfLine(const Line& line, bool minimum = false)
{
    return {line.label, line.icon, minimum, xm::modules::describedOr(line.label, "Marked when it is near."), false, line};
}

// The switch of the map's marker, a kit's extra or a mark line of its own.
inline constexpr const char* kMapMarker = "Map marker";
inline constexpr const char* kMapMarkerLine = "The marker set on the game's map: its distance, and an arrow toward it when out of view.";
inline constexpr std::uint32_t kMapMarkerColor = 0xFFFFFFFF;
// The first as a mark, after the mark lines' own.
inline Mark mapMarkerMark()
{
    return {kMapMarker, "pin", false, kMapMarkerLine};
}
// Its point, of that mark's number: shown whatever the range, without an id (one taken off is nothing done).
inline Point mapMarkerPoint(double x, double y, double z, std::size_t line)
{
    Point point{x, y, z};
    point.line = line;
    point.color = kMapMarkerColor;
    point.pinned = true;
    return point;
}

// What a look is asked: the points of the `lines` switched on, within `range` metres, worth `minimum` or more; or,
// without `points`, only where the character is (a route guided to with every display off).
struct Asked {
    bool points = false;
    std::vector<bool> lines;
    double range = 0;
    int minimum = 0;
};
// What it found: the points, the lines that answered, the character's place (none: the camera's is taken), and the lines
// something was done with since the last look, where the game's objects tell (none: told from the points' ids).
struct Look {
    std::vector<Point> points;
    std::vector<bool> read;
    std::optional<Place> here;
    std::uintptr_t hereAt = 0;  // where the game keeps it, read again at each frame as Point::placeAt
    std::optional<std::vector<std::size_t>> done;
};

struct Source {
    std::vector<Mark> marks;
    // Where the camera is; none, `error` saying why, when it cannot be read (a loading screen). On a thread of its own,
    // which the call paces; with `viewAtDraw` at each frame instead, on the render thread: plain memory reads then.
    std::function<std::optional<View>(std::string& error)> view;
    bool viewAtDraw = false;
    // The points of mark `line` within `range` metres (worth `minimum` or more), line set to `line`; false and why if not.
    std::function<bool(std::size_t line, double range, int minimum, std::vector<Point>& points, std::string& error)> points;
    // Instead of `points`, every line at once on the kit's own thread, `answer` called there when done (none: nothing
    // could be read). One at a time.
    std::function<void(Asked asked, std::function<void(std::optional<Look>)> answer)> look;
    // Where the thing kept at Point::placeAt is now, at each frame: a plain memory read, as with viewAtDraw; may be empty.
    std::function<std::optional<Place>(std::uintptr_t placeAt)> placeNow;
    std::chrono::milliseconds every{500};  // the points read again
    std::chrono::milliseconds fresh{2000}; // read longer ago, they are another place's (a loading screen)
    std::function<bool()> ready;                 // a save is in and its loading over: nothing drawn before
    std::function<bool()> hides;                 // true while nothing may be drawn over the game, asked with the points; may be empty
    std::function<bool()> hidesNow;              // the same asked at each frame: a plain memory read; may be empty
    // Nothing drawn while Windows shows its mouse cursor (the game's menus, another window). Off where the game's own
    // cursor tells instead (hidesNow): a game may keep Windows' cursor shown while it is played.
    bool windowsCursorHides = true;
    // True while a crosshair is wanted at the screen's centre (a bow drawn), asked at each frame: cheap; may be empty.
    std::function<bool()> crosshair;
    // True while a crosshair's switch is on: the overlay is drawn then, its marks' switches off too; may be empty.
    std::function<bool()> crosshairOn;
    std::function<double()> widest; // the game's picture's widest aspect now, 0 any (screen::Frame::widest); may be empty
    bool minimap = false; // the game has a Map tab (mappage::add): offer the minimap
    bool threat = true;   // a mark line finds enemies: offer the threat alert
    int minimumAtFirst = 1; // the Minimum value choice's first index (25)
    std::vector<screen::Extra> extras; // the kit's own switches, after the mark lines'
};

// Adds the page and starts its threads. Nothing without marks, or with a menu older than SDK 1.2.
void start(const PwHost* host, Source source);

} // namespace overlay
