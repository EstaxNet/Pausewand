// The Overlay page: the mark lines' points around the player, where the camera sees them (overlay.hpp). Its rows and
// drawing are every engine's (overlay_screen); the points and the view are read here, through the engine's Source.

#include "overlay.hpp"

#include "overlay_alerts.hpp"
#include "overlay_screen.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace overlay {

void draw(PwCanvas* canvas); // below: the menu calls it at each frame

namespace {

using namespace std::chrono_literals;

const PwHost* g_host = nullptr;
Source g_source;
screen::Switches g_switches;

constexpr int kMinimumAtFirst = 1; // 25: a game's own manifest first marked from there

constexpr auto kPointsEvery = 500ms;  // the points read again
constexpr auto kIdle = 200ms;         // the overlay off, or no save: looked at again
constexpr long long kViewFreshMs = 1000; // a view older than this is not where the camera is (as draw judges it)
constexpr long long kStaleMs = 2000;  // points read longer ago say nothing to the sounds (a loading screen)
// The session's summary: two reads further apart than this (the overlay off, a loading screen), or a stride longer than
// this between them (a teleport, a fast travel), and what changed meanwhile is not the session's.
constexpr long long kFollowedMs = 2000;
constexpr double kStrideMetres = 25;
constexpr double kGoneMarginMetres = 10; // a point nearer the range's edge may only have been walked away from
// The route's goal reached: the camera this near across and up or down (it follows a few metres behind the character).
// shortcut: the camera, not the character (no character in the Source); a goal under a floor counts, if ever wrong add one.
constexpr double kReachedMetres = 6, kReachedHeight = 5;

std::mutex g_lock;
std::vector<Point> g_points;            // as last read
std::optional<View> g_view;             // as last read
std::atomic<long long> g_viewAt{0};     // when (ms): an old view (a loading screen) draws nothing
// Metres from the camera to the closest treasure and enemy at the last read, -1 for none; when they were read (ms).
std::atomic<float> g_treasureMetres{-1}, g_enemyMetres{-1};
std::atomic<long long> g_pointsAt{0};
std::atomic<bool> g_gameHides{false}; // the source's hides said so at the last read: nothing drawn
std::vector<int> g_done;  // per mark line: points gone while near (emptied, picked up, defeated), under g_lock
std::optional<mappage::Goal> g_goal; // the route's first stop, as last read, under g_lock
std::atomic<bool> g_guiding{false};  // a goal read: the overlay drawn for it, the overlay off too
double g_walked = 0;      // metres, under g_lock

long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A line's error said when it changes, not at each read; an empty text (the line worked) lets the next one be said.
void sayChanged(std::string& last, const std::string& text)
{
    if (text != last && !text.empty())
        g_source.say(text);
    last = text;
}

// A distance of the last read, or none (-1) when that read is old: the overlay off, a loading screen.
float fresh(const std::atomic<float>& metres)
{
    return nowMs() - g_pointsAt > kStaleMs ? -1.0f : metres.load();
}

// The session's summary, from two reads that follow each other: a point of a line read both times, near enough the first
// time, that is gone the second (a chest emptied, an item picked up, an enemy defeated) is done; and the way walked.
// Under g_lock.
void followSession(const std::vector<Point>& points, const std::vector<bool>& read, const View& view,
                   const std::string& asked)
{
    static std::vector<Point> before;
    static std::vector<bool> readBefore;
    static double here[3] = {};
    static long long at = 0;
    static std::string askedBefore; // the range and the minimum value: other ones leave out points that are still there
    const long long now = nowMs();
    const double stride = std::hypot(view.place[0] - here[0], view.place[1] - here[1]);
    if (at && now - at <= kFollowedMs && stride <= kStrideMetres && asked == askedBefore) {
        g_walked += stride;
        g_done.resize(g_source.marks.size());
        const double nearEnough = g_switches.rangeMetres() - kGoneMarginMetres;
        for (const Point& point : before) {
            // Near enough both before and now: one only walked or ridden away from leaves the range, it is not done.
            const auto from = [&point](const double* place) {
                return std::hypot(point.x - place[0], point.y - place[1], point.z - place[2]);
            };
            if (point.id.empty() || !read[point.line] || !readBefore[point.line] || from(here) > nearEnough ||
                from(view.place) > nearEnough)
                continue;
            const bool still = std::ranges::any_of(points, [&](const Point& p) { return p.line == point.line && p.id == point.id; });
            if (!still)
                ++g_done[point.line];
        }
    }
    before = points;
    askedBefore = asked;
    readBefore = read;
    std::copy(std::begin(view.place), std::end(view.place), here);
    at = now;
}

// The route's goal read again; reached by the camera of now, taken off the route.
void followGoal()
{
    auto goal = g_source.goal && g_source.ready() ? g_source.goal() : std::nullopt;
    std::optional<View> view;
    {
        std::lock_guard lock(g_lock);
        g_goal = goal;
        if (g_view && nowMs() - g_viewAt <= kViewFreshMs)
            view = g_view;
    }
    g_guiding = goal.has_value();
    if (goal && view && std::hypot(goal->x - view->place[0], goal->y - view->place[1]) <= kReachedMetres &&
        std::abs(goal->z - view->place[2]) <= kReachedHeight)
        g_source.reached(*goal);
}

// The points of the lines switched on, twice a second; the menu's overlay set while the page is on (or a goal guided to).
void readPoints()
{
    bool drawing = false;
    std::vector<std::string> lastError(g_source.marks.size());
    for (;;) {
        // Registered only once the save's loading is over: a first drawing before that (the game's main menu, its
        // loading screen) leaves the menu invisible for the session in one CryEngine game (CHANGELOG, known issues).
        const bool crosshair = g_source.crosshairOn && g_source.crosshairOn();
        followGoal();
        if (const bool wanted = (g_switches.marksWanted() || crosshair || g_guiding) && g_source.ready(); wanted != drawing) {
            drawing = wanted;
            g_host->overlay(drawing ? [](PwCanvas* canvas, void*) { draw(canvas); } : nullptr, nullptr);
        }
        if (drawing)
            g_gameHides = g_source.hides && g_source.hides(); // the game's photo mode, its pauses: nothing over them
        if (!drawing || !g_switches.marksWanted()) { // the overlay, radar and minimap all read the same lines; none on: nothing to read
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        std::vector<Point> points;
        std::vector<bool> read(g_source.marks.size()); // the lines that answered this time
        const double range = g_switches.rangeMetres();
        const int minimum = g_switches.minimumValue();
        for (std::size_t i = 0; i < g_source.marks.size(); ++i) {
            if (!g_switches.lineShown(i))
                continue;
            std::string error;
            if (g_source.points(i, range, minimum, points, error)) {
                sayChanged(lastError[i], "");
                read[i] = true;
            } else {
                sayChanged(lastError[i], "mark " + g_source.marks[i].label + ": " + error);
            }
        }
        float treasure = -1, enemy = -1; // for the sounds and the threat alert
        {
            std::lock_guard lock(g_lock);
            // Only from a view of now: an old one (its line failing through a load, a fast travel) would put the
            // points of the new place around the old one, every old point gone.
            if (g_view && nowMs() - g_viewAt <= kViewFreshMs) {
                followSession(points, read, *g_view, std::format("{} {}", range, minimum));
                for (const Point& point : points) {
                    const float metres = static_cast<float>(std::hypot(point.x - g_view->place[0], point.y - g_view->place[1], point.z - g_view->place[2]));
                    if (point.treasure && (treasure < 0 || metres < treasure))
                        treasure = metres;
                    if (point.hostile && (enemy < 0 || metres < enemy))
                        enemy = metres;
                }
            }
            g_points = std::move(points);
        }
        g_treasureMetres = treasure;
        g_enemyMetres = enemy;
        g_pointsAt = nowMs();
        std::this_thread::sleep_for(kPointsEvery);
    }
}

// The view, read again as soon as it comes back, so that the markers follow the camera: the source paces it (a Lua call
// waits for the game's update; a read in memory waits a few milliseconds of its own).
void readView()
{
    std::string lastError; // an empty overlay explained in the log
    const auto failed = [&](const std::string& error) {
        sayChanged(lastError, error);
        std::this_thread::sleep_for(kIdle);
    };
    for (;;) {
        if (!(g_switches.isOn() || g_switches.radarOn() || g_guiding) || !g_source.ready()) { // the radar needs the camera too
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        std::string error;
        const auto view = g_source.view(error);
        if (!view) {
            failed(error);
            continue;
        }
        sayChanged(lastError, "");
        std::lock_guard lock(g_lock);
        g_view = view;
        g_viewAt = nowMs();
    }
}

// The game shows its mouse cursor (its inventory, its map; or the player is in another window): no marks over it.
bool cursorShown()
{
    CURSORINFO cursor{sizeof(cursor)};
    // A game may hide it with SetCursor(NULL): still "showing", but no cursor.
    return GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) && cursor.hCursor;
}

// A point as the screen marks it: an enemy red, theft its color, else its line's; named by its title, else its line.
screen::Mark markOf(const Point& point)
{
    screen::Mark mark;
    mark.x = point.x, mark.y = point.y, mark.z = point.z;
    mark.line = point.line;
    mark.color = point.hostile ? screen::kHostileColor : point.stolen ? screen::kTheftColor : screen::lineColor(point.line);
    const Mark& line = g_source.marks[point.line];
    mark.icon = line.icon;
    mark.name = !point.title.empty() ? point.title : std::string(xm::tr(line.label.c_str()));
    mark.stolen = point.stolen;
    mark.locked = point.locked;
    mark.bar = point.bar;
    mark.posture = point.posture;
    return mark;
}

} // namespace

// At each frame the menu is closed: each point where the camera sees it, or the closest of its line as an arrow.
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

void draw(PwCanvas* canvas)
{
    if (cursorShown() || g_gameHides.load())
        return;
    if (g_source.crosshair && g_source.crosshair())
        drawCrosshair(canvas);
    if (g_switches.minimapOn() && g_source.ready()) {
        std::vector<std::pair<double, double>> enemies; // the lines' hostile points across the ground (z is their height)
        {
            const std::lock_guard lock(g_lock);
            if (nowMs() - g_pointsAt <= kViewFreshMs) // the worker reads the lines whenever any display (overlay/radar/minimap) is on
                for (const Point& point : g_points)
                    if (point.hostile)
                        enemies.emplace_back(point.x, point.y);
        }
        mappage::drawMinimap(canvas, g_switches.minimapZoomScale(), g_switches.sideCornerNow(), enemies);
    }
    const bool on = g_switches.isOn(), radar = g_switches.radarOn(), frameWanted = on || radar; // the overlay-screen frame (markers or radar) is wanted
    if (!(frameWanted || g_guiding) || nowMs() - g_viewAt > kViewFreshMs)
        return;
    std::vector<Point> points;
    std::optional<mappage::Goal> goal;
    View view{};
    screen::Frame frame;
    {
        std::lock_guard lock(g_lock);
        if (!g_view)
            return;
        if (frameWanted)
            points = g_points;
        goal = g_goal;
        view = *g_view;
        for (std::size_t l = 0; l < g_done.size(); ++l)
            frame.summary.push_back({g_source.marks[l].label, g_done[l], screen::lineColor(l)});
        frame.walkedMetres = g_walked;
    }
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    frame.camera = {{view.place[0], view.place[1], view.place[2]},
                    {view.ahead[0], view.ahead[1], view.ahead[2]},
                    {view.up[0], view.up[1], view.up[2]},
                    (height / 2.0) / std::tan(view.fov / 2.0)}; // the field of view is vertical
    std::copy(std::begin(view.place), std::end(view.place), frame.centre);
    frame.enemyMetres = fresh(g_enemyMetres);
    frame.widest = g_source.widest ? g_source.widest() : 0;
    frame.marks.reserve(points.size());
    for (const Point& point : points)
        frame.marks.push_back(markOf(point));
    if (goal)
        frame.marks.push_back(screen::goalMark(goal->x, goal->y, goal->z, goal->name, goal->count, g_source.marks.size()));
    if (frameWanted)
        screen::draw(*g_host, canvas, g_switches, std::move(frame), on); // radar on its own; the markers only when the overlay is on
    else if (g_guiding)
        screen::drawMarksOnly(*g_host, canvas, frame); // the route's goal with every display off but a route guided
}

void start(const PwHost* host, Source source)
{
    if (source.marks.empty() || !PW_HAS(host, overlay))
        return;
    g_host = host;
    g_source = std::move(source);
    const bool sounds = PW_HAS(host, tone);
    screen::Page page;
    for (const Mark& mark : g_source.marks)
        page.lines.push_back({mark.label, "Marked when it is near."});
    page.minimum = std::ranges::any_of(g_source.marks, &Mark::minimum);
    page.minimumAtFirst = kMinimumAtFirst;
    page.threat = page.detector = sounds;
    page.minimap = g_source.minimap && PW_HAS(host, canvasPage); // the map tab (and so the minimap) needs drawing pages
    screen::addPage(host, g_switches, page);
    if (sounds)
        // Quiet too while the game hides the overlay (its photo mode, its pauses).
        alerts::startSounds(host, {[] { return g_switches.detectorOn() && !g_gameHides.load(); },
                                   [] { return g_switches.threatOn() && !g_gameHides.load(); },
                                   [] { return fresh(g_treasureMetres); }, [] { return fresh(g_enemyMetres); }});
    std::thread(readPoints).detach();
    std::thread(readView).detach();
}

} // namespace overlay
