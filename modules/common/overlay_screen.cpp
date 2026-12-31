// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Overlay page's rows and drawing, shared by every engine's module (overlay_screen.hpp).

#include "overlay_screen.hpp"

#include "map_page.hpp"
#include "overlay_icons.hpp"
#include "overlay_rules.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <numeric>

namespace screen {
namespace {

constexpr std::array<const char*, 4> kRanges{"30 m", "50 m", "80 m", "120 m"};
constexpr std::array<double, 4> kRangeMetres{30, 50, 80, 120};
constexpr std::array<const char*, 3> kSideViews{"None", "Radar", "Minimap"};               // the corner map choice (SideView order)
constexpr std::array<const char*, 3> kMinimapZoomNames{"\u00d70.5", "\u00d71", "\u00d72"};  // shown as is (not translated)
constexpr std::array<double, 3> kMinimapZooms{0.5, 1, 2};                                  // times the minimap's usual reach
// In overlay::spotOf's order.
constexpr std::array<const char*, 6> kSideSpots{"Top right", "Top left", "Bottom right", "Bottom left", "Middle right", "Middle left"};
// One color per line, in the page's order (0xAABBGGRR).
constexpr std::array<std::uint32_t, 6> kLineColors{0xFF3FC8FF, 0xFF6BD96B, 0xFFFFB45A, 0xFFE070E0, 0xFF5A8CFF, 0xFFE0E0E0};
constexpr std::uint32_t kShade = 0x90101010;       // under a marker's ring: readable over any ground
constexpr std::uint32_t kMissingColor = 0xFF40D0FF; // gold
constexpr std::uint32_t kBarBack = 0xC0101010, kBarFill = 0xFF4040E0, kPostureFill = 0xFF40C8F0;
constexpr float kEdgePx = 40;          // nearer the screen's edge than this, a point counts as out of view
constexpr float kArrowInsetPx = 60;    // the arrows' ellipse, inside the screen's edge
constexpr double kNearMetres = 0.1;    // ahead of the camera by less: behind it, for the screen
constexpr double kTitleMetres = 15;    // nearer, every point says what it is; farther, only its line's closest
constexpr double kShrinkMetres = 60;   // a marker shrinks with distance, down to its smallest at this one

template <typename T>
T load(T& value)
{
    return std::atomic_ref(value).load(std::memory_order_relaxed);
}

// A choice's selected index, read thread-safely (the menu writes it) and kept within [0, count): the menu may write any.
int chosen(int& index, std::size_t count)
{
    return std::clamp(load(index), 0, static_cast<int>(count) - 1);
}

// The text under a marker: its distance; with its name (and value) when near or its line's closest; then its marks.
std::string labelOf(const Mark& mark, double distance, bool closest)
{
    std::string text = std::format("{:.0f} m", distance);
    if (closest || distance < kTitleMetres)
        text = mark.value > 0 ? std::format("{} · {}  {}", mark.name, mark.value, text)
                              : std::format("{}  {}", mark.name, text);
    if (mark.missing)
        text += std::string("  ") + xm::tr("Missing");
    if (mark.stolen)
        text += std::string("  ") + xm::tr("Theft");
    if (mark.locked)
        text += std::string("  ") + xm::tr("Locked");
    return text;
}

// The canvas, and the game's picture across it (left to right: all of it, or less between black bands).
struct Screen {
    float width, height, scale;
    float left = 0, right = 0;
};

// The canvas of `frame`: its picture narrowed to the frame's widest aspect.
Screen screenOf(const PwHost& host, PwCanvas* canvas, const Frame& frame)
{
    Screen screen{};
    host.canvasInfo(canvas, &screen.width, &screen.height, &screen.scale);
    const float picture = frame.widest > 0 ? std::min(screen.width, static_cast<float>(screen.height * frame.widest)) : screen.width;
    screen.left = (screen.width - picture) / 2, screen.right = screen.left + picture;
    return screen;
}

// Where the arrow of a point out of view goes: on an ellipse inside the picture, `inset` from its edge; its direction.
struct ArrowAt {
    float x, y, ca, sa;
};
ArrowAt arrowAt(double x, double y, double z, float inset, const Screen& screen)
{
    const double ax = z > kNearMetres ? x : (x == 0 ? 1.0 : x), ay = z > kNearMetres ? y : -std::abs(y) - 1.0;
    const double angle = std::atan2(-ay, ax);
    const float rx = (screen.right - screen.left) / 2.0f - inset, ry = screen.height / 2.0f - inset;
    const float ca = static_cast<float>(std::cos(angle)), sa = static_cast<float>(std::sin(angle));
    return {screen.width / 2.0f + ca * rx, screen.height / 2.0f + sa * ry, ca, sa};
}

// A point out of view, at (x right, y up, z ahead) in the camera's axes: an arrow on an ellipse inside the screen,
// pointing where to turn. Behind the camera, it points down (turn around) and keeps its side.
void drawArrow(const PwHost& host, PwCanvas* canvas, double x, double y, double z, std::uint32_t color, const Screen& screen)
{
    const float scale = screen.scale;
    const auto [px, py, ca, sa] = arrowAt(x, y, z, kArrowInsetPx * scale, screen);
    const float s = 11.0f * scale;
    host.drawLine(canvas, px + ca * s, py + sa * s, px - ca * s - sa * s, py - sa * s + ca * s, color, 3.0f * scale);
    host.drawLine(canvas, px + ca * s, py + sa * s, px - ca * s + sa * s, py - sa * s - ca * s, color, 3.0f * scale);
}

// The route's goal out of view: apart from the overlay's chevrons, a dark disc ringed in its colour with a bold
// arrowhead pointing where to turn, its distance under it.
void drawGoalArrow(const PwHost& host, PwCanvas* canvas, double x, double y, double z, double distance, std::uint32_t color, const Screen& screen)
{
    constexpr float kDisc = 17, kInset = 46, kHead = 9, kText = 14;
    constexpr std::uint32_t kDiscShade = 0xD0141414;
    const float scale = screen.scale;
    const auto [px, py, ca, sa] = arrowAt(x, y, z, kInset * scale, screen);
    host.drawCircle(canvas, px, py, kDisc * scale, kDiscShade, 0);
    host.drawCircle(canvas, px, py, kDisc * scale, color, 2.5f * scale);
    const float h = kHead * scale; // the head: its tip toward the goal, its two sides back from it
    const float tipX = px + ca * h, tipY = py + sa * h;
    for (const float side : {-1.0f, 1.0f}) {
        const float baseX = px - ca * h * 0.6f - side * sa * h, baseY = py - sa * h * 0.6f + side * ca * h;
        host.drawLine(canvas, baseX, baseY, tipX, tipY, color, 4.5f * scale);
    }
    host.drawText(canvas, px, py + (kDisc + 3) * scale, std::format("{:.0f} m", distance).c_str(), color, kText * scale, 1);
}

// A point in view, at (sx, sy): its icon (smaller far away), with its ring, health bar and padlock when it has them,
// and its label under it.
void drawMarker(const PwHost& host, PwCanvas* canvas, const Mark& mark, double distance, float sx, float sy, bool closest,
                float scale)
{
    const float shrink = 1.0f - static_cast<float>(distance / kShrinkMetres);
    const float r = std::clamp(14.0f * scale * shrink, 8.0f * scale, 14.0f * scale);
    icons::draw(host, canvas, mark.icon, sx, sy, r, mark.color, kShade, scale);
    if (mark.missing)
        host.drawCircle(canvas, sx, sy, r * 1.45f, kMissingColor, 2.0f * scale);
    if (mark.goal) // the route's: ringed in its colour, apart from the overlay's marks
        host.drawCircle(canvas, sx, sy, r * 1.45f, mark.color, 2.5f * scale);
    if (mark.bar >= 0) { // a health bar over the marker, the posture's thinner one right under it
        const float w = 40.0f * scale, left = sx - w / 2;
        const auto bar = [&](float top, float h, float fill, std::uint32_t color, float rounding) {
            host.drawRect(canvas, left, top, left + w, top + h, kBarBack, rounding, 0.0f);
            host.drawRect(canvas, left, top, left + w * fill, top + h, color, rounding, 0.0f);
        };
        const float h = 5.0f * scale, top = sy - r - 9.0f * scale;
        bar(top, h, mark.bar, kBarFill, 2.0f * scale);
        if (mark.posture >= 0)
            bar(top + h + 1.0f * scale, 3.0f * scale, mark.posture, kPostureFill, 1.0f * scale);
    }
    if (mark.locked) { // a small padlock at the icon's lower right
        const float px = sx + r * 0.95f, py = sy + r * 0.75f, k = r * 0.45f;
        host.drawRect(canvas, px - k, py - k * 0.2f, px + k, py + k, mark.color, 1.0f * scale, 0.0f);
        host.drawCircle(canvas, px, py - k * 0.35f, k * 0.6f, mark.color, 1.5f * scale);
    }
    const std::string label = labelOf(mark, distance, closest);
    host.drawText(canvas, sx, sy + r * 1.15f + 4.0f * scale, label.c_str(), mark.color, 15.0f * scale, 1);
}

// A mark in the camera's axes (x right, y up, z ahead), where it lands on the screen, and whether it is in view.
struct Seen {
    double x, y, z, distance;
    float sx, sy;
    bool inView;
};

// Its distance from `centre` (the player): the one its line's range and the sounds count, not the camera's.
Seen seenBy(const Camera& camera, const double (&right)[3], const double (&centre)[3], const Mark& mark, const Screen& screen)
{
    const float width = screen.width, height = screen.height, scale = screen.scale;
    const float edge = kEdgePx * scale;
    const double d[3] = {mark.x - camera.place[0], mark.y - camera.place[1], mark.z - camera.place[2]};
    const double x = d[0] * right[0] + d[1] * right[1] + d[2] * right[2];
    const double y = d[0] * camera.up[0] + d[1] * camera.up[1] + d[2] * camera.up[2];
    const double z = d[0] * camera.ahead[0] + d[1] * camera.ahead[1] + d[2] * camera.ahead[2];
    const float sx = static_cast<float>(width / 2.0 + x / std::max(z, kNearMetres) * camera.focal);
    const float sy = static_cast<float>(height / 2.0 - y / std::max(z, kNearMetres) * camera.focal);
    const bool inView = z > kNearMetres && sx > screen.left + edge && sx < screen.right - edge && sy > edge && sy < height - edge;
    return {x, y, z, std::hypot(mark.x - centre[0], mark.y - centre[1], mark.z - centre[2]), sx, sy, inView};
}

// The camera's right: ahead x up, or up x ahead where the world's axes turn the other way.
void rightOf(const Camera& camera, double (&right)[3])
{
    const double* f = camera.ahead;
    const double* u = camera.up;
    const double sign = camera.leftHanded ? -1.0 : 1.0;
    right[0] = sign * (f[1] * u[2] - f[2] * u[1]);
    right[1] = sign * (f[2] * u[0] - f[0] * u[2]);
    right[2] = sign * (f[0] * u[1] - f[1] * u[0]);
}

// The radar counts in Unreal's axes (its y to the right of x): other ones' given mirrored, y and the heading both
// turned over, so that its right is the screen's right again.
void drawRadarOf(const PwHost& host, PwCanvas* canvas, const Frame& frame, double range, const Screen& screen, int corner)
{
    const double sign = frame.camera.leftHanded ? -1.0 : 1.0;
    std::vector<alerts::RadarDot> dots;
    dots.reserve(frame.marks.size());
    for (const Mark& mark : frame.marks)
        dots.push_back({mark.x - frame.centre[0], -sign * (mark.y - frame.centre[1]), mark.color, mark.pinned});
    const double heading = -sign * std::atan2(frame.camera.ahead[1], frame.camera.ahead[0]);
    alerts::drawRadar(host, canvas, dots, heading, range, screen.width, screen.height, screen.scale, corner);
}

// Each mark where the camera sees it; per line, the closest out of view as an arrow (with `arrows`, the map's always).
void drawMarks(const PwHost& host, PwCanvas* canvas, const Frame& frame, bool arrows, const Screen& screen)
{
    const std::vector<Mark>& marks = frame.marks;
    double right[3];
    rightOf(frame.camera, right);
    std::vector<Seen> seen;
    seen.reserve(marks.size());
    for (const Mark& mark : marks)
        seen.push_back(seenBy(frame.camera, right, frame.centre, mark, screen));
    // Per line: its closest mark in view gets the label, its closest out of view the one arrow.
    std::size_t lines = 0;
    for (const Mark& mark : marks)
        lines = std::max(lines, mark.line + 1);
    std::vector<std::ptrdiff_t> closest(lines, -1), closestHidden(lines, -1);
    for (std::size_t i = 0; i < marks.size(); ++i) {
        auto& best = seen[i].inView ? closest[marks[i].line] : closestHidden[marks[i].line];
        if (best < 0 || seen[i].distance < seen[static_cast<std::size_t>(best)].distance)
            best = static_cast<std::ptrdiff_t>(i);
    }
    // Far ones first: the near ones drawn over them.
    std::vector<std::size_t> order(marks.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return seen[a].distance > seen[b].distance; });
    for (const std::size_t i : order) {
        const Seen& s = seen[i];
        const Mark& mark = marks[i];
        const auto at = static_cast<std::ptrdiff_t>(i);
        if (s.inView)
            drawMarker(host, canvas, mark, s.distance, s.sx, s.sy, closest[mark.line] == at, screen.scale);
        else if (mark.goal)
            drawGoalArrow(host, canvas, s.x, s.y, s.z, s.distance, mark.color, screen);
        else if ((arrows || mark.pinned) && closestHidden[mark.line] == at)
            drawArrow(host, canvas, s.x, s.y, s.z, mark.color, screen); // the map's: where to go, always
    }
}

} // namespace

