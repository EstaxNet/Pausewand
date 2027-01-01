// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Overlay page: the mark lines' points around the player, where the camera sees them (overlay.hpp). Its rows and
// drawing are every engine's (overlay_screen); the points and the view are read here, through the engine's Source.

#include "overlay.hpp"

#include "clock.hpp"
#include "map_page.hpp"
#include "overlay_alerts.hpp"
#include "title_state.hpp"
#include "core/i18n.hpp"
#include "module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace overlay {

void draw(PwCanvas* canvas); // below: the menu calls it at each frame

namespace {

using namespace std::chrono_literals;

using xm::modules::g_host;
using xm::modules::sayChanged;
Source g_source;
screen::Switches g_switches;

constexpr auto kIdle = 200ms;         // the overlay off, or no save: looked at again
constexpr long long kViewFreshMs = 1000; // a view older than this is not where the camera is (as draw judges it)
// The route's goal reached: the character this near across, and up or down; or the camera, which follows a few metres
// behind it, when the kit does not say where the character is.
// shortcut: a goal under a floor counts, if ever wrong a kit gives the character's place.
constexpr double kReachedMetres = 4, kReachedByCameraMetres = 6, kReachedHeight = 5;

std::mutex g_lock; // guards what follows, to g_session
std::vector<Point> g_points;            // as last read
std::optional<View> g_view;             // as last read (Source::viewAtDraw: unused)
std::optional<Place> g_here; // the character, as last read; none: the camera's place is taken
std::uintptr_t g_hereAt = 0; // under g_lock: Look::hereAt
std::optional<mappage::Goal> g_goal;    // the route's first stop, as last read
Session g_session;
std::atomic<long long> g_viewAt{0};     // when (ms): an old view (a loading screen) draws nothing
// Metres to the closest treasure and enemy at the last read, -1 for none; when they were read (ms).
std::atomic<float> g_treasureMetres{-1}, g_enemyMetres{-1};
std::atomic<long long> g_pointsAt{0};
std::atomic<bool> g_playing{false};    // Source::ready said so at the last turn
std::atomic<bool> g_gameHides{false};  // Source::hides said so at the last turn
std::atomic<bool> g_guiding{false};    // a goal read: the overlay drawn for it, the overlay off too
std::atomic<bool> g_looking{false};    // a look asked, not answered yet

using xm::modules::nowMs;

// Whether the last read of the points is recent enough to say where things are.
bool pointsFresh()
{
    return nowMs() - g_pointsAt <= g_source.fresh.count();
}

// A distance of the last read, or none (-1) when that read is old: the overlay off, a loading screen.
float fresh(const std::atomic<float>& metres)
{
    return pointsFresh() ? metres.load() : -1.0f;
}

// The game shows its mouse cursor (its inventory, its map; or the player is in another window): no marks over it.
bool cursorShown()
{
    CURSORINFO cursor{sizeof(cursor)};
    // A game may hide it with SetCursor(NULL): still "showing", but no cursor.
    return GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) && cursor.hCursor;
}

// Whether the overlay may be drawn and heard now (mayShow): the one test of everything it shows. Any thread, quick.
bool mayShowNow()
{
    return mayShow({.atTitle = xm::modules::g_titleShown,
                    .playing = g_playing,
                    .hidden = g_gameHides || (g_source.hidesNow && g_source.hidesNow()),
                    .cursor = g_source.windowsCursorHides && cursorShown()});
}

// The camera now, none when it cannot be told (a loading screen).
std::optional<View> viewNow()
{
    if (g_source.viewAtDraw) {
        if (!pointsFresh()) // no look answered lately (no character): the camera it found may be freed
            return std::nullopt;
        std::string ignored; // at each frame: the log would fill
        return g_source.view(ignored);
    }
    const std::lock_guard lock(g_lock);
    return nowMs() - g_viewAt <= kViewFreshMs ? g_view : std::nullopt;
}

// The character's place as a view tells it.
Place characterOf(const View& view)
{
    return view.here.value_or(std::to_array(view.place));
}

// The character's place by the view of now, when the kit does not say where they are. Only from a view of now: an
// old one (a load, a fast travel) would put the new place's points around it.
std::optional<Place> placeByView()
{
    const auto view = viewNow();
    return view ? std::optional(characterOf(*view)) : std::nullopt;
}

