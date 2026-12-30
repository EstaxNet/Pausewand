// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "map_page.hpp"

#include "clock.hpp"
#include "core/i18n.hpp"
#include "core/scripts.hpp"
#include "core/utf8_text.hpp"
#include "overlay_icons.hpp"
#include "overlay_rules.hpp"
#include "stored.hpp"
#include "module.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace mappage {
namespace {

constexpr float kPanStep = 0.15f;                    // of the shown width, per arrow press
constexpr double kZoomStep = 1.25;                   // per + or - press, or wheel notch
constexpr double kLeastZoom = 0.04, kMostZoom = 2.0; // screen pixels per first-level pixel
constexpr double kFirstZoom = 0.25;
constexpr std::uint32_t kLand = 0xFF2A2A2A; // under the tiles not drawn yet
constexpr std::uint32_t kPlayerColour = 0xFF3CC8FF, kPlaceColour = 0xFF7FD8F0, kOutline = 0xFF000000;
constexpr float kPlayerRadius = 7, kPlaceRadius = 3.5f, kOutlineWidth = 2;
constexpr float kPickRadius = 16; // a click this near a place (menu pixels) picks it, the pointer this near shows it
constexpr float kNameSize = 18, kNameGap = 10; // a place's name over it, when pointed at or picked
constexpr float kPickedRing = 8;               // the picked place's ring
constexpr std::uint32_t kPickedColour = 0xFFFFFFFF;
constexpr std::uint32_t kRegionColour = 0xFF9FD7E8; // a region's name (cards, search, chip): a pale gold
constexpr std::uint32_t kIconShade = 0xE0141414; // under an icon or a picture, a disc: dark, so that it reads on the light map
constexpr float kDragSlop = 4; // the pointer moved this far (menu pixels) with the button down: a drag, not a click

// A layer's view: the render thread's.
struct View {
    Point centre;
    double zoom = kFirstZoom;
    bool centred = false;        // on the character, once it was known
    std::optional<Place> picked; // the place clicked once: clicked again, the character goes there
};

using xm::modules::g_host;
Source g_source;
// Set once add() has g_source, which is never written again: an overlay's thread (goal) reads it only then.
std::atomic<bool> g_sourceSet{false};
std::vector<View> g_views;  // by layer
std::size_t g_layer = 0;     // the layer shown
using xm::modules::nowMs;

std::atomic<long long> g_drawnAt{0}; // the page's last draw, in steady milliseconds (shownNow: any thread)
float g_shownWidth = 0;      // the canvas's width at its last draw: an arrow moves by a share of it
bool g_findPlayer = true;    // opened, not on the character's layer yet (its layer not known yet)
auto g_lastDraw = std::chrono::steady_clock::time_point{}; // a pause in drawing is the page opened again
Snapshot g_last;             // the last frame's, for the keys
std::vector<bool> g_hidden;  // by kind: hidden by the player (the legend), for the session

// The left button pressed on the canvas: where, where the pointer was at the last frame (-1 outside the canvas), and
// whether it moved past kDragSlop (the map follows it; let go, it is no click).
struct Press {
    float x, y, lastX, lastY;
    bool dragged = false;
};
std::optional<Press> g_press;

// Canvas coordinates of a layer's first-level pixels. `cx`, `cy` are where the view's centre lands on the canvas (the
// Map tab: the canvas middle; the minimap: its frame's middle), `clip*` the rectangle tiles are cut to (the Map tab:
// the whole canvas; the minimap: its frame).
struct Screen {
    float width, height;
    const View& view;
    float cx, cy;
    float clipL, clipT, clipR, clipB;
    float x(double u) const { return cx + static_cast<float>((u - view.centre.u) * view.zoom); }
    float y(double v) const { return cy - static_cast<float>((v - view.centre.v) * view.zoom); } // v up
};

// drawImage with its destination cut to [l,t,r,b] and its texture coordinates cut to match. True when nothing is
// missing (fully outside counts as nothing to draw, not a miss). The overlay has no clip, so tiles are cut by hand.
bool drawImageClamped(PwCanvas* canvas, void* picture, float x0, float y0, float x1, float y1, float l, float t, float r, float b)
{
    const float cx0 = std::max(x0, l), cy0 = std::max(y0, t), cx1 = std::min(x1, r), cy1 = std::min(y1, b);
    if (cx1 <= cx0 || cy1 <= cy0 || x1 <= x0 || y1 <= y0)
        return true; // outside the frame, or a zero-size tile: nothing to draw
    const float u0 = (cx0 - x0) / (x1 - x0), u1 = (cx1 - x0) / (x1 - x0);
    const float v0 = (cy0 - y0) / (y1 - y0), v1 = (cy1 - y0) / (y1 - y0);
    return g_host->drawImage(canvas, picture, cx0, cy0, cx1, cy1, u0, v0, u1, v1, 0xFFFFFFFF);
}

// A kind's entry; null for a place of none (no kinds, or a kind gone).
const Kind* kindAt(std::size_t kind)
{
    return kind < g_source.kinds.size() ? &g_source.kinds[kind] : nullptr;
}

bool isTravel(std::size_t kind)
{
    const Kind* const known = kindAt(kind);
    return known && known->travel;
}

std::uint32_t kindColour(std::size_t kind)
{
    const Kind* const known = kindAt(kind);
    return known ? known->colour : kPlaceColour;
}

std::string labelOf(const Kind& kind)
{
    return xm::tr(kind.label.c_str());
}

// A line outlined dark, twice as wide, readable over any ground.
void drawOutlinedLine(PwCanvas* canvas, float x0, float y0, float x1, float y1, std::uint32_t colour, float width)
{
    g_host->drawLine(canvas, x0, y0, x1, y1, kOutline, 2 * width);
    g_host->drawLine(canvas, x0, y0, x1, y1, colour, width);
}

// A dot ringed dark, the same.
void drawRingedDot(PwCanvas* canvas, float x, float y, float radius, std::uint32_t colour, float scale)
{
    g_host->drawCircle(canvas, x, y, (radius + kOutlineWidth) * scale, kOutline, 0);
    g_host->drawCircle(canvas, x, y, radius * scale, colour, 0);
}

// The finest level the zoom needs: the coarsest one still at least one tile pixel per screen pixel.
std::size_t levelFor(const Layer& layer, double zoom)
{
    std::size_t level = 0;
    for (std::size_t k = 0; k < layer.levels.size(); ++k)
        if (layer.levels[k].scale >= zoom)
            level = k;
    return level;
}

// The tiles of a level the view shows; false while one is still being read.
bool drawLevel(PwCanvas* canvas, std::size_t index, const Screen& screen, std::size_t level)
{
    const Layer& layer = g_source.layers[index];
    const Level& at = layer.levels[level];
    const View& view = screen.view;
    // The level's pixels and the first level's: level = scale × first + (du, dv).
    const auto firstU = [&](double levelU) { return (levelU - at.du) / at.scale; };
    const auto firstV = [&](double levelV) { return (levelV - at.dv) / at.scale; };
    const double halfWidth = screen.width / 2 / view.zoom, halfHeight = screen.height / 2 / view.zoom;
    const double left = (view.centre.u - halfWidth) * at.scale + at.du, right = (view.centre.u + halfWidth) * at.scale + at.du;
    const double bottom = (view.centre.v - halfHeight) * at.scale + at.dv, top = (view.centre.v + halfHeight) * at.scale + at.dv;
    const double w = layer.tileWidth, h = layer.tileHeight;
    bool whole = true;
    for (int y = std::max(0, static_cast<int>(std::floor(bottom / h))); y <= static_cast<int>(std::floor(top / h)); ++y)
        for (int x = std::max(0, static_cast<int>(std::floor(left / w))); x <= static_cast<int>(std::floor(right / w)); ++x) {
            bool pending = false;
            void* picture = g_source.tile(index, level, x, y, pending);
            const float x0 = screen.x(firstU(x * w)), x1 = screen.x(firstU((x + 1) * w));
            const float y0 = screen.y(firstV((y + 1) * h)), y1 = screen.y(firstV(y * h));
            if (pending || (picture && !drawImageClamped(canvas, picture, x0, y0, x1, y1, screen.clipL, screen.clipT, screen.clipR, screen.clipB)))
                whole = false;
        }
    return whole;
}

// The tiles the zoom needs, over the coarsest ones while they are read; false while one still is.
bool drawTiles(PwCanvas* canvas, std::size_t index, const Screen& screen)
{
    const Layer& layer = g_source.layers[index];
    const std::size_t level = levelFor(layer, screen.view.zoom), coarsest = layer.levels.size() - 1;
    if (level != coarsest)
        drawLevel(canvas, index, screen, coarsest);
    return drawLevel(canvas, index, screen, level);
}

// --- Minimap (SDK overlay) ---------------------------------------------------------------------------------------
// The game's own map in a screen corner, centred on the character, drawn each frame the menu is closed. It reuses the
// Map tab's tiles and snapshot through g_source. The overlay has no clip, so each tile is cut to the minimap's frame
// by hand (drawImageClamped). The render thread only; g_source is read-only once g_sourceSet.
constexpr float kMiniMargin = 28;                  // from the screen's edges
constexpr std::uint32_t kMiniBack = 0xC0101010;    // under the tiles, before they are read
constexpr std::uint32_t kMiniBorder = 0xE0000000;  // the frame's edge
constexpr float kMiniBorderWidth = 2;
constexpr double kMiniMetres = 200;               // the ground across the minimap at its usual zoom (×1)
constexpr float kMiniInset = 10;                   // a dot this near the edge is left out: the largest icon (a travel point's ring) stays inside
constexpr float kMiniPlaceScale = 0.6f;            // place dots on the minimap: smaller than the Map tab's
constexpr long long kMiniPlacesRefreshMs = 250;    // places barely move: copy them for the minimap a few times a second, not each frame
constexpr std::uint32_t kMiniEnemy = 0xFF2A2AE0;   // ABGR red: hostile blips on the minimap
constexpr float kMiniEnemyRadius = 3.5f;           // under the player dot (kPlayerRadius * kMiniPlayerScale = 4.2), apart from it by colour
constexpr float kMiniPlayerScale = 0.6f;           // the player dot on the minimap: smaller than the Map tab's, still the largest marker

// While the map is read: the menu's own loading view over it.
void drawLoading(PwCanvas* canvas)
{
    if (PW_HAS(g_host, drawLoading))
        g_host->drawLoading(canvas, xm::tr("Loading the map"));
}

// Whether two places are the same one (the pick kept across readings: compared by where they are).
bool samePlace(const Place& a, const Place& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

// A click on `clicked` (null: elsewhere): picked, or, already picked, the character sent there when both stand on the
// layer's own map (`reachable`); a click elsewhere drops the pick.
void pick(View& view, const Place* clicked, bool reachable)
{
    if (!clicked) {
        view.picked.reset();
        return;
    }
    const bool possible = reachable && clicked->direct; // a move is in the map's own frame: from or to a dungeon it would be wrong
    if (!(view.picked && samePlace(*view.picked, *clicked))) {
        view.picked = *clicked;
        if (possible)
            g_host->notify(xm::tr("Click it again to teleport there"));
        return;
    }
    view.picked.reset();
    if (!possible) {
        g_host->notify(xm::tr(g_source.unreachable.c_str()));
        return;
    }
    g_source.go(g_layer, *clicked);
}

// A place's ring and its name over it.
void drawNamed(PwCanvas* canvas, const Screen& screen, const Place& place, float scale)
{
    const float x = screen.x(place.at.u), y = screen.y(place.at.v);
    g_host->drawCircle(canvas, x, y, kPickedRing * scale, kPickedColour, kOutlineWidth * scale);
    // On a dark plate, the map's light parchment would wash white letters out. Its width guessed from the characters
    // (no measuring in the SDK): a letter about 0.55 of the size, its UTF-8 continuation bytes not counted.
    constexpr float kCharWidth = 0.55f, kPad = 6;
    constexpr std::uint32_t kPlate = 0xE0141414;
    const auto letters = std::ranges::count_if(place.name, xm::startsCharacter);
    const float half = (static_cast<float>(letters) * kNameSize * kCharWidth / 2 + kPad) * scale;
    const float top = y - (kNameGap + kNameSize + kPad) * scale, bottom = y - (kNameGap - kPad / 2) * scale;
    g_host->drawRect(canvas, x - half, top, x + half, bottom, kPlate, 4 * scale, 0);
    g_host->drawText(canvas, x, y - (kNameGap + kNameSize) * scale, place.name.c_str(), kPickedColour, kNameSize * scale, 1);
}

void drawPlace(PwCanvas* canvas, float x, float y, std::size_t kind, std::uint32_t colour, float scale); // below

// ---- The route: places right-clicked, gone to in order; the overlay guides to the first (Source::guide), taken off
// once reached. Kept in the player's store, per game.

struct Stop {
    std::size_t layer = 0;
    Place place;
};
std::mutex g_routeLock;
std::vector<Stop> g_route;     // under g_routeLock: the render thread marks, the overlay's thread takes off
std::uint64_t g_routeEdit = 0; // under g_routeLock: counted at each change
// A stop a line, its fields between tabs: layer, x, y, z, u, v (the numbers), direct, its kind's label, picture, name.
const char* const kRouteFile = "map-route.txt";
constexpr std::size_t kRouteNumbers = 6, kRouteFields = 10;
constexpr float kPinRise = 18, kPinRadius = 9, kPinText = 12; // a stop's pin: its numbered disc this high over the place

// What a kept route calls that layer (Layer::number).
std::size_t layerNumber(std::size_t layer)
{
    return g_source.layers[layer].number.value_or(layer);
}

// Under g_routeLock.
void saveRoute()
{
    std::string text;
    for (const Stop& stop : g_route) {
        const Place& p = stop.place;
        const Kind* const known = kindAt(p.kind);
        const std::string kind = known ? known->label : "";
        text += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", layerNumber(stop.layer), p.x, p.y, p.z, p.at.u, p.at.v, p.direct ? 1 : 0, kind, p.picture,
                            oneLine(p.name));
    }
    g_host->fileWrite(kRouteFile, text.data(), text.size());
}

// A kept line's stop; none when it is no stop of a layer the page has.
std::optional<Stop> stopOf(const std::vector<std::string>& fields)
{
    if (fields.size() != kRouteFields)
        return std::nullopt;
    double numbers[kRouteNumbers] = {};
    for (std::size_t i = 0; i < kRouteNumbers; ++i)
        if (std::from_chars(fields[i].data(), fields[i].data() + fields[i].size(), numbers[i]).ec != std::errc{})
            return std::nullopt;
    std::size_t layer = 0;
    while (layer < g_source.layers.size() && static_cast<double>(layerNumber(layer)) != numbers[0])
        ++layer;
    if (layer == g_source.layers.size()) // "nan" is read as a number: refused too
        return std::nullopt;
    Stop stop{layer, {}};
    Place& p = stop.place;
    p.x = numbers[1], p.y = numbers[2], p.z = numbers[3], p.at = {numbers[4], numbers[5]};
    p.direct = fields[6] == "1";
    p.kind = static_cast<std::size_t>(std::ranges::find(g_source.kinds, fields[7], &Kind::label) - g_source.kinds.begin()); // none: past the kinds
    p.picture = fields[8], p.name = fields[9];
    return stop;
}

void loadRoute()
{
    const auto lines = xm::modules::storedLines(g_host, kRouteFile);
    const std::lock_guard lock(g_routeLock);
    for (const std::string& line : lines)
        if (auto stop = stopOf(xm::partsOf(line, '\t')))
            g_route.push_back(std::move(*stop));
}

// Its place in the route (from 0), none when it is no stop. Under g_routeLock.
std::optional<std::size_t> stopIndex(std::size_t layer, const Place& place)
{
    for (std::size_t i = 0; i < g_route.size(); ++i)
        if (g_route[i].layer == layer && samePlace(g_route[i].place, place))
            return i;
    return std::nullopt;
}

// The stops' points and names as the places have them now: kept otherwise as they were picked, on a map drawn differently
// since (an update) and in that time's language. Several places at one spot (a chest's two treasures): nothing says which was
// picked, its name stays. Under g_routeLock.
void refreshStops(const std::vector<std::vector<Place>>& places)
{
    for (Stop& stop : g_route) {
        if (stop.layer >= places.size())
            continue;
        const auto isIt = [&](const Place& place) { return samePlace(place, stop.place); };
        const auto end = places[stop.layer].end(), same = std::ranges::find_if(places[stop.layer], isIt);
        if (same == end)
            continue;
        stop.place.at = same->at;
        if (std::find_if(std::next(same), end, isIt) == end)
            stop.place.name = same->name;
    }
}

// Under g_routeLock, after each change.
void routeChanged()
{
    ++g_routeEdit;
    saveRoute();
}

// A stop taken off the route; false when the place is none. Under g_routeLock.
bool removeStop(std::size_t layer, const Place& place)
{
    const auto index = stopIndex(layer, place);
    if (!index)
        return false;
    g_route.erase(g_route.begin() + static_cast<std::ptrdiff_t>(*index));
    routeChanged();
    return true;
}

// A stop of the route taken off, else the place added at its end.
void toggleStop(std::size_t layer, const Place& place)
{
    const std::lock_guard lock(g_routeLock);
    if (removeStop(layer, place))
        return;
    g_route.push_back({layer, place});
    routeChanged();
}

void clearRoute()
{
    const std::lock_guard lock(g_routeLock);
    g_route.clear();
    routeChanged();
}

std::vector<Stop> routeNow()
{
    const std::lock_guard lock(g_routeLock);
    return g_route;
}

// A pin of the layer shown: which stop (its number, its place), where its disc is drawn.
struct Pin {
    std::size_t stop;
    float x, y;
    Place place;
};

// The route on the layer shown: a line from the character (to the first stop) through the stops, each a numbered pin
// over its place. On a layer shown only there (a dungeon's plan), a stop not among its `places` is another one's: left
// out. Its pins, for the right clicks.
std::vector<Pin> drawRoute(PwCanvas* canvas, const Screen& screen, const std::optional<Point>& player, std::size_t layer,
                           const std::vector<Place>& places, float scale)
{
    const std::vector<Stop> route = routeNow();
    const bool onlyThere = g_source.layers[layer].onlyThere;
    std::vector<Pin> pins;
    std::optional<std::pair<float, float>> previous;
    if (player)
        previous = std::pair(screen.x(player->u), screen.y(player->v));
    for (std::size_t i = 0; i < route.size(); ++i) {
        const auto here = [&](const Place& place) { return samePlace(place, route[i].place); };
        if (route[i].layer != layer || (onlyThere && std::ranges::none_of(places, here))) { // elsewhere: no line through it
            previous.reset();
            continue;
        }
        const float x = screen.x(route[i].place.at.u), y = screen.y(route[i].place.at.v);
        if (previous)
            drawOutlinedLine(canvas, previous->first, previous->second, x, y, kRouteColour, 2.5f * scale);
        previous = std::pair(x, y);
        pins.push_back({i, x, y - kPinRise * scale, route[i].place});
    }
    for (const Pin& pin : pins) {
        drawOutlinedLine(canvas, pin.x, pin.y + kPinRise * scale, pin.x, pin.y, kRouteColour, 2 * scale);
        drawRingedDot(canvas, pin.x, pin.y, kPinRadius, kRouteColour, scale);
        g_host->drawText(canvas, pin.x, pin.y - kPinText * scale / 2, std::to_string(pin.stop + 1).c_str(), kPickedColour, kPinText * scale, 1);
    }
    return pins;
}

// The pin under (x, y); none when none.
const Pin* pinAt(const std::vector<Pin>& pins, float x, float y, float scale)
{
    for (const Pin& pin : pins)
        if (std::hypot(pin.x - x, pin.y - y) <= (kPinRadius + kOutlineWidth) * scale)
            return &pin;
    return nullptr;
}

// A right click: on a pin, its stop taken off (found by its place: the overlay's thread may have taken one off since);
// on a place alone, added to the route or taken off.
void rightClick(const std::vector<Pin>& pins, const Place* place, float x, float y, float scale)
{
    if (const Pin* pin = pinAt(pins, x, y, scale)) {
        const std::lock_guard lock(g_routeLock);
        removeStop(g_layer, pin->place);
    } else if (place) {
        toggleStop(g_layer, *place);
    }
}

// ---- The filters: a button at the canvas's top right, and its panel below it: quick choices (all, none, travel
// only), then the kinds by family, each family folded or not and checked as a whole, each kind checked on its own. What
// is hidden is kept in the player's store, per game.

constexpr float kFilterMargin = 14, kFilterText = 16, kFilterRow = 26, kPanelWidth = 300, kButtonWidth = 190;
constexpr std::uint32_t kPanelBack = 0xEC141414, kButtonBack = 0xE0202020, kDimText = 0xFF8A8A8A, kAccent = 0xFF7FD8F0;
const char* const kFiltersFile = "map-filters.txt"; // a hidden kind's label a line

struct Hit {
    float x0, y0, x1, y1;
    std::function<void()> act;
};
bool g_panelOpen = false;
bool g_spoilerFree = false;        // only what the player uncovered (Source::uncovers)
const char* const kSpoilerLine = "#spoiler-free"; // in the filters' file
std::set<std::string> g_folded;   // the families folded
std::vector<Hit> g_hits;          // the last frame's buttons and lines
float g_panelLeft = 0, g_panelBottom = 0; // the last frame's panel (or button) area: the map's clicks and wheel not there

std::string familyOf(std::size_t kind)
{
    const Kind& k = g_source.kinds[kind];
    return !k.family.empty() ? k.family : k.travel ? "Travel" : "Things to find";
}

void saveFilters()
{
    std::string text;
    for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
        if (g_hidden[i])
            text += g_source.kinds[i].label + "\n";
    if (g_spoilerFree)
        text += std::string(kSpoilerLine) + "\n";
    g_host->fileWrite(kFiltersFile, text.data(), text.size());
}

void loadFilters()
{
    for (const std::string& label : xm::modules::storedLines(g_host, kFiltersFile)) {
        g_spoilerFree = g_spoilerFree || label == kSpoilerLine;
        for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
            if (g_source.kinds[i].label == label)
                g_hidden[i] = true;
    }
}

void setHidden(const std::function<bool(std::size_t)>& hidden)
{
    for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
        g_hidden[i] = hidden(i);
    saveFilters();
}

// A box with its centre-left text; `on` none: no box.
void drawCheck(PwCanvas* canvas, float x, float middle, int state, float scale) // state: 0 off, 1 partly, 2 on
{
    const float half = 7 * scale;
    g_host->drawRect(canvas, x, middle - half, x + 2 * half, middle + half, kPickedColour, 2 * scale, 1.5f * scale);
    if (state == 2)
        g_host->drawRect(canvas, x + 3 * scale, middle - half + 3 * scale, x + 2 * half - 3 * scale, middle + half - 3 * scale, kAccent, 1 * scale, 0);
    else if (state == 1)
        g_host->drawRect(canvas, x + 3 * scale, middle - 1.5f * scale, x + 2 * half - 3 * scale, middle + 1.5f * scale, kAccent, 0, 0);
}

// A chevron pointing down (open) or right (folded), drawn: the menu's font has no triangles.
void drawChevron(PwCanvas* canvas, float x, float middle, bool open, float scale)
{
    const float a = 4 * scale, t = 1.8f * scale;
    if (open) {
        g_host->drawLine(canvas, x - a, middle - a / 2, x, middle + a / 2, kPickedColour, t);
        g_host->drawLine(canvas, x, middle + a / 2, x + a, middle - a / 2, kPickedColour, t);
    } else {
        g_host->drawLine(canvas, x - a / 2, middle - a, x + a / 2, middle, kPickedColour, t);
        g_host->drawLine(canvas, x + a / 2, middle, x - a / 2, middle + a, kPickedColour, t);
    }
}

// The layer's places by kind: all of them, and those taken.
struct Counts {
    std::vector<std::size_t> all, taken;

