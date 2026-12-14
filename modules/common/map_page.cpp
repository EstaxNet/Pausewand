#include "map_page.hpp"

#include "core/i18n.hpp"

#include <pausewand.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>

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
constexpr float kDragSlop = 4; // the pointer moved this far (menu pixels) with the button down: a drag, not a click

// A layer's view: the render thread's.
struct View {
    Point centre;
    double zoom = kFirstZoom;
    bool centred = false;        // on the character, once it was known
    std::optional<Place> picked; // the place clicked once: clicked again, the character goes there
};

const PwHost* g_host = nullptr;
Source g_source;
std::vector<View> g_views;  // by layer
std::size_t g_layer = 0;     // the layer shown
float g_shownWidth = 0;      // the canvas's width at its last draw: an arrow moves by a share of it
bool g_findPlayer = true;    // opened, not on the character's layer yet (its layer not known yet)
auto g_lastDraw = std::chrono::steady_clock::time_point{}; // a pause in drawing is the page opened again
Snapshot g_last;             // the last frame's, for the keys

// The left button pressed on the canvas: where, where the pointer was at the last frame (-1 outside the canvas), and
// whether it moved past kDragSlop (the map follows it; let go, it is no click).
struct Press {
    float x, y, lastX, lastY;
    bool dragged = false;
};
std::optional<Press> g_press;

// Canvas coordinates of a layer's first-level pixels.
struct Screen {
    float width, height;
    const View& view;
    float x(double u) const { return width / 2 + static_cast<float>((u - view.centre.u) * view.zoom); }
    float y(double v) const { return height / 2 - static_cast<float>((v - view.centre.v) * view.zoom); } // v up
};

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
            if (pending || (picture && !g_host->drawImage(canvas, picture, x0, y0, x1, y1, 0, 0, 1, 1, 0xFFFFFFFF)))
                whole = false;
        }
    return whole;
}

// While the map is read: the menu's own loading view over it.
void drawLoading(PwCanvas* canvas)
{
    if (PW_HAS(g_host, drawLoading))
        g_host->drawLoading(canvas, xm::tr("Loading the map"));
}

// Whether two places are the same one (the pick kept across readings: compared by where they are).
bool samePlace(const Place& a, const Place& b)
{
    return a.x == b.x && a.z == b.z;
}

// The place drawn nearest to (x, y) on the canvas, within `radius`; null when none is.
const Place* placeAt(const Screen& screen, const std::vector<Place>& places, float x, float y, float radius)
{
    const Place* nearest = nullptr;
    float best = radius;
    for (const Place& place : places)
        if (const float distance = std::hypot(screen.x(place.at.u) - x, screen.y(place.at.v) - y); distance <= best) {
            best = distance;
            nearest = &place;
        }
    return nearest;
}

