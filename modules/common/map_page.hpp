// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab every kit shares: a drawing page (SDK canvasPage) showing a game's map in layers, each a pyramid of tiles
// (or one picture: one tile), the character and places on it, moved with the arrows, zoomed with + and - and the
// wheel, Tab to another layer, Enter back to the character, a place clicked twice gone to; a place right-clicked is a
// stop of the player's route, which the overlay guides to in order. The kit gives the pictures, where things are and
// the move; the page does the rest.

#include "positions.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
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
    std::optional<std::size_t> number; // what a kept route calls it, when a layer before it may come or go (a paid add-on's); none: its index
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
    std::function<bool()> unreadable; // the game's files do not open: said in place of the loading view; may be empty
    std::function<Point(std::size_t layer)> middle; // where to look until the character is known
    std::function<Snapshot()> snapshot;           // each frame; the first call may start the kit's work
    // The character sent to `place` (clicked twice, on its layer's own map like the character): the kit moves it on
    // its own thread and says how it went.
    std::function<void(std::size_t layer, const Place& place)> go;
    // Where the overlay sees `place` of `layer` (its frame, metres, z up), none when it cannot (the character on another
    // map): the route's guidance; may be empty (the route only drawn on the map). The overlay's thread.
    std::function<std::optional<std::array<double, 3>>(std::size_t layer, const Place& place)> guide;
    // Said when a place clicked twice cannot be reached from where the character is (in English, translated when said).
    std::string unreachable = "No teleport into or out of a dungeon or a cave: only between places of the open map";
};

// A teleport to a point of the map lands this high over it, in metres.
inline constexpr double kAboveGround = 0.5;

inline constexpr std::uint32_t kPinColour = 0xFFE8C070; // ABGR: the game's own pins: one colour, told apart by their icons
inline constexpr std::uint32_t kThingColour = 0xFF5FC8F0; // ABGR: the things to take (chests), apart from the pins
inline constexpr std::uint32_t kRouteColour = 0xFF2080FF; // ABGR: the route's orange, apart from the character's yellow

inline constexpr std::size_t kFirstPinKind = 1; // of pinKinds: the first map pin line's, after the travel points'

// The kinds of a map with the game's own pins: the travel points' (one legend line hides them), then each map pin line's,
// counted "done/all" when it says they are done.
inline std::vector<Kind> pinKinds(const std::vector<xm::syntax::PinKind>& lines)
{
    std::vector<Kind> kinds = {travelKind()};
    for (const xm::syntax::PinKind& line : lines) {
        kinds.push_back({line.label, kPinColour, false, line.icon});
        kinds.back().progress = line.ends;
    }
    return kinds;
}

// Those of a manifest's map pins line, null or an empty optional without one.
template <typename Pins>
std::vector<Kind> pinKindsOf(const Pins& pins)
{
    return pinKinds(pins ? pins->kinds : std::vector<xm::syntax::PinKind>{});
}

// A layer of square tiles in `levels` levels, the most detailed first, each next half the size.
inline Layer halvedLayer(const std::string& label, int levels, int tile)
{
    Layer layer{label, {}, tile, tile};
    for (int level = 0; level < levels; ++level)
        layer.levels.push_back({std::ldexp(1.0, -level), 0, 0});
    return layer;
}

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

// A game's title on one line: some break theirs ("Bracelet\nof amber"), which a file's lines and tabs cannot hold.
std::string oneLine(std::string title);

// The goal reached: taken off the route (unless the route changed since), the player told the next one. Any thread.
void reached(const Goal& goal);

// What the player is told once a kit's go has moved the character to `name`, or failed to (`gone`). Any thread.
void sayGone(const std::string& name, bool gone);