    explicit Counts(const std::vector<Place>& places) : all(g_source.kinds.size(), 0), taken(g_source.kinds.size(), 0)
    {
        for (const Place& place : places)
            if (place.kind < all.size())
                ++all[place.kind], taken[place.kind] += place.taken;
    }
    // The kinds listed: those with places on the layer (counted shown or hidden alike).
    bool listed(std::size_t kind) const { return all[kind] > 0; }
    bool listedIn(std::size_t kind, const std::string& family) const { return listed(kind) && familyOf(kind) == family; }
    // The kinds hidden, among those listed: an absent one's hiding is not news.
    std::size_t hidden() const
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < all.size(); ++i)
            count += listed(i) && g_hidden[i];
        return count;
    }
    // The families of the kinds listed, in the kinds' order.
    std::vector<std::string> families() const
    {
        std::vector<std::string> found;
        for (std::size_t i = 0; i < all.size(); ++i)
            if (listed(i) && !std::ranges::contains(found, familyOf(i)))
                found.push_back(familyOf(i));
        return found;
    }
};

// A line of the filters: its name and its count, "taken/all" for kinds that say it.
std::string countedLine(const std::string& name, std::size_t all, std::size_t taken, bool progress)
{
    return progress ? std::format("{}  ({}/{})", name, taken, all) : std::format("{}  ({})", name, all);
}