// The route's goal read again; reached, taken off the route.
void followGoal()
{
    const auto goal = g_playing ? mappage::goal() : std::nullopt;
    std::optional<Place> here;
    {
        const std::lock_guard lock(g_lock);
        g_goal = goal;
        if (pointsFresh())
            here = g_here;
    }
    g_guiding = goal.has_value();
    if (!goal)
        return;
    const double within = here ? kReachedMetres : kReachedByCameraMetres;
    if (!here)
        here = placeByView();
    if (here && std::hypot(goal->x - (*here)[0], goal->y - (*here)[1]) <= within && std::abs(goal->z - (*here)[2]) <= kReachedHeight)
        mappage::reached(*goal);
}

// What a look found, kept for the drawing and the sounds, its enemies given to the minimap. The thread it was read on.
void take(const Asked& asked, Look look)
{
    const std::vector<Point> read = look.points; // the session's: a thing without a place this time is still there
    std::erase_if(look.points, std::not_fn(placed));
    const auto centre = look.here ? look.here : placeByView();
    const auto nearest = [&](bool Point::*kind) { // metres to the closest of a kind, -1 none
        float best = -1;
        for (const Point& point : look.points)
            if (const float metres = centre ? static_cast<float>(metresFrom(*centre, point)) : -1; point.*kind && (best < 0 || metres < best))
                best = metres;
        return best;
    };
    const float treasure = nearest(&Point::treasure), enemy = nearest(&Point::hostile);
    std::vector<Place> foes;
    for (const Point& point : look.points)
        if (point.hostile)
            foes.push_back({point.x, point.y, point.z});
    mappage::foes(std::move(foes));
    const std::lock_guard lock(g_lock);
    if (asked.points && centre)
        g_session.next({read, look.read, *centre, asked.range, asked.minimum, nowMs(), look.done});
    g_points = std::move(look.points);
    g_here = look.here;
    g_hereAt = look.hereAt;
    g_treasureMetres = treasure;
    g_enemyMetres = enemy;
    g_pointsAt = nowMs(); // last: a fresh time never shows the last world's
}

// Every line asked, one after the other (Source::points). A thing an earlier line marks is left to it (a boss among the
// enemies).
Look lookByLine(const Asked& asked, std::vector<std::string>& lastError)
{
    Look look;
    look.read.resize(g_source.marks.size());
    std::unordered_set<std::string> marked;
    const std::vector<bool> lines = linesToAsk(asked.lines, g_source.marks);
    bool enemiesKnown = true; // a +hostile line not read: no passer-by this time, one of them may be an enemy
    for (std::size_t i = 0; i < g_source.marks.size(); ++i) {
        const xm::syntax::MarkSide& side = g_source.marks[i].side;
        if (!lines[i] || (side.neutral && !enemiesKnown))
            continue;
        std::string error;
        const auto before = static_cast<std::ptrdiff_t>(look.points.size());
        look.read[i] = g_source.points(i, asked.range, asked.minimum, look.points, error);
        enemiesKnown = enemiesKnown && (look.read[i] || !side.hostile);
        const auto again = std::ranges::remove_if(look.points.begin() + before, look.points.end(),
                                                  [&](const Point& point) { return !point.id.empty() && marked.contains(point.id); });
        look.points.erase(again.begin(), again.end());
        for (auto point = look.points.begin() + before; point != look.points.end(); ++point) {
            marked.insert(point->id);
            if (side.peaceful())
                point->countedWithin = kNeverCounted;
        }
        sayChanged(lastError[i], look.read[i] ? "" : "mark " + g_source.marks[i].label + ": " + error);
        if (!asked.lines[i]) { // asked for its ids alone
            look.points.erase(look.points.begin() + before, look.points.end());
            look.read[i] = false;
        }
    }
    return look;
}

// What the page's switches ask of a look now.
Asked askedNow()
{
    Asked asked{.points = g_switches.marksWanted(), .range = g_switches.rangeMetres(), .minimum = g_switches.minimumValue()};
    for (std::size_t i = 0; i < g_source.marks.size(); ++i)
        asked.lines.push_back(asked.points && g_switches.lineShown(i));
    return asked;
}