// Of the places one can go to, the nearest to a point of the world, metres; none without any. `second`: the place's other
// coordinate on the ground (its y, or its z where y is the height).
struct Nearest {
    Place place;
    double metres;
};
inline std::optional<Nearest> nearestTo(const std::vector<Place>& places, double x, double other, double Place::* second)
{
    const Place* best = nullptr;
    const auto metres = [&](const Place& place) { return std::hypot(place.x - x, place.*second - other); };
    for (const Place& place : places)
        if (place.direct && (!best || metres(place) < metres(*best)))
            best = &place;
    return best ? std::optional(Nearest{*best, metres(*best)}) : std::nullopt;
}
// Its name, with how far from the map's marker it is.
inline std::string saidFromMarker(const Nearest& nearest)
{
    return xm::trf("{} ({} m from the marker)", xm::tr(nearest.place.name.c_str()), std::format("{:.0f}", nearest.metres));
}
// The row kGoToMarker of a kit that goes to the known place nearest to the marker, asked for by `press`.
inline void addGoToMarker(const PwHost* host, PwPage* world, void (*press)(void*))
{
    host->action(world, xm::modules::positions::kGoToMarker, press, nullptr);
    host->describe(world, xm::tr("To the known place nearest the marker set on the game's map: a travel point, a treasure. The toast says how far."));
}
// Said when the map's thread has not read its places yet.
inline constexpr const char* kMapUnreadable = "Not available";
inline constexpr const char* kMapNotRead = "The map is being read: try again in a moment";

// Source::go of a kit that moves the character on its worker: `character` is the kit's (its onWorker and go), `target`
// the place in its terms. Where it was is kept for "Back to the last point".
template <typename Character, typename Where>
void sendTo(const Character& character, Where target, const std::string& name)
{
    character.onWorker([&character, target = std::move(target), name] {
        const auto from = xm::modules::positions::placeNow();
        std::string why;
        const bool gone = character.go(target, why);
        if (gone && from)
            xm::modules::positions::keepLastPoint(*from, [](const auto&) { return false; });
        if (!gone)
            xm::modules::say("map: " + name + ": " + why);
        sayGone(name, gone);
    });
}

// The page under `parent` (the menu's root: a tab), named `title`, when the host has drawing pages.
void add(const PwHost* host, PwPage* parent, const std::string& title, Source source);

// ---- The minimap, drawn here for every game. A kit only tells where the character is (follow); the rest is common: the
// slide from one place to the next, the enemies, the places, the corner, the zoom, and nothing while it is not known.

// Where the character is: its layer, the point of that layer's map, where the overlay sees it (metres across the ground),
// and how many map pixels a metre covers there (0: not measured this time).
struct Standing {
    std::size_t layer = 0;
    Point at;
    double x = 0, y = 0;
    double pixelsPerMetre = 0;
};
// Where places the overlay sees (metres, z up) are on `layer`'s map, none for those it does not show.
using Placing = std::function<std::vector<std::optional<Point>>(std::size_t layer, const std::vector<std::array<double, 3>>& places)>;

// The character is there now: told by the kit on its own thread, every followEvery(). `placing` is called at once, on that
// thread, when the enemies changed; none: the map keeps one scale near the character (Standing::pixelsPerMetre, along
// the world's x and y). Nothing told while it is nowhere (a load): the minimap hides by itself.
void follow(const Standing& standing, const Placing& placing = {});

// Whether the minimap is drawn (the last half second). Any thread.
bool minimapShown();

// Whether a kit asks its places' states (known, done) again, `last` then set to now: every `every` while the Map tab is
// shown; for the minimap alone every minute only, as a game that answers on its own thread is being played. At once
// after a load, for either.
bool statesDue(std::chrono::steady_clock::time_point& last, std::chrono::steady_clock::duration every);

// How long a kit waits between two follow: less while the minimap is drawn. Any thread.
std::chrono::milliseconds followEvery();

// The enemies the overlay found at its last look (metres, z up). The thread it was read on.
void foes(std::vector<std::array<double, 3>> places);

inline constexpr float kMiniSide = 220; // the minimap's side, menu pixels at 1080 lines

// Draws the minimap for this frame at the screen's edge (the overlay's draw, menu closed): the same game map as the
// Map tab, centred on the character, `zoom` times its usual reach (overlay_screen's choice), at `spot` (overlay::spotOf),
// the enemies as red dots when `withFoes`. Nothing while the character is nowhere on a map. The render thread.
void drawMinimap(PwCanvas* canvas, double zoom, int spot, bool withFoes);

} // namespace mappage