// The open panel's lines: between `left` and `right`, `row` high, from `y` (moved down by each) to `bottom`.
struct Panel {
    float left, right, y, bottom, row, text, scale;

    float middle() const { return y + row / 2; }
    bool room() const { return y + row <= bottom; }
    // The line's text, `indent` menu pixels in.
    void say(PwCanvas* canvas, float indent, const std::string& what, std::uint32_t colour = kPickedColour) const
    {
        g_host->drawText(canvas, left + indent * scale, middle() - text / 2, what.c_str(), colour, text, 0);
    }
    // The line, from `indent` on, a button.
    void button(float indent, std::function<void()> act) const { g_hits.push_back({left + indent * scale, y, right, y + row, std::move(act)}); }
};

// All, none, travel only: three buttons on a line.
void drawQuickChoices(PwCanvas* canvas, Panel& panel)
{
    const auto& [left, right, y, bottom, row, text, scale] = panel;
    const std::pair<const char*, std::function<void()>> quick[] = {
        {"All", [] { setHidden([](std::size_t) { return false; }); }},
        {"None", [] { setHidden([](std::size_t) { return true; }); }},
        {"Travel only", [] { setHidden([](std::size_t i) { return !g_source.kinds[i].travel; }); }}};
    const float width = (right - left - 16 * scale) / 3;
    for (std::size_t k = 0; k < std::size(quick); ++k) {
        const float x0 = left + 8 * scale + width * static_cast<float>(k), x1 = x0 + width - 6 * scale;
        g_host->drawRect(canvas, x0, y, x1, y + row - 4 * scale, kButtonBack, 5 * scale, 0);
        g_host->drawText(canvas, (x0 + x1) / 2, y + (row - 4 * scale - text) / 2, xm::tr(quick[k].first), kPickedColour, text, 1);
        g_hits.push_back({x0, y, x1, y + row - 4 * scale, quick[k].second});
    }
    panel.y += row + 4 * scale;
}

// The spoilers: what the player's map does not show yet, hidden or not.
void drawSpoilerLine(PwCanvas* canvas, Panel& panel)
{
    drawCheck(canvas, panel.left + 12 * panel.scale, panel.middle(), g_spoilerFree ? 2 : 0, panel.scale);
    panel.say(canvas, 36, xm::tr("Hide what is not uncovered yet"));
    panel.button(0, [] {
        g_spoilerFree = !g_spoilerFree;
        saveFilters();
    });
    panel.y += panel.row;
}

// A family's line: its chevron folds it, the rest hides or shows its kinds as a whole.
void drawFamily(PwCanvas* canvas, Panel& panel, const std::string& family, const Counts& counts)
{
    const float scale = panel.scale;
    std::size_t shownKinds = 0, total = 0, inFamily = 0, taken = 0;
    bool progress = true; // every kind of it says what is taken
    for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
        if (counts.listedIn(i, family))
            ++inFamily, shownKinds += !g_hidden[i], total += counts.all[i], taken += counts.taken[i], progress = progress && g_source.kinds[i].progress;
    drawChevron(canvas, panel.left + 14 * scale, panel.middle(), !g_folded.contains(family), scale);
    g_hits.push_back({panel.left, panel.y, panel.left + 26 * scale, panel.y + panel.row, [family] {
                          if (!g_folded.erase(family))
                              g_folded.insert(family);
                      }});
    drawCheck(canvas, panel.left + 30 * scale, panel.middle(), shownKinds == 0 ? 0 : shownKinds == inFamily ? 2 : 1, scale);
    panel.say(canvas, 54, countedLine(xm::tr(family.c_str()), total, taken, progress));
    panel.button(26, [family, shownKinds] {
        for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
            if (familyOf(i) == family)
                g_hidden[i] = shownKinds > 0; // some shown: all hidden; none: all shown
        saveFilters();
    });
    panel.y += panel.row;
}

void drawKind(PwCanvas* canvas, Panel& panel, std::size_t i, const Counts& counts)
{
    const Kind& kind = g_source.kinds[i];
    const float scale = panel.scale;
    drawCheck(canvas, panel.left + 44 * scale, panel.middle(), g_hidden[i] ? 0 : 2, scale);
    drawPlace(canvas, panel.left + 76 * scale, panel.middle(), i, kind.colour, scale * 0.85f);
    panel.say(canvas, 92, countedLine(labelOf(kind), counts.all[i], counts.taken[i], kind.progress), g_hidden[i] ? kDimText : kPickedColour);
    panel.button(30, [i] {
        g_hidden[i] = !g_hidden[i];
        saveFilters();
    });
    panel.y += panel.row;
}