// The points of the lines switched on, read again and again; the menu's overlay set while something of it is wanted.
void readPoints()
{
    bool drawing = false;
    std::vector<std::string> lastError(g_source.marks.size());
    for (;;) {
        g_playing = !xm::modules::g_titleShown && g_source.ready();
        const bool crosshair = g_source.crosshairOn && g_source.crosshairOn();
        followGoal();
        // Registered only once the save's loading is over: a first drawing before that (the game's main menu, its
        // loading screen) leaves the menu invisible for the session in one CryEngine game (CHANGELOG, known issues).
        if (const bool wanted = (g_switches.marksWanted() || crosshair || g_guiding) && g_playing; wanted != drawing) {
            drawing = wanted;
            g_host->overlay(drawing ? [](PwCanvas* canvas, void*) { draw(canvas); } : nullptr, nullptr);
        }
        if (drawing)
            g_gameHides = g_source.hides && g_source.hides(); // the game's photo mode, its pauses: nothing over them
        // The overlay, radar and minimap all read the same lines; none on, a route needs the character alone, which only
        // a kit's own look gives.
        const Asked asked = askedNow();
        if (!drawing || !(asked.points || (g_source.look && g_guiding))) {
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        if (!g_source.look)
            take(asked, lookByLine(asked, lastError));
        else if (!g_looking.exchange(true))
            g_source.look(asked, [asked](std::optional<Look> look) {
                if (look)
                    take(asked, std::move(*look));
                g_looking = false;
            });
        std::this_thread::sleep_for(g_source.every);
    }
}

// The view, read again as soon as it comes back, so that the markers follow the camera: the source paces it (a Lua call
// waits for the game's update; a read in memory waits a few milliseconds of its own).
void readView()
{
    std::string lastError; // an empty overlay explained in the log
    for (;;) {
        if (!(g_switches.isOn() || g_switches.radarOn() || g_guiding) || !g_playing) { // the radar needs the camera too
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        std::string error;
        const auto view = g_source.view(error);
        sayChanged(lastError, view ? "" : error);
        if (!view) {
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        std::lock_guard lock(g_lock);
        g_view = view;
        g_viewAt = nowMs();
    }
}

// A line's color: what its points are to the player, else the page's order's.
std::uint32_t colorOfLine(std::size_t line)
{
    const xm::syntax::MarkSide side = line < g_source.marks.size() ? g_source.marks[line].side : xm::syntax::MarkSide{};
    return side.neutral ? screen::kNeutralColor : side.ally ? screen::kFriendColor : screen::lineColor(line);
}

// A point's color: its own, an enemy's, theft's, else its line's.
std::uint32_t colorOf(const Point& point)
{
    if (point.color)
        return point.color;
    if (point.hostile)
        return screen::kHostileColor;
    return point.stolen ? screen::kTheftColor : colorOfLine(point.line);
}

// Where something the last look saw at `seen` is at this frame (placeAtFrame), by what the kit reads at Point::placeAt.
Place placeNow(const Place& seen, std::uintptr_t placeAt)
{
    return placeAtFrame(seen, placeAt && g_source.placeNow ? g_source.placeNow(placeAt) : std::nullopt);
}

// A point as the screen marks it, named by its title, else its line.
screen::Mark markOf(const Point& point)
{
    screen::Mark mark;
    const Place at = placeNow({point.x, point.y, point.z}, point.placeAt);
    mark.x = at[0], mark.y = at[1], mark.z = at[2];
    mark.line = point.line;
    mark.color = colorOf(point);
    const bool ofLine = point.line < g_source.marks.size(); // else the map's marker, titled
    mark.icon = ofLine ? g_source.marks[point.line].icon : "pin";
    mark.name = !point.title.empty() || !ofLine ? point.title : std::string(xm::tr(g_source.marks[point.line].label.c_str()));
    mark.value = point.value;
    mark.missing = point.missing;
    mark.pinned = point.pinned;
    mark.stolen = point.stolen;
    mark.locked = point.locked;
    mark.bar = point.bar;
    mark.posture = point.posture;
    return mark;
}

// A crosshair at the screen's centre: a dot in a dark ring, readable on light and dark ground.
void drawCrosshair(PwCanvas* canvas)
{
    constexpr float kDot = 2.5f, kRing = 4.0f, kRingWeight = 1.5f;
    constexpr std::uint32_t kLight = 0xE6FFFFFF, kDark = 0x99000000; // ABGR: white, mostly opaque; black, half
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    g_host->drawCircle(canvas, width / 2, height / 2, kRing * scale, kDark, kRingWeight * scale);
    g_host->drawCircle(canvas, width / 2, height / 2, kDot * scale, kLight, 0);
}

// The camera as the screen needs it: its focal length in pixels.
screen::Camera cameraOf(const View& view, float width, float height)
{
    return {{view.place[0], view.place[1], view.place[2]},
            {view.ahead[0], view.ahead[1], view.ahead[2]},
            {view.up[0], view.up[1], view.up[2]},
            ((view.wide ? width : height) / 2.0) / std::tan(view.fov / 2.0),
            view.leftHanded};
}

// What the screen draws at this frame: the camera, the marks (the route's goal alone without `withPoints`), the session.
screen::Frame frameOf(const View& view, float width, float height, bool withPoints)
{
    screen::Frame frame;
    frame.camera = cameraOf(view, width, height);
    std::ranges::copy(characterOf(view), frame.centre);
    frame.enemyMetres = fresh(g_enemyMetres);
    frame.widest = g_source.widest ? g_source.widest() : 0;
    const std::lock_guard lock(g_lock);
    if (pointsFresh()) {
        if (g_here)
            std::ranges::copy(placeNow(*g_here, g_hereAt), frame.centre); // as the marks
        if (withPoints)
            for (const Point& point : g_points)
                frame.marks.push_back(markOf(point));
    }
    if (g_goal) // a line of its own, past the map marker's
        frame.marks.push_back(screen::goalMark(g_goal->x, g_goal->y, g_goal->z, g_goal->name, g_goal->count, g_source.marks.size() + 1));
    for (std::size_t l = 0; l < g_session.done().size(); ++l)
        frame.summary.push_back({g_source.marks[l].label, g_session.done()[l], colorOfLine(l)});
    frame.walkedMetres = g_session.walked();
    return frame;
}

} // namespace

// At each frame the menu is closed: each point where the camera sees it, or the closest of its line as an arrow.
void draw(PwCanvas* canvas)
{
    if (!mayShowNow())
        return;
    if (g_source.crosshair && g_source.crosshair())
        drawCrosshair(canvas);
    if (g_switches.minimapOn())
        mappage::drawMinimap(canvas, g_switches.minimapZoomScale(), g_switches.sideSpotNow(), pointsFresh());
    const bool on = g_switches.isOn(), frameWanted = on || g_switches.radarOn(); // the markers or the radar
    const auto view = frameWanted || g_guiding ? viewNow() : std::nullopt;
    if (!view)
        return;
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    screen::Frame frame = frameOf(*view, width, height, frameWanted);
    if (frameWanted)
        screen::draw(*g_host, canvas, g_switches, std::move(frame), on); // radar on its own; the markers only when the overlay is on
    else
        screen::drawMarksOnly(*g_host, canvas, frame); // the route's goal with every display off but a route guided
}

void start(const PwHost* host, Source source)
{
    if (source.marks.empty() || !PW_HAS(host, overlay))
        return;
    g_source = std::move(source);
    const bool sounds = PW_HAS(host, tone);
    screen::Page page;
    for (const Mark& mark : g_source.marks)
        page.lines.push_back(mark.mapOnly ? screen::Line{} : screen::Line{mark.label, mark.description, !mark.side.neutral});
    page.extras = g_source.extras;
    page.minimum = std::ranges::any_of(g_source.marks, &Mark::minimum);
    page.minimumAtFirst = g_source.minimumAtFirst;
    page.threat = sounds && g_source.threat;
    page.detector = sounds;
    page.minimap = g_source.minimap && PW_HAS(host, canvasPage); // the map tab (and so the minimap) needs drawing pages
    screen::addPage(host, g_switches, page);
    if (sounds)
        alerts::startSounds(host, {[] { return g_switches.detectorOn() && mayShowNow(); }, [] { return g_switches.threatOn() && mayShowNow(); },
                                   [] { return fresh(g_treasureMetres); }, [] { return fresh(g_enemyMetres); }});
    std::thread(readPoints).detach();
    if (!g_source.viewAtDraw)
        std::thread(readView).detach();
}

} // namespace overlay