bool Switches::isOn()
{
    return load(on);
}

bool Switches::minimapOn()
{
    return load(sideView) == kSideMinimap;
}

bool Switches::radarOn()
{
    return load(sideView) == kSideRadar;
}

bool Switches::marksWanted() // the overlay, radar or minimap: any one wants the lines' points
{
    return load(on) || load(sideView) != kSideNone;
}

bool Switches::lineShown(std::size_t line)
{
    return shown && load(shown[line]);
}

bool Switches::detectorOn()
{
    return load(on) && load(detector);
}

bool Switches::threatOn()
{
    return load(on) && load(threat);
}

double Switches::rangeMetres()
{
    return kRangeMetres[static_cast<std::size_t>(chosen(range, kRangeMetres.size()))];
}

int Switches::minimumValue()
{
    using alerts::kMinimumValues;
    return kMinimumValues[static_cast<std::size_t>(chosen(minimum, kMinimumValues.size()))];
}

double Switches::minimapZoomScale()
{
    return kMinimapZooms[static_cast<std::size_t>(chosen(minimapZoom, kMinimapZooms.size()))];
}

int Switches::sideSpotNow()
{
    return chosen(sideSpot, kSideSpots.size());
}

std::uint32_t lineColor(std::size_t line)
{
    return kLineColors[line % kLineColors.size()];
}