void drawFilters(PwCanvas* canvas, float width, float height, float scale, const std::vector<Place>& places)
{
    g_hits.clear();
    g_panelLeft = width, g_panelBottom = 0;
    if (g_source.kinds.empty())
        return;
    const Counts counts(places);
    // The button.
    const float right = width - kFilterMargin * scale, top = kFilterMargin * scale, row = kFilterRow * scale, text = kFilterText * scale;
    const float buttonLeft = right - kButtonWidth * scale;
    const std::size_t hidden = counts.hidden();
    const std::string label = hidden ? xm::trf("Filters ({} hidden)", hidden) : std::string(xm::tr("Filters"));
    g_host->drawRect(canvas, buttonLeft, top, right, top + row, kButtonBack, 6 * scale, 0);
    g_host->drawText(canvas, (buttonLeft + right) / 2 - 8 * scale, top + (row - text) / 2, label.c_str(), hidden ? kAccent : kPickedColour, text, 1);
    drawChevron(canvas, right - 16 * scale, top + row / 2, g_panelOpen, scale);
    g_hits.push_back({buttonLeft, top, right, top + row, [] { g_panelOpen = !g_panelOpen; }});
    g_panelLeft = buttonLeft, g_panelBottom = top + row;
    if (!g_panelOpen)
        return;
    // The panel, as tall as its lines: the quick choices, the spoilers', the families and their kinds unfolded.
    const std::vector<std::string> families = counts.families();
    std::size_t lines = 1 + families.size() + (g_source.uncovers ? 1 : 0);
    for (const std::string& family : families)
        if (!g_folded.contains(family))
            for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
                lines += counts.listedIn(i, family);
    const float panelTop = top + row + 6 * scale, firstLine = panelTop + 8 * scale;
    Panel panel{right - kPanelWidth * scale, right, firstLine,
                std::min(height - kFilterMargin * scale, firstLine + row * static_cast<float>(lines) + 8 * scale), row, text, scale};
    g_host->drawRect(canvas, panel.left, panelTop, right, panel.bottom, kPanelBack, 8 * scale, 0);
    g_panelLeft = panel.left, g_panelBottom = panel.bottom;
    drawQuickChoices(canvas, panel);
    if (g_source.uncovers)
        drawSpoilerLine(canvas, panel);
    for (const std::string& family : families) {
        if (!panel.room())
            break;
        drawFamily(canvas, panel, family, counts);
        for (std::size_t i = 0; i < g_source.kinds.size() && !g_folded.contains(family) && panel.room(); ++i)
            if (counts.listedIn(i, family))
                drawKind(canvas, panel, i, counts);
    }
}

// Whether (x, y) is on the filters (the button, the open panel): the map does not take it.
bool onFilters(float x, float y)
{
    return x >= g_panelLeft && y <= g_panelBottom && x >= 0;
}

// The last frame's button or line under (x, y) (the filters', the search's list, the chips); null when none.
const Hit* hitAt(float x, float y)
{
    for (const Hit& hit : g_hits)
        if (x >= hit.x0 && x <= hit.x1 && y >= hit.y0 && y <= hit.y1)
            return &hit;
    return nullptr;
}

// The button or line under (x, y), done; false when none.
bool clickFilters(float x, float y)
{
    if (const Hit* hit = hitAt(x, y)) {
        const auto act = hit->act; // the act may rebuild nothing, but keep it alive
        act();
        return true;
    }
    return onFilters(x, y); // the panel's background: taken, nothing done
}

// Whether (x, y) is on the filters or a button or line: the map under it takes neither the wheel, a pointing nor a
// right click.
bool onButtons(float x, float y)
{
    return onFilters(x, y) || hitAt(x, y);
}

// The places shown: those of kinds the legend does not hide (pointers into `places`, not copies: thousands each frame).
std::vector<const Place*> shownPlaces(const std::vector<Place>& places)
{
    std::vector<const Place*> shown;
    for (const Place& place : places)
        if (!place.taken && (g_source.kinds.empty() || place.kind >= g_hidden.size() || !g_hidden[place.kind]) && (!g_spoilerFree || place.uncovered))
            shown.push_back(&place);
    return shown;
}

// A place's dot: a travel point's larger and outlined, apart from the things to pick up.
void drawPlace(PwCanvas* canvas, float x, float y, std::size_t kind, std::uint32_t colour, float scale)
{
    constexpr float kTravelGrowth = 1.7f, kIconRadius = 8, kTravelIconRadius = 11;
    const Kind* const known = kindAt(kind);
    const bool travel = isTravel(kind);
    if (known && !known->icon.empty()) {
        icons::draw(*g_host, canvas, known->icon, x, y, (travel ? kTravelIconRadius : kIconRadius) * scale, colour, kIconShade, scale);
        if (travel) // a travel point's ring in its colour: apart from the things to pick up at a glance
            g_host->drawCircle(canvas, x, y, kTravelIconRadius * 1.15f * scale, colour, 1.5f * scale);
    } else if (travel) {
        drawRingedDot(canvas, x, y, kPlaceRadius * kTravelGrowth, colour, scale);
    } else {
        g_host->drawCircle(canvas, x, y, kPlaceRadius * scale, colour, 0);
    }
}

// What the canvas shows of the places: each travel point, and the others of a kind gathered by the cell of the screen
// they fall in (zoomed out, a crowd of a kind is one icon with its count). Off the canvas: left out.
struct Shown {
    float x = 0, y = 0;            // on the canvas (a group: its places' middle)
    std::size_t kind = 0, count = 1;
    const Place* place = nullptr;  // alone: the place
    Point at;                      // on the map (a group: its places' middle)
};
constexpr float kGroupCell = 44;    // menu pixels: places of a kind this near on screen are one icon
constexpr double kMixedBelow = 0.9; // zoomed out further: the things of every kind gathered together (travel points apart)
constexpr std::size_t kMixed = static_cast<std::size_t>(-1); // a gathering of several kinds' places

std::vector<Shown> gathered(const Screen& screen, const std::vector<const Place*>& places, float scale)
{
    std::vector<Shown> shown;
    std::map<std::tuple<std::size_t, long, long>, std::size_t> groups; // by kind and cell: its index in `shown`
    const float cell = kGroupCell * scale, margin = cell;
    for (const Place* each : places) {
        const Place& place = *each;
        const float x = screen.x(place.at.u), y = screen.y(place.at.v);
        if (x < -margin || y < -margin || x > screen.width + margin || y > screen.height + margin)
            continue;
        if (isTravel(place.kind) || screen.view.zoom >= kMostZoom) { // zoomed in fully, nothing gathered: a group clicked there must part
            shown.push_back({x, y, place.kind, 1, &place, place.at});
            continue;
        }
        const std::size_t kind = screen.view.zoom < kMixedBelow ? kMixed : place.kind;
        const auto key = std::tuple(kind, static_cast<long>(std::floor(x / cell)), static_cast<long>(std::floor(y / cell)));
        const auto [group, made] = groups.try_emplace(key, shown.size());
        if (made) {
            shown.push_back({x, y, place.kind, 1, &place, place.at}); // its kind until another joins it
            continue;
        }
        Shown& into = shown[group->second]; // the middle kept as a running mean
        if (into.kind != place.kind)
            into.kind = kMixed; // a mixed gathering of one kind alone keeps that kind
        const float n = static_cast<float>(++into.count);
        into.x += (x - into.x) / n, into.y += (y - into.y) / n;
        into.at.u += (place.at.u - into.at.u) / n, into.at.v += (place.at.v - into.at.v) / n;
        into.place = nullptr;
    }
    return shown;
}

// Zoomed in this far, a place alone shows its own picture (an item's), on its kind's ring.
constexpr double kPicturesFrom = 1.2;

void* pictureOf(const Place& place)
{
    return g_source.picture && !place.picture.empty() ? g_source.picture(place.picture) : nullptr;
}

// Its picture in a disc of radius `r`, ringed with its kind's colour; false when it has none yet.
bool drawPicture(PwCanvas* canvas, const Place& place, float x, float y, float r, float scale)
{
    void* picture = pictureOf(place);
    if (!picture)
        return false;
    const std::uint32_t colour = kindColour(place.kind);
    g_host->drawCircle(canvas, x, y, r * 1.08f, kIconShade, 0);
    g_host->drawImage(canvas, picture, x - r, y - r, x + r, y + r, 0, 0, 1, 1, 0xFFFFFFFF);
    g_host->drawCircle(canvas, x, y, r * 1.08f, colour, 2 * scale);
    return true;
}

