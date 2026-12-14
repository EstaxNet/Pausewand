#include "map_page.hpp"

#include "core/i18n.hpp"
#include "overlay_icons.hpp"

#include <pausewand.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <optional>
#include <tuple>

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
std::vector<bool> g_hidden;  // by kind: hidden by the player (the legend), for the session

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
    // On a dark plate, the map's light parchment would wash white letters out. Its width guessed from the characters
    // (no measuring in the SDK): a letter about 0.55 of the size, its UTF-8 continuation bytes not counted.
    constexpr float kCharWidth = 0.55f, kPad = 6;
    constexpr std::uint32_t kPlate = 0xE0141414;
    const auto letters = std::ranges::count_if(place.name, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; });
    const float half = (static_cast<float>(letters) * kNameSize * kCharWidth / 2 + kPad) * scale;
    const float top = y - (kNameGap + kNameSize + kPad) * scale, bottom = y - (kNameGap - kPad / 2) * scale;
    g_host->drawRect(canvas, x - half, top, x + half, bottom, kPlate, 4 * scale, 0);
    g_host->drawText(canvas, x, y - (kNameGap + kNameSize) * scale, place.name.c_str(), kPickedColour, kNameSize * scale, 1);
}

void drawPlace(PwCanvas* canvas, float x, float y, std::size_t kind, std::uint32_t colour, float scale); // below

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
    const std::size_t size = g_host->fileRead(kFiltersFile, nullptr, 0);
    if (size == static_cast<std::size_t>(-1))
        return;
    std::string text(size, '\0');
    g_host->fileRead(kFiltersFile, text.data(), text.size());
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        const std::string label = text.substr(start, end - start);
        g_spoilerFree = g_spoilerFree || label == kSpoilerLine;
        for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
            if (g_source.kinds[i].label == label)
                g_hidden[i] = true;
        start = end + 1;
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