void addPage(const PwHost* host, Switches& switches, const Page& page)
{
    PwPage* rows = host->page(host->root, "Overlay");
    host->decorate(rows, "radar", "Marks around you, menu closed"); // translated when drawn: follows a change of language
    host->toggle(rows, "Show the overlay", &switches.on);
    host->describe(rows, "Markers over what is switched on below, while the menu is closed.");
    // The corner map: a radar or a minimap, one at a time (both show your surroundings). Without a game map, only the radar.
    const int views = page.minimap ? static_cast<int>(kSideViews.size()) : kSideRadar + 1;
    host->choice(rows, "Radar / minimap", &switches.sideView, kSideViews.data(), views);
    host->describe(rows, "A small map of your surroundings at the edge of the screen: a radar (the view's direction up), or the game's own map (minimap, centred on you).");
    host->choice(rows, "Range", &switches.range, kRanges.data(), static_cast<int>(kRanges.size()));
    host->describe(rows, "How far around you things are marked.");
    if (page.minimap) {
        host->choice(rows, "Minimap zoom", &switches.minimapZoom, kMinimapZoomNames.data(), static_cast<int>(kMinimapZoomNames.size()));
        host->describe(rows, "How close the minimap zooms in (minimap only).");
    }
    host->choice(rows, "Position", &switches.sideSpot, kSideSpots.data(), static_cast<int>(kSideSpots.size()));
    host->describe(rows, "Where on the screen the radar or minimap sits.");
    if (page.minimum) {
        switches.minimum = page.minimumAtFirst;
        const int count = static_cast<int>(alerts::kMinimums.size());
        host->choice(rows, "Minimum value", &switches.minimum, alerts::kMinimums.data(), count);
        host->describe(rows, "Items worth less are not marked.");
    }
    switches.shown = std::make_unique<bool[]>(page.lines.size());
    for (std::size_t i = 0; i < page.lines.size(); ++i) {
        if (page.lines[i].label.empty())
            continue; // no switch: never shown
        switches.shown[i] = page.lines[i].onAtFirst;
        host->toggle(rows, page.lines[i].label.c_str(), &switches.shown[i]);
        host->describe(rows, page.lines[i].description.c_str());
    }
    for (const Extra& extra : page.extras) {
        host->toggle(rows, extra.label, extra.value);
        host->describe(rows, extra.description);
    }
    if (page.threat) {
        host->toggle(rows, "Threat alert", &switches.threat);
        host->describe(rows, "An enemy within 20 m: two low beeps and a red warning at the top of the screen.");
    }
    host->toggle(rows, "Session summary", &switches.summary);
    host->describe(rows, "What you emptied, gathered and defeated while the overlay was on, and how far you walked.");
    host->toggle(rows, "Arrows at the screen's edge", &switches.arrows);
    host->describe(rows, "What is out of view shows as an arrow, where to turn.");
    if (page.detector) {
        host->toggle(rows, "Treasure detector", &switches.detector);
        host->describe(rows, "Beeps faster and higher as you near the closest treasure, within 30 m.");
    }
}