// The card of a place pointed at, beside it: its picture, its name, its kind, and how to go there.
void drawCard(PwCanvas* canvas, const Screen& screen, const Place& place, bool reachable, float scale)
{
    std::optional<std::size_t> stop;
    {
        const std::lock_guard lock(g_routeLock);
        stop = stopIndex(g_layer, place);
    }
    constexpr float kWidth = 260, kPicture = 44, kTitle = 17, kLine = 14, kPad = 8;
    constexpr std::uint32_t kCard = 0xF0141414, kDim = 0xFFA8A8A8;
    const float x = screen.x(place.at.u), y = screen.y(place.at.v);
    void* picture = pictureOf(place);
    const float lines = place.region.empty() ? 3.0f : 4.0f; // kind, travel, route; the region above them when known
    const float width = kWidth * scale, height = (kPad * 2 + std::max(kPicture, kTitle + kLine * lines + 2 * lines + 2)) * scale;
    float left = x + 18 * scale, top = y - height / 2; // to its right, or its left near the canvas's edge
    if (left + width > screen.width)
        left = x - 18 * scale - width;
    top = std::clamp(top, 0.0f, std::max(0.0f, screen.height - height));
    const std::uint32_t colour = kindColour(place.kind);
    g_host->drawRect(canvas, left, top, left + width, top + height, kCard, 6 * scale, 0);
    g_host->drawRect(canvas, left, top, left + 3 * scale, top + height, colour, 0, 0); // its kind's colour, a side stripe
    float textLeft = left + kPad * scale + 3 * scale;
    if (picture) {
        g_host->drawImage(canvas, picture, textLeft, top + kPad * scale, textLeft + kPicture * scale, top + (kPad + kPicture) * scale, 0, 0, 1, 1,
                          0xFFFFFFFF);
        textLeft += (kPicture + kPad) * scale;
    }
    float line = top + kPad * scale;
    g_host->drawText(canvas, textLeft, line, place.name.c_str(), kPickedColour, kTitle * scale, 0);
    line += (kTitle + 4) * scale;
    if (!place.region.empty()) {
        g_host->drawText(canvas, textLeft, line, place.region.c_str(), kRegionColour, kLine * scale, 0);
        line += (kLine + 2) * scale;
    }
    if (const Kind* const kind = kindAt(place.kind)) {
        g_host->drawText(canvas, textLeft, line, labelOf(*kind).c_str(), 0xFFD8D8D8, kLine * scale, 0); // its colour on the stripe: a dark one would not read here
        line += (kLine + 2) * scale;
    }
    const char* hint = reachable && place.direct ? "Click twice to teleport there" : "Not reachable from here";
    g_host->drawText(canvas, textLeft, line, xm::tr(hint), kDim, kLine * scale, 0);
    line += (kLine + 2) * scale;
    const std::string route = stop ? xm::trf("Route stop {}: right click to remove it", *stop + 1) : std::string(xm::tr("Right click: add to the route"));
    g_host->drawText(canvas, textLeft, line, route.c_str(), stop ? kRouteColour : kDim, kLine * scale, 0);
}

// A group's count over its icon's top right, on a dark badge.
void drawCount(PwCanvas* canvas, const Shown& group, float scale)
{
    constexpr float kBadge = 8, kText = 12;
    const float x = group.x + 9 * scale, y = group.y - 9 * scale;
    g_host->drawCircle(canvas, x, y, kBadge * scale, 0xF0101010, 0);
    g_host->drawText(canvas, x, y - kText * scale / 2, std::to_string(group.count).c_str(), kPickedColour, kText * scale, 1);
}

// The shown icon under (x, y), within `radius`; none when none.
const Shown* shownAt(const std::vector<Shown>& shown, float x, float y, float radius)
{
    const Shown* nearest = nullptr;
    float best = radius;
    for (const Shown& one : shown)
        if (const float distance = std::hypot(one.x - x, one.y - y); distance <= best)
            best = distance, nearest = &one;
    return nearest;
}

// The character's heading by layer: the way it last moved on the map (the games keep their own rotations each its way;
// its motion is the same everywhere), none until it moved.
struct Heading {
    std::optional<Point> from;  // where it was when the heading was last taken
    std::optional<double> angle; // radians on the canvas (0: right, y down)
};
std::vector<Heading> g_headings; // by layer

// The character: a disc, and once it moved, an arrowhead ahead of it the way it went.
void drawPlayer(PwCanvas* canvas, const Screen& screen, const Point& player, std::size_t layer, float scale)
{
    constexpr double kMoved = 2; // first-level pixels: a smaller step is a jitter, not a heading
    if (g_headings.size() <= layer)
        g_headings.resize(layer + 1);
    Heading& heading = g_headings[layer];
    if (!heading.from)
        heading.from = player;
    else if (const double du = player.u - heading.from->u, dv = player.v - heading.from->v; std::hypot(du, dv) >= kMoved) {
        heading.angle = std::atan2(-dv, du); // the page's v goes up, the canvas's y down
        heading.from = player;
    }
    const float x = screen.x(player.u), y = screen.y(player.v);
    drawRingedDot(canvas, x, y, kPlayerRadius, kPlayerColour, scale);
    if (!heading.angle)
        return;
    const auto point = [&](double along, double across) {
        const double c = std::cos(*heading.angle), s = std::sin(*heading.angle);
        return std::pair(x + static_cast<float>((along * c - across * s) * scale), y + static_cast<float>((along * s + across * c) * scale));
    };
    const auto [tipX, tipY] = point(kPlayerRadius + 11, 0);
    for (const double side : {-1.0, 1.0}) { // the arrowhead's two sides
        const auto [baseX, baseY] = point(kPlayerRadius + 1, side * (kPlayerRadius - 1));
        drawOutlinedLine(canvas, baseX, baseY, tipX, tipY, kPlayerColour, 2.5f * scale);
    }
}

// ---- The search: letters typed on the page (canvasText) look for places by name on the layer shown, a list of names
// under a box at the top; Enter or a click goes to the one chosen (its nearest place picked), Backspace erases.

std::string g_search;           // typed so far
std::size_t g_searchChoice = 0; // the line chosen in the list (the arrows move it)
// A name as the search compares it, kept: every place's is asked at every frame while typing.
const std::string& foldedName(const std::string& name)
{
    static std::unordered_map<std::string, std::string> kept;
    const auto [found, made] = kept.try_emplace(name);
    if (made)
        found->second = xm::folded(name);
    return found->second;
}

struct Found {
    std::string name, region;
    std::size_t count = 0;
    Place nearest; // its place nearest the map's middle
};
std::vector<Found> g_found; // the last frame's list, for the keys

// The names of the layer's places shown (shownPlaces: not taken, nor hidden by the filters or the spoiler-free one)
// holding what is typed: those starting with it first, then the others, each by its place nearest `middle`; at most
// `most`.
std::vector<Found> search(const std::vector<const Place*>& shown, const Point& middle, std::size_t most)
{
    const std::string wanted = xm::folded(g_search);
    std::map<std::string, Found> byName;
    for (const Place* each : shown) {
        const Place& place = *each;
        if (place.name.empty() || foldedName(place.name).find(wanted) == std::string::npos)
            continue;
        auto [found, made] = byName.try_emplace(place.name, Found{place.name, place.region, 0, place});
        ++found->second.count;
        const auto far = [&](const Place& p) { return std::hypot(p.at.u - middle.u, p.at.v - middle.v); };
        if (!made && far(place) < far(found->second.nearest))
            found->second.nearest = place, found->second.region = place.region;
    }
    std::vector<Found> found;
    for (auto& [name, each] : byName)
        found.push_back(std::move(each));
    std::ranges::sort(found, [&](const Found& a, const Found& b) {
        const bool aStarts = foldedName(a.name).starts_with(wanted), bStarts = foldedName(b.name).starts_with(wanted);
        if (aStarts != bStarts)
            return aStarts;
        return std::hypot(a.nearest.at.u - middle.u, a.nearest.at.v - middle.v) < std::hypot(b.nearest.at.u - middle.u, b.nearest.at.v - middle.v);
    });
    if (found.size() > most)
        found.resize(most);
    return found;
}

void clearSearch()
{
    g_search.clear();
    g_found.clear();
}

// Goes to a name found: its nearest place in the middle, zoomed in enough for its picture, picked; the search done.
void goToFound(const Found& found)
{
    View& view = g_views[g_layer];
    view.centre = found.nearest.at;
    view.zoom = std::max(view.zoom, kPicturesFrom);
    view.centred = true;
    view.picked = found.nearest;
    clearSearch();
}

// Takes what was typed since the last frame; Backspace and Space come as keys (nav).
void readTyped(PwCanvas* canvas)
{
    constexpr std::size_t kMostTyped = 40;
    if (!PW_HAS(g_host, canvasText))
        return;
    char typed[64] = {};
    const std::size_t size = std::min(g_host->canvasText(canvas, typed, sizeof(typed), g_search.empty() ? 0 : 1), sizeof(typed));
    if (size > 0 && g_search.size() + size <= kMostTyped) {
        g_search.append(typed, size);
        g_searchChoice = 0;
    }
}

// The box at the top middle (what is typed, else how to search), and under it the names found.
void drawSearch(PwCanvas* canvas, float width, float scale, const std::vector<const Place*>& places, const Point& middle)
{
    constexpr float kTop = 14, kWidth = 420, kHeight = 30, kRow = 26, kText = 15;
    constexpr std::size_t kMostFound = 8;
    if (!PW_HAS(g_host, canvasText))
        return;
    const float left = width / 2 - kWidth / 2 * scale, right = width / 2 + kWidth / 2 * scale, top = kTop * scale;
    const bool typing = !g_search.empty();
    g_host->drawRect(canvas, left, top, right, top + kHeight * scale, typing ? kPanelBack : kButtonBack, 6 * scale, 0);
    const std::string shown = typing ? g_search + "_" : std::string(xm::tr("Type a name to search the map"));
    g_host->drawText(canvas, left + 12 * scale, top + (kHeight - kText) / 2 * scale, shown.c_str(), typing ? kPickedColour : kDimText, kText * scale, 0);
    if (!typing) {
        g_found.clear();
        return;
    }
    g_hits.push_back({right - 30 * scale, top, right, top + kHeight * scale, clearSearch});
    g_host->drawText(canvas, right - 15 * scale, top + (kHeight - kText) / 2 * scale, "x", kDimText, kText * scale, 1);
    g_found = search(places, middle, kMostFound);
    g_searchChoice = std::min(g_searchChoice, g_found.empty() ? 0 : g_found.size() - 1);
    float y = top + (kHeight + 4) * scale;
    const float listBottom = y + std::max<float>(1, static_cast<float>(g_found.size())) * kRow * scale + 8 * scale;
    g_host->drawRect(canvas, left, y, right, listBottom, kPanelBack, 6 * scale, 0);
    y += 4 * scale;
    if (g_found.empty())
        g_host->drawText(canvas, left + 12 * scale, y + (kRow - kText) / 2 * scale, xm::tr("No place of that name here"), kDimText, kText * scale, 0);
    for (std::size_t i = 0; i < g_found.size(); ++i, y += kRow * scale) {
        const Found& found = g_found[i];
        if (i == g_searchChoice)
            g_host->drawRect(canvas, left + 4 * scale, y, right - 4 * scale, y + kRow * scale, kButtonBack, 4 * scale, 0);
        drawPlace(canvas, left + 18 * scale, y + kRow / 2 * scale, found.nearest.kind, kindColour(found.nearest.kind), scale * 0.8f);
        const std::string name = found.count > 1 ? std::format("{}  \xC3\x97{}", found.name, found.count) : found.name;
        g_host->drawText(canvas, left + 34 * scale, y + (kRow - kText) / 2 * scale, name.c_str(), kPickedColour, kText * scale, 0);
        if (!found.region.empty())
            g_host->drawText(canvas, right - 12 * scale, y + (kRow - kText) / 2 * scale, found.region.c_str(), kRegionColour, kText * 0.9f * scale, 2);
        g_hits.push_back({left, y, right, y + kRow * scale, [found] { goToFound(found); }});
    }
}