void drawFilters(PwCanvas* canvas, float width, float height, float scale, const std::vector<Place>& places)
{
    g_hits.clear();
    g_panelLeft = width, g_panelBottom = 0;
    if (g_source.kinds.empty())
        return;
    std::vector<std::size_t> counts(g_source.kinds.size(), 0);
    for (const Place& place : places)
        if (place.kind < counts.size())
            ++counts[place.kind];
    std::size_t hiddenCount = 0; // among the kinds on the layer: an absent one's hiding is not news
    for (std::size_t i = 0; i < counts.size(); ++i)
        hiddenCount += counts[i] > 0 && g_hidden[i];
    // The button.
    const float right = width - kFilterMargin * scale, top = kFilterMargin * scale, row = kFilterRow * scale;
    const float buttonLeft = right - kButtonWidth * scale;
    const std::string label = hiddenCount ? xm::trf("Filters ({} hidden)", hiddenCount) : std::string(xm::tr("Filters"));
    g_host->drawRect(canvas, buttonLeft, top, right, top + row, kButtonBack, 6 * scale, 0);
    g_host->drawText(canvas, (buttonLeft + right) / 2 - 8 * scale, top + (row - kFilterText * scale) / 2, label.c_str(),
                     hiddenCount ? kAccent : kPickedColour, kFilterText * scale, 1);
    drawChevron(canvas, right - 16 * scale, top + row / 2, g_panelOpen, scale);
    g_hits.push_back({buttonLeft, top, right, top + row, [] { g_panelOpen = !g_panelOpen; }});
    g_panelLeft = buttonLeft, g_panelBottom = top + row;
    if (!g_panelOpen)
        return;
    // The panel.
    const float left = right - kPanelWidth * scale, panelTop = top + row + 6 * scale, text = kFilterText * scale;
    float y = panelTop + 8 * scale;
    // The kinds listed: those with places on the layer (counted shown or hidden alike).
    const auto listed = [&](std::size_t i) { return counts[i] > 0; };
    std::vector<std::string> families; // in the kinds' order
    for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
        if (listed(i) && std::ranges::find(families, familyOf(i)) == families.end())
            families.push_back(familyOf(i));
    std::size_t lines = 1 + families.size() + (g_source.uncovers ? 1 : 0);
    for (const std::string& family : families)
        if (!g_folded.contains(family))
            for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
                lines += listed(i) && familyOf(i) == family;
    const float bottom = std::min(height - kFilterMargin * scale, y + row * static_cast<float>(lines) + 8 * scale);
    g_host->drawRect(canvas, left, panelTop, right, bottom, kPanelBack, 8 * scale, 0);
    g_panelLeft = left, g_panelBottom = bottom;
    // Quick choices.
    const std::pair<const char*, std::function<void()>> quick[] = {
        {"All", [] { setHidden([](std::size_t) { return false; }); }},
        {"None", [] { setHidden([](std::size_t) { return true; }); }},
        {"Travel only", [] { setHidden([](std::size_t i) { return !g_source.kinds[i].travel; }); }}};
    const float quickWidth = (right - left - 16 * scale) / 3;
    for (std::size_t k = 0; k < std::size(quick); ++k) {
        const float x0 = left + 8 * scale + quickWidth * static_cast<float>(k), x1 = x0 + quickWidth - 6 * scale;
        g_host->drawRect(canvas, x0, y, x1, y + row - 4 * scale, kButtonBack, 5 * scale, 0);
        g_host->drawText(canvas, (x0 + x1) / 2, y + (row - 4 * scale - text) / 2, xm::tr(quick[k].first), kPickedColour, text, 1);
        g_hits.push_back({x0, y, x1, y + row - 4 * scale, quick[k].second});
    }
    y += row + 4 * scale;
    if (g_source.uncovers) { // the spoilers: what the player's map does not show yet, hidden or not
        drawCheck(canvas, left + 12 * scale, y + row / 2, g_spoilerFree ? 2 : 0, scale);
        g_host->drawText(canvas, left + 36 * scale, y + row / 2 - text / 2, xm::tr("Hide what is not uncovered yet"), kPickedColour, text, 0);
        g_hits.push_back({left, y, right, y + row, [] {
                              g_spoilerFree = !g_spoilerFree;
                              saveFilters();
                          }});
        y += row;
    }
    // The families and their kinds.
    for (const std::string& family : families) {
        if (y + row > bottom)
            break;
        std::size_t shownKinds = 0, total = 0, inFamily = 0;
        for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
            if (listed(i) && familyOf(i) == family)
                ++inFamily, shownKinds += !g_hidden[i], total += counts[i];
        const bool folded = g_folded.contains(family);
        const float middle = y + row / 2;
        drawChevron(canvas, left + 14 * scale, middle, !folded, scale);
        g_hits.push_back({left, y, left + 26 * scale, y + row, [family] {
                              if (!g_folded.erase(family))
                                  g_folded.insert(family);
                          }});
        drawCheck(canvas, left + 30 * scale, middle, shownKinds == 0 ? 0 : shownKinds == inFamily ? 2 : 1, scale);
        g_host->drawText(canvas, left + 54 * scale, middle - text / 2, std::format("{}  ({})", xm::tr(family.c_str()), total).c_str(),
                         kPickedColour, text, 0);
        g_hits.push_back({left + 26 * scale, y, right, y + row, [family, shownKinds] {
                              for (std::size_t i = 0; i < g_source.kinds.size(); ++i)
                                  if (familyOf(i) == family)
                                      g_hidden[i] = shownKinds > 0; // some shown: all hidden; none: all shown
                              saveFilters();
                          }});
        y += row;
        if (folded)
            continue;
        for (std::size_t i = 0; i < g_source.kinds.size() && y + row <= bottom; ++i) {
            if (!listed(i) || familyOf(i) != family)
                continue;
            const float kindMiddle = y + row / 2;
            drawCheck(canvas, left + 44 * scale, kindMiddle, g_hidden[i] ? 0 : 2, scale);
            drawPlace(canvas, left + 76 * scale, kindMiddle, i, g_source.kinds[i].colour, scale * 0.85f);
            g_host->drawText(canvas, left + 92 * scale, kindMiddle - text / 2,
                             std::format("{}  ({})", xm::tr(g_source.kinds[i].label.c_str()), counts[i]).c_str(),
                             g_hidden[i] ? kDimText : kPickedColour, text, 0);
            g_hits.push_back({left + 30 * scale, y, right, y + row, [i] {
                                  g_hidden[i] = !g_hidden[i];
                                  saveFilters();
                              }});
            y += row;
        }
    }
}

