#pragma once

// The Map tab every kit shares: a drawing page (SDK canvasPage) showing a game's map in layers, each a pyramid of tiles
// (or one picture: one tile), the character and places on it, moved with the arrows, zoomed with + and - and the
// wheel, Tab to another layer, Enter back to the character, a place clicked twice gone to; a place right-clicked is a
// stop of the player's route, which the overlay guides to in order. The kit gives the pictures, where things are and
// the move; the page does the rest.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct PwHost;
struct PwPage;
struct PwCanvas;

namespace mappage {

struct Point {
    double u = 0, v = 0; // the layer's first-level pixels, from its bottom left
};

// A level of detail: its pixel = scale × the first level's + (du, dv), y up.
struct Level {
    double scale = 1, du = 0, dv = 0;
};

// A place on a layer: where it is drawn, where it is in the layer's frame (what the move gets), whether a move can
// reach it (on the layer's own map, not through a conversion) and its name (shown as it is).
struct Place {
    Point at;
    double x = 0, y = 0, z = 0;
    bool direct = false;
    std::string name;
    std::size_t kind = 0; // its Source::kinds entry (its dot's colour, the legend's line hiding it); ignored without kinds
    std::string picture;  // its own picture's key (Source::picture), "" none: drawn when zoomed in, and on its card
    bool uncovered = true; // where the player's map shows already (Source::uncovers): kept when spoilers are hidden
    bool taken = false;    // picked up already: never drawn, counted in its kind's progress (Kind::progress)
    std::string region;    // the region it lies in (shown as it is on its card), "" unknown
};

// A kind of place (a site of grace, a chest...): its legend's label (translated when shown) and its dots' colour (ABGR).
struct Kind {
    std::string label;
    std::uint32_t colour = 0;
    bool travel = false; // places one goes to (sites of grace, signposts): drawn larger, on top, never grouped
    std::string icon;    // its icon (the Overlay's: chest, gem, flame...); "" a plain dot
    std::string family;  // its family in the filters (translated when shown); "": Travel, else Things to find
    bool progress = false; // its places say whether they are taken: the filters count "taken/all"
};

struct Layer {
    std::string label; // translated when shown
    std::vector<Level> levels;
    int tileWidth = 256, tileHeight = 256; // a tile's size in its level's pixels
    bool onlyThere = false; // shown only while the character is on it (a dungeon's plan): Tab passes it otherwise
    double zoom = 0;        // its first zoom (screen pixels per first-level pixel), 0 the page's
};

// The places one travels to (fast travel points, signposts), first in a kit's Source::kinds.
inline Kind travelKind()
{
    return {"Travel points", 0xFF7FD8F0, true, "pin"};
}

// What the page shows at a frame, by layer: the character and the places.
struct Snapshot {
    std::vector<std::optional<Point>> player;
    std::optional<std::size_t> playerLayer;
    bool playerDirect = false; // on its layer's own map
    std::vector<std::vector<Place>> places;
    std::vector<std::string> layerNames; // by layer, as the game names them (already in its language); "" or none: the label
    std::vector<bool> reached; // by layer: a move goes there from the character's layer too (the same world); none: its own only
};

// The player's place for the minimap each frame: its layer, where it is on that layer's map (centre), and what places a
// point of the overlay near it: the player in the overlay's frame (metres, z up: x and y are across the ground), and the
// map pixels a metre along x then y moves by. All 0: the overlay's points cannot be placed.
struct Here {
    std::size_t layer = 0;
    Point centre;
    double x = 0, y = 0;
    Point perX, perY;
    std::vector<Point> foes; // hostile points the kit places itself, where no such rule holds (a painted map)

    Point of(double atX, double atY) const
    {
        const double dx = atX - x, dy = atY - y;
        return {centre.u + dx * perX.u + dy * perY.u, centre.v + dx * perX.v + dy * perY.v};
    }
    bool places() const { return perX.u != 0 || perX.v != 0; }
};

// All on the render thread, quick (what they give read earlier on the kit's own thread).
struct Source {
    std::vector<Layer> layers;
    std::vector<Kind> kinds; // none: every place alike, no legend
    bool uncovers = false;   // the places say whether the player uncovered them: the filters offer to hide the others
    // A place's picture by its key, null while not read; none: no pictures. The render thread.
    std::function<void*(const std::string& key)> picture;
    // A tile's picture for drawImage: null while it is read (`pending` set then), null when the map has none there.
    std::function<void*(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending)> tile;
    std::function<bool(std::size_t layer)> ready; // its tiles can be asked (false: the loading view)
    std::function<Point(std::size_t layer)> middle; // where to look until the character is known
    std::function<Snapshot()> snapshot;           // each frame; the first call may start the kit's work
    // The player's place for the minimap each frame (no places copied), none when not known yet. May be empty: the
    // minimap then falls back to snapshot() (no enemy blips then). Starts the kit's work like snapshot() does.
    std::function<std::optional<Here>()> playerNow;
    // The character sent to `place` (clicked twice, on its layer's own map like the character): the kit moves it on
    // its own thread and says how it went.
    std::function<void(std::size_t layer, const Place& place)> go;
    // Where the overlay sees `place` of `layer` (its frame, metres, z up), none when it cannot (the character on another
    // map): the route's guidance; may be empty (the route only drawn on the map). The overlay's thread.
    std::function<std::optional<std::array<double, 3>>(std::size_t layer, const Place& place)> guide;
    // Said when a place clicked twice cannot be reached from where the character is (in English, translated when said).
    std::string unreachable = "No teleport into or out of a dungeon or a cave: only between places of the open map";
};

inline constexpr std::uint32_t kPinColour = 0xFFE8C070; // ABGR: the game's own pins: one colour, told apart by their icons
inline constexpr std::uint32_t kThingColour = 0xFF5FC8F0; // ABGR: the things to take (chests), apart from the pins
inline constexpr std::uint32_t kRouteColour = 0xFF2080FF; // ABGR: the route's orange, apart from the character's yellow

// The route's first stop where the overlay sees it (Source::guide), its name and how many stops are left with it.
struct Goal {
    double x = 0, y = 0, z = 0;
    std::string name;
    std::size_t count = 0;
    std::uint64_t edit = 0; // the route as it was then: reached() takes off only that stop
};

// The route's first stop, none without a route, a guide, or while the guide cannot place it. The overlay's thread.
std::optional<Goal> goal();

// Whether the map is on screen now (its page drawn in the last half second): what a kit asks the game for only then. Any thread.
bool shownNow();

// The goal reached: taken off the route (unless the route changed since), the player told the next one. Any thread.
void reached(const Goal& goal);

// What the player is told once a kit's go has moved the character to `name`, or failed to (`gone`). Any thread.
void sayGone(const std::string& name, bool gone);

// The page under `parent` (the menu's root: a tab), named `title`, when the host has drawing pages.
void add(const PwHost* host, PwPage* parent, const std::string& title, Source source);

// Draws the minimap for this frame in a screen corner (the overlay's draw, menu closed): the same game map as the
// Map tab, centred on the character, at `zoom` screen pixels per first-level map pixel, in `corner` (0 top-right,
// 1 top-left, 2 bottom-right, 3 bottom-left). `enemies` (x, y in the overlay's frame, Here's): the hostile points its lines found,
// drawn as red dots where Here::places. Does nothing until add() has set the source. The render thread.
void drawMinimap(PwCanvas* canvas, double zoom, int corner, const std::vector<std::pair<double, double>>& enemies);

} // namespace mappage