// The keys, a line at the canvas's bottom: what moves, zooms and opens what (Tab only with layers, Space with filters).
void drawKeys(PwCanvas* canvas, float width, float height, float scale)
{
    constexpr float kSize = 14, kPad = 8;
    std::string keys = std::string(xm::tr("Wheel or + -: zoom")) + "     " + xm::tr("Drag or arrows: move") + "     " + xm::tr("Enter: back to me") +
                       "     " + xm::tr("Right click: route stop");
    if (g_source.layers.size() > 1)
        keys += std::string("     ") + xm::tr("Tab: layer");
    if (!g_source.kinds.empty())
        keys += std::string("     ") + xm::tr("Space: filters");
    const float top = height - (kSize + 2 * kPad) * scale;
    g_host->drawRect(canvas, 0, top, width, height, 0xB0141414, 0, 0);
    g_host->drawText(canvas, width / 2, top + kPad * scale, keys.c_str(), 0xFFC8C8C8, kSize * scale, 1);
}

// A layer's name: as the game names it, else its label translated.
std::string layerName(std::size_t index)
{
    const bool named = index < g_last.layerNames.size() && !g_last.layerNames[index].empty();
    return named ? g_last.layerNames[index] : std::string(xm::tr(g_source.layers[index].label.c_str()));
}

bool g_layersOpen = false; // the layer picker's list shown

// The layer picker at the canvas's top left, when there are several: the layer shown, a click opening the list of the
// layers (those shown only while the character is on them, then), the character's marked; one clicked is shown. After
// the other buttons: its list over them, its lines the first taken.
void drawLayerPicker(PwCanvas* canvas, float scale)
{
    constexpr float kMargin = 14, kWidth = 250, kRow = 26, kSize = 15;
    if (g_source.layers.size() < 2)
        return;
    const float left = kMargin * scale, top = kMargin * scale, right = left + kWidth * scale, row = kRow * scale, text = kSize * scale;
    g_host->drawRect(canvas, left, top, right, top + row, kButtonBack, 6 * scale, 0);
    g_host->drawText(canvas, left + 10 * scale, top + (row - text) / 2, layerName(g_layer).c_str(), kPickedColour, text, 0);
    drawChevron(canvas, right - 16 * scale, top + row / 2, g_layersOpen, scale);
    std::vector<Hit> hits{{left, top, right, top + row, [] { g_layersOpen = !g_layersOpen; }}};
    if (g_layersOpen) {
        std::vector<std::size_t> listed;
        for (std::size_t i = 0; i < g_source.layers.size(); ++i)
            if (!g_source.layers[i].onlyThere || g_last.playerLayer == i)
                listed.push_back(i);
        float y = top + row + 4 * scale;
        g_host->drawRect(canvas, left, y, right, y + row * static_cast<float>(listed.size()) + 8 * scale, kPanelBack, 6 * scale, 0);
        y += 4 * scale;
        for (const std::size_t i : listed) {
            if (i == g_layer)
                g_host->drawRect(canvas, left + 4 * scale, y, right - 4 * scale, y + row, kButtonBack, 4 * scale, 0);
            if (g_last.playerLayer == i) // the character is there
                g_host->drawCircle(canvas, left + 14 * scale, y + row / 2, 4 * scale, kPlayerColour, 0);
            g_host->drawText(canvas, left + 26 * scale, y + (row - text) / 2, layerName(i).c_str(), i == g_layer ? kAccent : kPickedColour, text, 0);
            hits.push_back({left, y, right, y + row, [i] {
                                g_layer = i;
                                g_findPlayer = false;
                                g_layersOpen = false;
                            }});
            y += row;
        }
    }
    g_hits.insert(g_hits.begin(), hits.begin(), hits.end());
}

// The chips at the canvas's top left, one under the other.
constexpr float kChipMargin = 14, kChipHeight = 26, kChipGap = 4;

// The top of the next chip at the canvas's top left: under the layer's name when there are several layers.
float chipTop(std::size_t before, float scale)
{
    constexpr float kUnderName = 44;
    return ((g_source.layers.size() > 1 ? kUnderName : kChipMargin) + static_cast<float>(before) * (kChipHeight + kChipGap)) * scale;
}

// While the character is on a layer shown only there (a dungeon's plan): a switch between it and the world's layer
// where the character is too (at the dungeon's entrance), each half a button; false when there is none.
bool drawViewSwitch(PwCanvas* canvas, float scale)
{
    constexpr float kSize = 15, kHalf = 125;
    const auto here = g_last.playerLayer;
    if (!here || *here >= g_source.layers.size() || !g_source.layers[*here].onlyThere)
        return false;
    std::size_t world = 0; // the other layer the character is on, else the first
    for (std::size_t i = 0; i < g_last.player.size() && i < g_source.layers.size(); ++i)
        if (i != *here && g_last.player[i] && !g_source.layers[i].onlyThere) {
            world = i;
            break;
        }
    const std::pair<std::size_t, std::string> halves[] = {{world, xm::tr("World")}, {*here, layerName(*here)}};
    const float top = chipTop(0, scale), bottom = top + kChipHeight * scale;
    float left = kChipMargin * scale;
    for (const auto& [layer, label] : halves) {
        const bool shown = g_layer == layer;
        g_host->drawRect(canvas, left, top, left + kHalf * scale, bottom, shown ? kAccent : kButtonBack, 6 * scale, 0);
        g_host->drawText(canvas, left + kHalf / 2 * scale, top + (kChipHeight - kSize) / 2 * scale, label.c_str(), shown ? 0xFF141414 : kPickedColour,
                         kSize * scale, 1);
        g_hits.push_back({left, top, left + kHalf * scale, bottom, [layer] {
                              g_layer = layer;
                              g_views[layer].centred = false; // on the character there
                              g_findPlayer = false;
                          }});
        left += (kHalf + kChipGap) * scale;
    }
    return true;
}

// The region under the map's middle (its nearest place's) and how much of what can be taken there is: "Valorage 3/120".
// False when there is none (no regions, no progress).
bool drawRegionChip(PwCanvas* canvas, const std::vector<Place>& places, const Point& middle, float scale, std::size_t before)
{
    constexpr float kSize = 15, kWidth = 250;
    const Place* nearest = nullptr;
    double best = std::numeric_limits<double>::max();
    for (const Place& place : places)
        if (const double d = std::hypot(place.at.u - middle.u, place.at.v - middle.v); !place.region.empty() && d < best)
            best = d, nearest = &place;
    if (!nearest)
        return false;
    std::size_t all = 0, taken = 0;
    for (const Place& place : places)
        if (const Kind* const kind = kindAt(place.kind); kind && kind->progress && place.region == nearest->region)
            ++all, taken += place.taken;
    const float left = kChipMargin * scale, top = chipTop(before, scale);
    g_host->drawRect(canvas, left, top, left + kWidth * scale, top + kChipHeight * scale, kButtonBack, 6 * scale, 0);
    const std::string text = all ? std::format("{}   {}/{}", nearest->region, taken, all) : nearest->region;
    g_host->drawText(canvas, left + 10 * scale, top + (kChipHeight - kSize) / 2 * scale, text.c_str(), kRegionColour, kSize * scale, 0);
    return true;
}

// The route's stops counted, and a button clearing it; nothing without a route. After the filters: their buttons are
// cleared at each frame.
void drawRouteChip(PwCanvas* canvas, float scale, std::size_t before)
{
    constexpr float kSize = 15, kWidth = 250, kButton = 80;
    const std::size_t count = routeNow().size();
    if (count == 0)
        return;
    const float left = kChipMargin * scale, top = chipTop(before, scale), bottom = top + kChipHeight * scale;
    const float right = left + kWidth * scale, buttonLeft = right - kButton * scale;
    g_host->drawRect(canvas, left, top, right, bottom, kButtonBack, 6 * scale, 0);
    g_host->drawCircle(canvas, left + 14 * scale, (top + bottom) / 2, 5 * scale, kRouteColour, 0);
    g_host->drawText(canvas, left + 26 * scale, top + (kChipHeight - kSize) / 2 * scale, xm::trf("Route stops: {}", count).c_str(), kPickedColour,
                     kSize * scale, 0);
    g_host->drawRect(canvas, buttonLeft, top + 3 * scale, right - 3 * scale, bottom - 3 * scale, kPanelBack, 5 * scale, 0);
    g_host->drawText(canvas, (buttonLeft + right) / 2, top + (kChipHeight - kSize) / 2 * scale, xm::tr("Clear"), kPickedColour, kSize * scale, 1);
    g_hits.push_back({buttonLeft, top, right, bottom, clearRoute});
}

// At each frame: the page opened again (no frame drawn for a while) goes to the character's layer, centred on it, as
// soon as that layer is known.
void followCharacterOnOpening(const Snapshot& now)
{
    constexpr auto kReopened = std::chrono::seconds(2); // no frame drawn for that long: the page was left (a hitch is shorter)
    const auto time = std::chrono::steady_clock::now();
    if (time - g_lastDraw > kReopened) {
        g_findPlayer = true;
        g_press.reset(); // a press from before the page was left: its letting go, unseen, is no click now
    }
    g_lastDraw = time;
    if (g_findPlayer && now.playerLayer && *now.playerLayer < g_views.size()) {
        g_layer = *now.playerLayer;
        g_views[g_layer].centred = false;
        g_findPlayer = false;
    }
}