// Whether (x, y) is on the filters (the button, the open panel): the map does not take it.
bool onFilters(float x, float y)
{
    return x >= g_panelLeft && y <= g_panelBottom && x >= 0;
}

// The button or line under (x, y), done; false when none.
bool clickFilters(float x, float y)
{
    for (const Hit& hit : g_hits)
        if (x >= hit.x0 && x <= hit.x1 && y >= hit.y0 && y <= hit.y1) {
            const auto act = hit.act; // the act may rebuild nothing, but keep it alive
            act();
            return true;
        }
    return onFilters(x, y); // the panel's background: taken, nothing done
}

// The places shown: those of kinds the legend does not hide (pointers into `places`, not copies: thousands each frame).
std::vector<const Place*> shownPlaces(const std::vector<Place>& places)
{
    std::vector<const Place*> shown;
    for (const Place& place : places)
        if ((g_source.kinds.empty() || place.kind >= g_hidden.size() || !g_hidden[place.kind]) && (!g_spoilerFree || place.uncovered))
            shown.push_back(&place);
    return shown;
}

std::uint32_t colourOf(const Place& place)
{
    return place.kind < g_source.kinds.size() ? g_source.kinds[place.kind].colour : kPlaceColour;
}

// A place's dot: a travel point's larger and outlined, apart from the things to pick up.
void drawPlace(PwCanvas* canvas, float x, float y, std::size_t kind, std::uint32_t colour, float scale)
{
    constexpr float kTravelGrowth = 1.7f, kIconRadius = 8, kTravelIconRadius = 11;
    constexpr std::uint32_t kIconShade = 0xE0141414; // the icon's disc: dark, so that it reads on the light map
    const bool travel = kind < g_source.kinds.size() && g_source.kinds[kind].travel;
    if (kind < g_source.kinds.size() && !g_source.kinds[kind].icon.empty()) {
        icons::draw(*g_host, canvas, g_source.kinds[kind].icon, x, y, (travel ? kTravelIconRadius : kIconRadius) * scale, colour, kIconShade, scale);
        if (travel) // a travel point's ring in its colour: apart from the things to pick up at a glance
            g_host->drawCircle(canvas, x, y, kTravelIconRadius * 1.15f * scale, colour, 1.5f * scale);
    } else if (travel) {
        g_host->drawCircle(canvas, x, y, (kPlaceRadius * kTravelGrowth + kOutlineWidth) * scale, kOutline, 0);
        g_host->drawCircle(canvas, x, y, kPlaceRadius * kTravelGrowth * scale, colour, 0);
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
        const bool travel = place.kind < g_source.kinds.size() && g_source.kinds[place.kind].travel;
        if (travel || screen.view.zoom >= kMostZoom) { // zoomed in fully, nothing gathered: a group clicked there must part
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
    const std::uint32_t colour = place.kind < g_source.kinds.size() ? g_source.kinds[place.kind].colour : kPlaceColour;
    g_host->drawCircle(canvas, x, y, r * 1.08f, 0xE0141414, 0);
    g_host->drawImage(canvas, picture, x - r, y - r, x + r, y + r, 0, 0, 1, 1, 0xFFFFFFFF);
    g_host->drawCircle(canvas, x, y, r * 1.08f, colour, 2 * scale);
    return true;
}

// The card of a place pointed at, beside it: its picture, its name, its kind, and how to go there.
void drawCard(PwCanvas* canvas, const Screen& screen, const Place& place, bool reachable, float scale)
{
    constexpr float kWidth = 260, kPicture = 44, kTitle = 17, kLine = 14, kPad = 8;
    constexpr std::uint32_t kCard = 0xF0141414, kDim = 0xFFA8A8A8;
    const float x = screen.x(place.at.u), y = screen.y(place.at.v);
    void* picture = pictureOf(place);
    const float width = kWidth * scale, height = (kPad * 2 + std::max(kPicture, kTitle + kLine * 2 + 6)) * scale;
    float left = x + 18 * scale, top = y - height / 2; // to its right, or its left near the canvas's edge
    if (left + width > screen.width)
        left = x - 18 * scale - width;
    top = std::clamp(top, 0.0f, std::max(0.0f, screen.height - height));
    const std::uint32_t colour = place.kind < g_source.kinds.size() ? g_source.kinds[place.kind].colour : kPlaceColour;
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
    if (place.kind < g_source.kinds.size()) {
        g_host->drawText(canvas, textLeft, line, xm::tr(g_source.kinds[place.kind].label.c_str()), 0xFFD8D8D8, kLine * scale, 0); // its colour on the stripe: a dark one would not read here
        line += (kLine + 2) * scale;
    }
    const char* hint = reachable && place.direct ? "Click twice to teleport there" : "Not reachable from here";
    g_host->drawText(canvas, textLeft, line, xm::tr(hint), kDim, kLine * scale, 0);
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
    g_host->drawCircle(canvas, x, y, (kPlayerRadius + kOutlineWidth) * scale, kOutline, 0);
    g_host->drawCircle(canvas, x, y, kPlayerRadius * scale, kPlayerColour, 0);
    if (!heading.angle)
        return;
    const auto point = [&](double along, double across) {
        const double c = std::cos(*heading.angle), s = std::sin(*heading.angle);
        return std::pair(x + static_cast<float>((along * c - across * s) * scale), y + static_cast<float>((along * s + across * c) * scale));
    };
    const auto [tipX, tipY] = point(kPlayerRadius + 11, 0);
    for (const double side : {-1.0, 1.0}) { // the arrowhead's two sides, dark under, coloured over
        const auto [baseX, baseY] = point(kPlayerRadius + 1, side * (kPlayerRadius - 1));
        g_host->drawLine(canvas, baseX, baseY, tipX, tipY, kOutline, 5 * scale);
        g_host->drawLine(canvas, baseX, baseY, tipX, tipY, kPlayerColour, 2.5f * scale);
    }
}

// The keys, a line at the canvas's bottom: what moves, zooms and opens what (Tab only with layers, Space with filters).
void drawKeys(PwCanvas* canvas, float width, float height, float scale)
{
    constexpr float kSize = 14, kPad = 8;
    std::string keys = std::string(xm::tr("Wheel or + -: zoom")) + "     " + xm::tr("Drag or arrows: move") + "     " + xm::tr("Enter: back to me");
    if (g_source.layers.size() > 1)
        keys += std::string("     ") + xm::tr("Tab: layer");
    if (!g_source.kinds.empty())
        keys += std::string("     ") + xm::tr("Space: filters");
    const float top = height - (kSize + 2 * kPad) * scale;
    g_host->drawRect(canvas, 0, top, width, height, 0xB0141414, 0, 0);
    g_host->drawText(canvas, width / 2, top + kPad * scale, keys.c_str(), 0xFFC8C8C8, kSize * scale, 1);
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
    if (wheel != 0 && !onFilters(pointerX, pointerY)) { // toward the pointer: the map's point under it stays under it (the view's middle without a pointer)
        const double zoom = std::clamp(view.zoom * std::pow(kZoomStep, wheel), kLeastZoom, kMostZoom);
        if (pointerX >= 0) {
            const double dx = pointerX - width / 2, dy = pointerY - height / 2;
            view.centre.u += dx / view.zoom - dx / zoom;
            view.centre.v -= dy / view.zoom - dy / zoom; // v up
            view.centred = true;
        }
        view.zoom = zoom;
    }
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
    const std::vector<Place>& all = index < g_last.places.size() ? g_last.places[index] : kNone;
    const std::vector<const Place*> places = shownPlaces(all);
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
    const std::vector<Shown> shown = gathered(screen, places, scale);
    for (const bool travel : {false, true}) // the travel points last: over the things around them
        for (const Shown& one : shown)
            if ((one.kind < g_source.kinds.size() && g_source.kinds[one.kind].travel) == travel) {
                const bool pictured = one.kind != kMixed && one.place && view.zoom >= kPicturesFrom &&
                                      drawPicture(canvas, *one.place, one.x, one.y, 12 * scale, scale); // its own picture
                if (pictured)
                    continue;
                if (one.kind == kMixed) // things of several kinds: a neutral bag
                    icons::draw(*g_host, canvas, "bag", one.x, one.y, 9 * scale, 0xFFE8E8E8, 0xE0141414, scale);
                else
                    drawPlace(canvas, one.x, one.y, one.kind, one.kind < g_source.kinds.size() ? g_source.kinds[one.kind].colour : kPlaceColour, scale);
                if (one.count > 1)
                    drawCount(canvas, one, scale);
            }
    const Shown* pointed = pointerX >= 0 && !onFilters(pointerX, pointerY) ? shownAt(shown, pointerX, pointerY, kPickRadius * scale) : nullptr;
    if (g_press && !held) { // let go: without a drag, a click where it was pressed (on the legend: a kind shown or hidden)
        const Shown* clicked = g_press->dragged ? nullptr : shownAt(shown, g_press->x, g_press->y, kPickRadius * scale);
        if (!g_press->dragged && clickFilters(g_press->x, g_press->y)) {
            // the filters' button or panel took it
        } else if (clicked && clicked->count > 1) { // a group: closer, on it, until it parts
            constexpr double kGroupZoom = 2.5;
            view.centre = clicked->at;
            view.zoom = std::min(view.zoom * kGroupZoom, kMostZoom);
            view.centred = true;
        } else if (!g_press->dragged) {
            pick(view, clicked ? clicked->place : nullptr, reachable);
        }
        g_press.reset();
    }
    if (view.picked)
        drawNamed(canvas, screen, *view.picked, scale);
    if (pointed && pointed->place && !(view.picked && samePlace(*view.picked, *pointed->place)))
        drawCard(canvas, screen, *pointed->place, reachable, scale);
    else if (pointed && pointed->count > 1) { // a group: its kind (or "things", several kinds) and count
        Place group{pointed->at};
        const std::string kind = pointed->kind < g_source.kinds.size() ? xm::tr(g_source.kinds[pointed->kind].label.c_str()) : xm::tr("Things to find");
        group.name = std::format("{} \xC3\x97{}", kind, pointed->count);
        drawNamed(canvas, screen, group, scale);
    }
    if (player)
        drawPlayer(canvas, screen, *player, index, scale);
    drawLayerName(canvas, index, scale);
    drawKeys(canvas, width, height, scale);
    drawFilters(canvas, width, height, scale, all);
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
    g_host = host;
    g_source = std::move(source);
    g_views.assign(g_source.layers.size(), View{});
    g_hidden.assign(g_source.kinds.size(), false);
    loadFilters();
    if (PwPage* page = host->canvasPage(parent, title.c_str(), draw, nav, nullptr))
        host->decorate(page, "map", "");
}

void sayGone(const std::string& name, bool gone)
{
    g_host->notify((gone ? xm::trf("Teleported: {}", name) : xm::trf("Could not go to {}", name)).c_str());
}

} // namespace mappage