void draw(const PwHost& host, PwCanvas* canvas, Switches& switches, Frame frame, bool overlayOn)
{
    const Screen screen = screenOf(host, canvas, frame);
    const bool radar = switches.radarOn();
    const int spot = switches.sideSpotNow();
    if (radar)
        drawRadarOf(host, canvas, frame, switches.rangeMetres(), screen, spot);
    if (!overlayOn) // the radar stands on its own; the overlay's markers, summary and threat need the overlay on
        return;
    if (load(switches.summary)) {
        // The minimap at the top left ends above the summary: only the one at the middle is in its way.
        const bool minimap = switches.minimapOn() && overlay::spotOf(spot).row == overlay::Row::Middle;
        const float side = radar ? 2 * alerts::kRadarPx : minimap ? mappage::kMiniSide : 0;
        alerts::drawSummary(host, canvas, frame.summary, frame.walkedMetres, alerts::summaryTop(spot, side, screen.height, screen.scale), screen.scale);
    }
    if (load(switches.threat))
        alerts::drawThreat(host, canvas, frame.enemyMetres, screen.width, screen.height, screen.scale);
    drawMarks(host, canvas, frame, load(switches.arrows), screen);
}

Mark goalMark(double x, double y, double z, const std::string& name, std::size_t count, std::size_t line)
{
    Mark mark;
    mark.x = x, mark.y = y, mark.z = z;
    mark.line = line;
    mark.color = mappage::kRouteColour;
    mark.icon = "pin";
    mark.name = count > 1 ? std::format("{} (+{})", name, count - 1) : name;
    mark.pinned = mark.goal = true;
    return mark;
}

void drawMarksOnly(const PwHost& host, PwCanvas* canvas, const Frame& frame)
{
    const Screen screen = screenOf(host, canvas, frame);
    drawMarks(host, canvas, frame, false, screen);
}

} // namespace screen