// The pointer at this frame: where (-1 outside the canvas), canvasPointer's clicks, the wheel's notches.
struct Pointer {
    float x = 0, y = 0;
    int clicks = 0, wheel = 0;
    bool inside() const { return x >= 0; }
    bool pressed() const { return clicks & 1; }
    bool right() const { return clicks & 2; }
    bool held() const { return clicks & 4; } // a host before SDK 1.8 never says it: each press is let go at once, a click
    bool onMap() const { return inside() && !onButtons(x, y); }
};

// The wheel zooms toward the pointer: the map's point under it stays under it (the view's middle without a pointer).
void zoomByWheel(View& view, const Pointer& pointer, float width, float height)
{
    if (pointer.wheel == 0 || onButtons(pointer.x, pointer.y))
        return;
    const double zoom = std::clamp(view.zoom * std::pow(kZoomStep, pointer.wheel), kLeastZoom, kMostZoom);
    if (pointer.inside()) {
        const double dx = pointer.x - width / 2, dy = pointer.y - height / 2;
        view.centre.u += dx / view.zoom - dx / zoom;
        view.centre.v -= dy / view.zoom - dy / zoom; // v up
        view.centred = true;
    }
    view.zoom = zoom;
}

// A press begun, and the map following the pointer once it is a drag; the frame it is let go too: its last motion is the
// drag's (a script's "@x,y]" moves and lets go at once).
void dragMap(View& view, const Pointer& pointer, float scale)
{
    if (pointer.pressed() && pointer.inside())
        g_press = Press{pointer.x, pointer.y, pointer.x, pointer.y};
    if (!g_press)
        return;
    g_press->dragged = g_press->dragged || (pointer.inside() && std::hypot(pointer.x - g_press->x, pointer.y - g_press->y) > kDragSlop * scale);
    if (g_press->dragged && pointer.inside() && g_press->lastX >= 0) { // the map's point under the pointer stays under it
        view.centre.u -= (pointer.x - g_press->lastX) / view.zoom;
        view.centre.v += (pointer.y - g_press->lastY) / view.zoom; // v up
        view.centred = true; // placed by the player: no longer brought back to the character or the middle
    }
    g_press->lastX = pointer.x, g_press->lastY = pointer.y;
}

// A place, or a group with its count: the place's own picture once zoomed in, else its kind's icon.
void drawOne(PwCanvas* canvas, const Shown& one, double zoom, float scale)
{
    if (one.kind != kMixed && one.place && zoom >= kPicturesFrom && drawPicture(canvas, *one.place, one.x, one.y, 12 * scale, scale))
        return;
    if (one.kind == kMixed) // things of several kinds: a neutral bag
        icons::draw(*g_host, canvas, "bag", one.x, one.y, 9 * scale, 0xFFE8E8E8, kIconShade, scale);
    else
        drawPlace(canvas, one.x, one.y, one.kind, kindColour(one.kind), scale);
    if (one.count > 1)
        drawCount(canvas, one, scale);
}

// The press let go: without a drag, a click where it was pressed, on a button first, else on what is drawn there.
void letGo(View& view, const std::vector<Shown>& shown, bool reachable, float scale)
{
    const Press press = *std::exchange(g_press, std::nullopt);
    if (press.dragged || clickFilters(press.x, press.y))
        return;
    const Shown* clicked = shownAt(shown, press.x, press.y, kPickRadius * scale);
    if (clicked && clicked->count > 1) { // a group: closer, on it, until it parts
        constexpr double kGroupZoom = 2.5;
        view.centre = clicked->at;
        view.zoom = std::min(view.zoom * kGroupZoom, kMostZoom);
        view.centred = true;
    } else {
        pick(view, clicked ? clicked->place : nullptr, reachable);
    }
}

// What is pointed at: a place's card (unless it is the one picked, named already), a group's kind (or "things", several
// kinds) and count.
void drawPointed(PwCanvas* canvas, const Screen& screen, const Shown& pointed, bool reachable, float scale)
{
    if (pointed.place && !(screen.view.picked && samePlace(*screen.view.picked, *pointed.place))) {
        drawCard(canvas, screen, *pointed.place, reachable, scale);
    } else if (pointed.count > 1) {
        Place group{pointed.at};
        const Kind* const kind = kindAt(pointed.kind);
        group.name = std::format("{} \xC3\x97{}", kind ? labelOf(*kind) : xm::tr("Things to find"), pointed.count);
        drawNamed(canvas, screen, group, scale);
    }
}

void draw(PwCanvas* canvas, void*)
{
    g_drawnAt = nowMs();
    g_last = g_source.snapshot();
    {
        const std::lock_guard lock(g_routeLock);
        refreshStops(g_last.places);
    }
    followCharacterOnOpening(g_last);
    readTyped(canvas);
    const std::size_t index = g_layer;
    View& view = g_views[index];
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    g_shownWidth = width;
    Pointer pointer;
    g_host->canvasPointer(canvas, &pointer.x, &pointer.y, &pointer.clicks, &pointer.wheel);
    zoomByWheel(view, pointer, width, height);
    dragMap(view, pointer, scale);
    const std::optional<Point> player = index < g_last.player.size() ? g_last.player[index] : std::nullopt;
    static const std::vector<Place> kNone;
    const std::vector<Place>& all = index < g_last.places.size() ? g_last.places[index] : kNone;
    const std::vector<const Place*> places = shownPlaces(all);
    const bool reachable = g_last.playerDirect && (g_last.playerLayer == index || (index < g_last.reached.size() && g_last.reached[index]));
    g_host->drawRect(canvas, 0, 0, width, height, kLand, 0, 0);
    if (!g_source.ready(index)) {
        if (g_source.unreadable && g_source.unreadable())
            g_host->drawText(canvas, width / 2, height / 2 - kNameSize * scale / 2, xm::tr(kMapUnreadable), kPickedColour, kNameSize * scale, 1);
        else
            drawLoading(canvas);
        g_press.reset(); // a click there is on nothing: not acted on once the map shows
        return;
    }
    if (!view.centred) { // on the character, else the map's middle until it is known
        view.centre = player.value_or(g_source.middle(index));
        view.centred = player.has_value();
    }
    const Screen screen{width, height, view, width / 2, height / 2, 0, 0, width, height}; // centred, tiles cut to the canvas
    const bool whole = drawTiles(canvas, index, screen);
    const std::vector<Shown> shown = gathered(screen, places, scale);
    for (const bool travel : {false, true}) // the travel points last: over the things around them
        for (const Shown& one : shown)
            if (isTravel(one.kind) == travel)
                drawOne(canvas, one, view.zoom, scale);
    const std::vector<Pin> pins = drawRoute(canvas, screen, player, index, all, scale);
    if (player) // over the route's line
        drawPlayer(canvas, screen, *player, index, scale);
    const Shown* pointed = pointer.onMap() ? shownAt(shown, pointer.x, pointer.y, kPickRadius * scale) : nullptr;
    if (pointer.right() && pointer.onMap())
        rightClick(pins, pointed && pointed->count == 1 ? pointed->place : nullptr, pointer.x, pointer.y, scale);
    if (g_press && !pointer.held())
        letGo(view, shown, reachable, scale);
    if (view.picked)
        drawNamed(canvas, screen, *view.picked, scale);
    if (pointed)
        drawPointed(canvas, screen, *pointed, reachable, scale);
    drawKeys(canvas, width, height, scale);
    drawFilters(canvas, width, height, scale, all);
    std::size_t chips = drawViewSwitch(canvas, scale) ? 1 : 0;
    chips += drawRegionChip(canvas, all, view.centre, scale, chips) ? 1 : 0;
    drawRouteChip(canvas, scale, chips);
    drawSearch(canvas, width, scale, places, view.centre);
    drawLayerPicker(canvas, scale);
    if (!whole)
        drawLoading(canvas);
}

void nav(int key, void*)
{
    if (!g_search.empty()) { // the search's keys: the list's arrows, Enter, Space typed, Backspace
        switch (key) {
        case PW_NAV_UP: g_searchChoice -= g_searchChoice > 0; return;
        case PW_NAV_DOWN: g_searchChoice += g_searchChoice + 1 < g_found.size(); return;
        case PW_NAV_SELECT:
            if (g_searchChoice < g_found.size())
                goToFound(g_found[g_searchChoice]);
            return;
        case PW_NAV_CHECK: g_search += ' '; return;
        case PW_NAV_ERASE:
            xm::eraseLastCharacter(g_search);
            return;
        default: break;
        }
    }
    View& view = g_views[g_layer];
    const double step = kPanStep * g_shownWidth / view.zoom;
    const std::size_t count = g_views.size();
    // An arrow places the view: no longer brought back to the character or the middle.
    switch (key) {
    case PW_NAV_LEFT: view.centre.u -= step, view.centred = true; break;
    case PW_NAV_RIGHT: view.centre.u += step, view.centred = true; break;
    case PW_NAV_UP: view.centre.v += step, view.centred = true; break;
    case PW_NAV_DOWN: view.centre.v -= step, view.centred = true; break;
    case PW_NAV_MORE: view.zoom = std::min(view.zoom * kZoomStep, kMostZoom); break;
    case PW_NAV_LESS: view.zoom = std::max(view.zoom / kZoomStep, kLeastZoom); break;
    case PW_NAV_NEXT:
    case PW_NAV_PREVIOUS: // the next layer shown: one only there while the character is not passed
        for (std::size_t tried = 0; tried < count; ++tried) {
            g_layer = key == PW_NAV_NEXT ? (g_layer + 1) % count : (g_layer + count - 1) % count;
            if (!g_source.layers[g_layer].onlyThere || g_last.playerLayer == g_layer)
                break;
        }
        g_findPlayer = false;
        break;
    case PW_NAV_CHECK: // Space: the filters' panel
        g_panelOpen = !g_panelOpen;
        break;
    case PW_NAV_SELECT: // back to the character, on its layer
        if (g_last.playerLayer && *g_last.playerLayer < count) {
            g_layer = *g_last.playerLayer;
            if (g_layer < g_last.player.size() && g_last.player[g_layer])
                g_views[g_layer].centre = *g_last.player[g_layer];
        }
        break;
    default: break;
    }
}

} // namespace