// A click on `clicked` (null: elsewhere): picked, or, already picked, the character sent there when both stand on the
// layer's own map (`reachable`); a click elsewhere drops the pick.
void pick(View& view, const Place* clicked, bool reachable)
{
    if (!clicked) {
        view.picked.reset();
        return;
    }
    if (!(view.picked && samePlace(*view.picked, *clicked))) {
        view.picked = *clicked;
        g_host->notify(xm::tr("Click it again to teleport there"));
        return;
    }
    view.picked.reset();
    if (!reachable || !clicked->direct) { // a move is in the map's own frame: from or to a dungeon it would be wrong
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
    g_host->drawText(canvas, x, y - (kNameGap + kNameSize) * scale, place.name.c_str(), kPickedColour, kNameSize * scale, 1);
}

// The layer's name at the canvas's top left, when there are several (Tab changes it).
void drawLayerName(PwCanvas* canvas, std::size_t index, float scale)
{
    constexpr float kMargin = 14, kSize = 18;
    const bool named = index < g_last.layerNames.size() && !g_last.layerNames[index].empty();
    const std::string name = named ? g_last.layerNames[index] : xm::tr(g_source.layers[index].label.c_str());
    if (g_source.layers.size() > 1)
        g_host->drawText(canvas, kMargin * scale, kMargin * scale, std::format("{}  (Tab)", name).c_str(), kPickedColour, kSize * scale, 0);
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

void draw(PwCanvas* canvas, void*)
{
    g_last = g_source.snapshot();
    followCharacterOnOpening(g_last);
    const std::size_t index = g_layer;
    View& view = g_views[index];
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    g_shownWidth = width;
    float pointerX = 0, pointerY = 0;
    int clicks = 0, wheel = 0;
    g_host->canvasPointer(canvas, &pointerX, &pointerY, &clicks, &wheel);
    view.zoom = std::clamp(view.zoom * std::pow(kZoomStep, wheel), kLeastZoom, kMostZoom);
    const bool held = clicks & 4; // a host before SDK 1.8 never says it: each press is let go at once, a click
    if ((clicks & 1) && pointerX >= 0)
        g_press = Press{pointerX, pointerY, pointerX, pointerY};
    if (g_press) { // the frame it is let go too: its last motion is the drag's (a script's "@x,y]" moves and lets go at once)
        g_press->dragged = g_press->dragged || (pointerX >= 0 && std::hypot(pointerX - g_press->x, pointerY - g_press->y) > kDragSlop * scale);
        if (g_press->dragged && pointerX >= 0 && g_press->lastX >= 0) { // the map's point under the pointer stays under it
            view.centre.u -= (pointerX - g_press->lastX) / view.zoom;
            view.centre.v += (pointerY - g_press->lastY) / view.zoom; // v up
            view.centred = true; // placed by the player: no longer brought back to the character or the middle
        }
        g_press->lastX = pointerX, g_press->lastY = pointerY;
    }
    const std::optional<Point> player = index < g_last.player.size() ? g_last.player[index] : std::nullopt;
    static const std::vector<Place> kNone;
    const std::vector<Place>& places = index < g_last.places.size() ? g_last.places[index] : kNone;
    const bool reachable = g_last.playerLayer == index && g_last.playerDirect;
    g_host->drawRect(canvas, 0, 0, width, height, kLand, 0, 0);
    if (!g_source.ready(index)) {
        drawLoading(canvas);
        return;
    }
    if (!view.centred) { // on the character, else the map's middle until it is known
        view.centre = player.value_or(g_source.middle(index));
        view.centred = player.has_value();
    }
    const Layer& layer = g_source.layers[index];
    const Screen screen{width, height, view};
    const std::size_t level = levelFor(layer, view.zoom), coarsest = layer.levels.size() - 1;
    if (level != coarsest) // under the finer tiles while they are read
        drawLevel(canvas, index, screen, coarsest);
    const bool whole = drawLevel(canvas, index, screen, level);
    for (const Place& place : places)
        g_host->drawCircle(canvas, screen.x(place.at.u), screen.y(place.at.v), kPlaceRadius * scale, kPlaceColour, 0);
    const Place* pointed = pointerX >= 0 ? placeAt(screen, places, pointerX, pointerY, kPickRadius * scale) : nullptr;
    if (g_press && !held) { // let go: without a drag, a click where it was pressed
        if (!g_press->dragged)
            pick(view, placeAt(screen, places, g_press->x, g_press->y, kPickRadius * scale), reachable);
        g_press.reset();
    }
    if (view.picked)
        drawNamed(canvas, screen, *view.picked, scale);
    if (pointed && !(view.picked && samePlace(*view.picked, *pointed)))
        drawNamed(canvas, screen, *pointed, scale);
    if (player) {
        g_host->drawCircle(canvas, screen.x(player->u), screen.y(player->v), (kPlayerRadius + kOutlineWidth) * scale, kOutline, 0);
        g_host->drawCircle(canvas, screen.x(player->u), screen.y(player->v), kPlayerRadius * scale, kPlayerColour, 0);
    }
    drawLayerName(canvas, index, scale);
    if (!whole)
        drawLoading(canvas);
}

void nav(int key, void*)
{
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
    case PW_NAV_NEXT: g_layer = (g_layer + 1) % count, g_findPlayer = false; break;
    case PW_NAV_PREVIOUS: g_layer = (g_layer + count - 1) % count, g_findPlayer = false; break;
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
    g_host = host;
    g_source = std::move(source);
    g_views.assign(g_source.layers.size(), View{});
    if (PwPage* page = host->canvasPage(parent, title.c_str(), draw, nav, nullptr))
        host->decorate(page, "map", "");
}

void sayGone(const std::string& name, bool gone)
{
    g_host->notify((gone ? xm::trf("Teleported: {}", name) : xm::trf("Could not go to {}", name)).c_str());
}

} // namespace mappage