void add(const PwHost* host, PwPage* parent, const std::string& title, Source source)
{
    if (source.layers.empty() || !PW_HAS(host, canvasPage))
        return;
    g_source = std::move(source);
    g_views.assign(g_source.layers.size(), View{});
    for (std::size_t i = 0; i < g_views.size(); ++i)
        if (g_source.layers[i].zoom > 0)
            g_views[i].zoom = g_source.layers[i].zoom;
    g_hidden.assign(g_source.kinds.size(), false);
    loadFilters();
    loadRoute();
    g_sourceSet = true;
    if (PwPage* page = host->canvasPage(parent, title.c_str(), draw, nav, nullptr))
        host->decorate(page, "map", "");
}

std::string oneLine(std::string title)
{
    std::ranges::replace_if(title, [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
    return title;
}

bool shownNow()
{
    constexpr long long kShownMs = 500;
    return nowMs() - g_drawnAt < kShownMs;
}

std::optional<Goal> goal()
{
    if (!g_sourceSet || !g_source.guide)
        return std::nullopt;
    Stop first;
    Goal goal;
    {
        const std::lock_guard lock(g_routeLock);
        if (g_route.empty())
            return std::nullopt;
        first = g_route.front();
        goal.count = g_route.size();
        goal.edit = g_routeEdit;
    }
    const auto at = g_source.guide(first.layer, first.place);
    if (!at)
        return std::nullopt;
    goal.x = (*at)[0], goal.y = (*at)[1], goal.z = (*at)[2];
    goal.name = first.place.name;
    return goal;
}

void reached(const Goal& goal)
{
    std::string next;
    {
        const std::lock_guard lock(g_routeLock);
        if (g_route.empty() || g_routeEdit != goal.edit) // changed meanwhile: its first stop may be another
            return;
        g_route.erase(g_route.begin());
        routeChanged();
        if (!g_route.empty())
            next = g_route.front().place.name;
    }
    g_host->notify((next.empty() ? xm::trf("Route done: {} reached", goal.name) : xm::trf("{} reached. Next: {}", goal.name, next)).c_str());
}

void sayGone(const std::string& name, bool gone)
{
    g_host->notify((gone ? xm::trf("Teleported: {}", name) : xm::trf("Could not go to {}", name)).c_str());
}

namespace {

std::mutex g_followLock; // guards what follows
overlay::Slide g_slide;                       // the character
std::chrono::steady_clock::time_point g_toldAt;    // when it was last placed
std::chrono::steady_clock::time_point g_arrivedAt; // when it was last placed again after a while without (a load)
std::vector<std::array<double, 3>> g_foes;    // the overlay's, as it gave them
std::uint64_t g_foesEdit = 0, g_foesPlaced = 0; // which they are, which are on the map
std::size_t g_foesLayer = 0;                  // where they were placed
std::vector<Point> g_foePoints;
std::vector<overlay::MapScale> g_scales;      // by layer
std::atomic<long long> g_miniDrawnAt = 0;     // when the minimap was last asked for (nowMs)

// The kit's places, copied a few times a second: they barely move. The render thread.
struct MiniPlaces {
    Snapshot all;
    long long readAt = 0;
    std::vector<const Place*> shown; // pointers into `all`, those of `layer` its filters show
    std::size_t layer = 0;

    void read(long long now)
    {
        if (now - readAt <= kMiniPlacesRefreshMs)
            return;
        all = g_source.snapshot(), readAt = now;
        list(layer);
    }
    const std::vector<const Place*>& of(std::size_t index)
    {
        if (layer != index)
            list(index);
        return shown;
    }

private:
    void list(std::size_t index)
    {
        layer = index;
        shown = index < all.places.size() ? shownPlaces(all.places[index]) : std::vector<const Place*>{};
    }
};

} // namespace

void follow(const Standing& standing, const Placing& placing)
{
    std::vector<std::array<double, 3>> places;
    std::uint64_t edit = 0;
    bool changed = false;
    {
        constexpr auto kAwhile = std::chrono::milliseconds(1500); // the game answers nothing while it loads: 2.8 s within a region
        const std::lock_guard lock(g_followLock);
        const auto now = std::chrono::steady_clock::now();
        if (now - std::exchange(g_toldAt, now) > kAwhile)
            g_arrivedAt = now;
        g_slide.to(standing.layer, standing.at.u, standing.at.v, standing.x, standing.y, nowMs());
        g_scales.resize(std::max(g_scales.size(), standing.layer + 1));
        g_scales[standing.layer].add(standing.pixelsPerMetre);
        changed = g_foesPlaced != g_foesEdit || g_foesLayer != standing.layer;
        if (changed)
            places = g_foes, edit = g_foesEdit;
    }
    if (!changed)
        return;
    std::vector<Point> points; // placed out of the lock: a kit may ask its game
    const auto near = [&standing](const std::array<double, 3>& place) {
        return Point{standing.at.u + (place[0] - standing.x) * standing.pixelsPerMetre, standing.at.v + (place[1] - standing.y) * standing.pixelsPerMetre};
    };
    if (!placing)
        std::ranges::transform(places, std::back_inserter(points), near);
    else if (!places.empty())
        for (const auto& point : placing(standing.layer, places))
            if (point)
                points.push_back(*point);
    const std::lock_guard lock(g_followLock);
    g_foePoints = std::move(points);
    g_foesPlaced = edit, g_foesLayer = standing.layer;
}

bool minimapShown()
{
    constexpr long long kDrawnMs = 500;
    return nowMs() - g_miniDrawnAt <= kDrawnMs;
}

bool statesDue(std::chrono::steady_clock::time_point& last, std::chrono::steady_clock::duration every)
{
    constexpr auto kMinimapEvery = std::chrono::minutes(1);
    const bool page = shownNow();
    if (!page && !minimapShown())
        return false;
    const auto now = std::chrono::steady_clock::now();
    {
        const std::lock_guard lock(g_followLock);
        if (last >= g_arrivedAt && now - last < (page ? every : kMinimapEvery)) // another save's states until read after its load
            return false;
    }
    last = now;
    return true;
}

std::chrono::milliseconds followEvery()
{
    constexpr std::chrono::milliseconds kDrawn{50}, kNot{250};
    return minimapShown() ? kDrawn : kNot;
}

void foes(std::vector<std::array<double, 3>> places)
{
    const std::lock_guard lock(g_followLock);
    g_foes = std::move(places);
    ++g_foesEdit;
}

void drawMinimap(PwCanvas* canvas, double zoom, int spot, bool withFoes)
{
    if (!g_sourceSet.load() || g_source.layers.empty())
        return;
    const long long now = nowMs();
    g_miniDrawnAt = now;
    static MiniPlaces places;
    places.read(now); // the character known or not: the kit starts its map's work at the first one
    std::size_t index = 0;
    Point centre;
    double pixelsPerMetre = 0;
    std::vector<Point> foePoints;
    {
        const std::lock_guard lock(g_followLock);
        if (!g_slide.known(now))
            return; // nowhere: the game's menu, a load, a place off its maps
        index = g_slide.layer();
        std::tie(centre.u, centre.v) = g_slide.place(now);
        pixelsPerMetre = index < g_scales.size() ? g_scales[index].pixelsPerMetre() : 0;
        if (withFoes && g_foesLayer == index)
            foePoints = g_foePoints;
    }
    if (index >= g_source.layers.size() || g_source.layers[index].levels.empty() || pixelsPerMetre <= 0)
        return;
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    const float side = kMiniSide * scale, margin = kMiniMargin * scale;
    const auto [left, row] = overlay::spotOf(spot);
    const float l = left ? margin : width - margin - side, r = l + side;
    const float t = overlay::topOf(row, height, side, margin, margin), b = t + side;
    const float cx = (l + r) / 2, cy = (t + b) / 2;
    g_host->drawRect(canvas, l, t, r, b, kMiniBack, 0, 0); // square frame box: tiles are clamped to it (no round clip)
    // Screen (device) pixels per map pixel: the same ground across the frame in every game, whatever its map's detail.
    const double devZoom = side / (kMiniMetres / zoom * pixelsPerMetre);
    const Screen screen{side, side, View{centre, devZoom}, cx, cy, l, t, r, b}; // the frame's centre and clip, so drawLevel cuts to it
    if (g_source.ready(index))
        drawTiles(canvas, index, screen);
    const float inset = kMiniInset * scale;
    const auto inFrame = [&](float x, float y) { return x >= l + inset && x <= r - inset && y >= t + inset && y <= b - inset; };
    for (const Place* p : places.of(index)) {
        const float x = screen.x(p->at.u), y = screen.y(p->at.v);
        if (inFrame(x, y))
            drawPlace(canvas, x, y, p->kind, kindColour(p->kind), scale * kMiniPlaceScale);
    }
    // Enemies the overlay found, as red dots: the radar, on the real map.
    for (const Point& at : foePoints) {
        const float x = screen.x(at.u), y = screen.y(at.v);
        if (inFrame(x, y))
            drawRingedDot(canvas, x, y, kMiniEnemyRadius, kMiniEnemy, scale);
    }
    drawRingedDot(canvas, cx, cy, kPlayerRadius * kMiniPlayerScale, kPlayerColour, scale); // the character, at the centre
    g_host->drawRect(canvas, l, t, r, b, kMiniBorder, 0, kMiniBorderWidth * scale);
}

} // namespace mappage
