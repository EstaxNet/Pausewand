// The Overlay page of a CryEngine game: the mark lines' points around the player, where the camera sees them.

#include "overlay.hpp"

#include "../unreal_values/overlay_alerts.hpp"
#include "../unreal_values/overlay_icons.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

namespace cryoverlay {

void draw(PwCanvas* canvas); // below: the menu calls it at each frame

namespace {

using namespace std::chrono_literals;

const PwHost* g_host = nullptr;
const xm::cry::Manifest* g_manifest = nullptr;
Calls g_calls;

constexpr std::array<const char*, 4> kRanges{"30 m", "50 m", "80 m", "120 m"};
constexpr std::array<int, 4> kRangeMetres{30, 50, 80, 120};
constexpr int kRangeAtFirst = 1; // 50 m

constexpr int kMinimumAtFirst = 1; // 25: a game's own manifest first marked from there

bool g_on = false;
int g_range = kRangeAtFirst;
int g_minimum = kMinimumAtFirst;
bool g_arrows = true;
bool g_threat = false; // "Threat alert"
bool g_radar = false;
bool g_sound = false;  // "Treasure detector"
bool g_summary = false; // "Session summary"
std::unique_ptr<bool[]> g_shown; // one per mark line

constexpr auto kPointsEvery = 500ms;  // the points read again
constexpr auto kIdle = 200ms;         // the overlay off, or no save: looked at again
constexpr long long kViewFreshMs = 1000; // a view older than this is not where the camera is (as draw judges it)
constexpr long long kStaleMs = 2000;  // points read longer ago say nothing to the sounds (a loading screen)
// The session's summary: two reads further apart than this (the overlay off, a loading screen), or a stride longer than
// this between them (a teleport, a fast travel), and what changed meanwhile is not the session's.
constexpr long long kFollowedMs = 2000;
constexpr double kStrideMetres = 25;
constexpr double kGoneMarginMetres = 10; // a point nearer the range's edge may only have been walked away from
constexpr double kTitleMetres = 10;   // nearer, a point says what it is, not only how far
constexpr double kShrinkMetres = 60;  // the markers' size falls to its least at this distance
constexpr float kEdgePx = 40;         // a point this close to the edge counts as out of view
constexpr double kNearMetres = 0.1;   // ahead of the camera by less: behind it, for the screen
constexpr float kArrowInsetPx = 60;
constexpr std::uint32_t kShade = 0xA0000000;
constexpr std::uint32_t kTheftColor = 0xFF4040E0;
constexpr std::uint32_t kHostileColor = 0xFF3030FF; // an enemy: red, whatever its line's color
// One color per line, in order (0xAABBGGRR).
constexpr std::array<std::uint32_t, 6> kLineColors{0xFF4AA2C9, 0xFF6FD18F, 0xFFFFC46A, 0xFFE09BC4, 0xFF7AB8FF, 0xFFD0D0D0};

struct Point {
    double x = 0, y = 0, z = 0;
    std::string title;
    std::string id; // the game's own, when the line gives one: the same thing from one read to the next
    std::size_t line = 0;
    bool stolen = false, locked = false, hostile = false, treasure = false;
};

std::mutex g_lock;
std::vector<Point> g_points;            // as last read
std::optional<xm::cry::View> g_view;    // as last read
std::atomic<long long> g_viewAt{0};     // when (ms): an old view (a loading screen) draws nothing
// Metres from the camera to the closest treasure and enemy at the last read, -1 for none; when they were read (ms).
std::atomic<float> g_treasureMetres{-1}, g_enemyMetres{-1};
std::atomic<long long> g_pointsAt{0};
std::atomic<bool> g_gameHides{false}; // the overlayhide line said so at the last read: nothing drawn
std::vector<int> g_done;  // per mark line: points gone while near (emptied, picked up, defeated), under g_lock
double g_walked = 0;      // metres, under g_lock

long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A line's error said when it changes, not at each read; an empty text (the line worked) lets the next one be said.
void sayChanged(std::string& last, const std::string& text)
{
    if (text != last && !text.empty())
        g_calls.say(text);
    last = text;
}

bool on()
{
    return std::atomic_ref(g_on).load(std::memory_order_relaxed);
}

// A distance of the last read, or none (-1) when that read is old: the overlay off, a loading screen.
float fresh(const std::atomic<float>& metres)
{
    return nowMs() - g_pointsAt > kStaleMs ? -1.0f : metres.load();
}

int minimumValue()
{
    using alerts::kMinimumValues;
    return kMinimumValues[static_cast<std::size_t>(std::clamp(std::atomic_ref(g_minimum).load(), 0, static_cast<int>(kMinimumValues.size()) - 1))];
}

double rangeMetres()
{
    return kRangeMetres[static_cast<std::size_t>(std::clamp(std::atomic_ref(g_range).load(), 0, static_cast<int>(kRangeMetres.size()) - 1))];
}

// A mark line's answer: "x y z", then by tabs its title and flags.
std::vector<Point> parsePoints(const std::string& text, std::size_t line)
{
    std::vector<Point> points;
    std::istringstream lines(text);
    for (std::string row; std::getline(lines, row);) {
        const auto a = row.find('\t'), b = a == std::string::npos ? std::string::npos : row.find('\t', a + 1);
        Point point;
        std::istringstream place(row.substr(0, a));
        if (!(place >> point.x >> point.y >> point.z))
            continue;
        point.line = line;
        if (a != std::string::npos)
            point.title = row.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
        const auto c = b == std::string::npos ? std::string::npos : row.find('	', b + 1);
        const std::string flags = b == std::string::npos ? "" : row.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
        if (c != std::string::npos)
            point.id = row.substr(c + 1);
        point.stolen = flags.find('s') != std::string::npos;
        point.locked = flags.find('l') != std::string::npos;
        point.hostile = flags.find('h') != std::string::npos;
        point.treasure = flags.find('t') != std::string::npos;
        points.push_back(std::move(point));
    }
    return points;
}

// The session's summary, from two reads that follow each other: a point of a line read both times, near enough the first
// time, that is gone the second (a chest emptied, an item picked up, an enemy defeated) is done; and the way walked.
// Under g_lock.
void followSession(const std::vector<Point>& points, const std::vector<bool>& read, const xm::cry::View& view,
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
        g_done.resize(g_manifest->marks.size());
        const double nearEnough = rangeMetres() - kGoneMarginMetres;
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

// The points of the lines switched on, twice a second; the menu's overlay set while the page is on.
void readPoints()
{
    bool drawing = false;
    std::vector<std::string> lastError(g_manifest->marks.size());
    for (;;) {
        // Registered only once the save's loading is over: a first drawing before that (the game's main menu, its
        // loading screen) leaves the menu invisible for the session in one CryEngine game (CHANGELOG, known issues).
        if (const bool wanted = on() && g_calls.ready(); wanted != drawing) {
            drawing = wanted;
            g_host->overlay(drawing ? [](PwCanvas* canvas, void*) { draw(canvas); } : nullptr, nullptr);
        }
        if (!drawing) {
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        if (!g_manifest->overlayHide.empty()) { // the game's photo mode, its pauses: nothing over them
            static std::string hideError;
            std::string hide;
            const bool answered = g_calls.lua(g_manifest->overlayHide, hide);
            sayChanged(hideError, answered ? "" : "overlayhide line: " + hide);
            g_gameHides = answered && hide == "true";
        }
        std::vector<Point> points;
        std::vector<bool> read(g_manifest->marks.size()); // the lines that answered this time
        std::string out;
        const std::string range = std::format("{}", rangeMetres()), minimum = std::format("{}", minimumValue());
        for (std::size_t i = 0; i < g_manifest->marks.size(); ++i) {
            if (!std::atomic_ref(g_shown[i]).load())
                continue;
            if (g_calls.lua(xm::cry::fill(g_manifest->marks[i].lua, {{"range", range}, {"minimum", minimum}}), out)) {
                sayChanged(lastError[i], "");
                read[i] = true;
                auto found = parsePoints(out, i);
                points.insert(points.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
            } else {
                sayChanged(lastError[i], "mark " + g_manifest->marks[i].label + ": " + out);
            }
        }
        float treasure = -1, enemy = -1; // for the sounds and the threat alert
        {
            std::lock_guard lock(g_lock);
            // Only from a view of now: an old one (its line failing through a load, a fast travel) would put the
            // points of the new place around the old one, every old point gone.
            if (g_view && nowMs() - g_viewAt <= kViewFreshMs) {
                followSession(points, read, *g_view, range + " " + minimum);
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

// The view, read again as soon as it comes back: one game update each, so that the markers follow the camera.
void readView()
{
    std::string out, lastError; // an empty overlay explained in the log
    const auto failed = [&](const std::string& error) {
        sayChanged(lastError, error);
        std::this_thread::sleep_for(kIdle);
    };
    for (;;) {
        if (!on() || !g_calls.ready()) {
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        if (!g_calls.lua(g_manifest->camera, out)) {
            failed("camera line: " + out);
            continue;
        }
        const auto view = xm::cry::parseView(out);
        if (!view) {
            failed("camera line: not ten numbers: " + out);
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

std::uint32_t colorOf(const Point& point)
{
    return point.hostile ? kHostileColor : point.stolen ? kTheftColor : kLineColors[point.line % kLineColors.size()];
}

std::string labelOf(const Point& point, double distance, bool closest)
{
    std::string text = std::format("{:.0f} m", distance);
    if (closest || distance < kTitleMetres) {
        const xm::cry::Mark& line = g_manifest->marks[point.line];
        text = std::format("{}  {}", !point.title.empty() ? point.title : std::string(xm::tr(line.label.c_str())), text);
    }
    if (point.stolen)
        text += std::string("  ") + xm::tr("Theft");
    if (point.locked)
        text += std::string("  ") + xm::tr("Locked");
    return text;
}

void drawArrow(PwCanvas* canvas, double x, double y, double z, std::uint32_t color, float width, float height, float scale)
{
    const double ax = z > kNearMetres ? x : (x == 0 ? 1.0 : x), ay = z > kNearMetres ? y : -std::abs(y) - 1.0;
    const double angle = std::atan2(-ay, ax);
    const float rx = width / 2.0f - kArrowInsetPx * scale, ry = height / 2.0f - kArrowInsetPx * scale;
    const float px = width / 2.0f + static_cast<float>(std::cos(angle)) * rx, py = height / 2.0f + static_cast<float>(std::sin(angle)) * ry;
    const float s = 11.0f * scale, ca = static_cast<float>(std::cos(angle)), sa = static_cast<float>(std::sin(angle));
    g_host->drawLine(canvas, px + ca * s, py + sa * s, px - ca * s - sa * s, py - sa * s + ca * s, color, 3.0f * scale);
    g_host->drawLine(canvas, px + ca * s, py + sa * s, px - ca * s + sa * s, py - sa * s - ca * s, color, 3.0f * scale);
}

void drawMarker(PwCanvas* canvas, const Point& point, double distance, float sx, float sy, bool closest, float scale)
{
    const std::uint32_t color = colorOf(point);
    const float r = std::clamp(14.0f * scale * (1.0f - static_cast<float>(distance / kShrinkMetres)), 8.0f * scale, 14.0f * scale);
    icons::draw(*g_host, canvas, g_manifest->marks[point.line].icon, sx, sy, r, color, kShade, scale);
    if (point.locked) { // a small padlock at the icon's lower right
        const float px = sx + r * 0.95f, py = sy + r * 0.75f, k = r * 0.45f;
        g_host->drawRect(canvas, px - k, py - k * 0.2f, px + k, py + k, color, 1.0f * scale, 0.0f);
        g_host->drawCircle(canvas, px, py - k * 0.35f, k * 0.6f, color, 1.5f * scale);
    }
    g_host->drawText(canvas, sx, sy + r * 1.15f + 4.0f * scale, labelOf(point, distance, closest).c_str(), color, 15.0f * scale, 1);
}

// The camera, as the screen sees it: its axes, and the distance to the screen in pixels.
struct Eye {
    xm::cry::View view;
    double right[3];
    double focal;
    float width, height, edge;
};

Eye eyeOf(const xm::cry::View& view, float width, float height, float scale)
{
    const double* f = view.ahead;
    const double* u = view.up;
    return {view,
            {f[1] * u[2] - f[2] * u[1], f[2] * u[0] - f[0] * u[2], f[0] * u[1] - f[1] * u[0]}, // ahead x up
            (height / 2.0) / std::tan(view.fov / 2.0), // the field of view is vertical
            width, height, kEdgePx * scale};
}

// A point in the camera's axes (x right, y up, z ahead), where it lands on the screen, and whether it is in view.
struct Seen {
    double x, y, z, distance;
    float sx, sy;
    bool inView;
};

Seen seenBy(const Eye& eye, const Point& point)
{
    const xm::cry::View& view = eye.view;
    const double d[3] = {point.x - view.place[0], point.y - view.place[1], point.z - view.place[2]};
    const double x = d[0] * eye.right[0] + d[1] * eye.right[1] + d[2] * eye.right[2];
    const double y = d[0] * view.up[0] + d[1] * view.up[1] + d[2] * view.up[2];
    const double z = d[0] * view.ahead[0] + d[1] * view.ahead[1] + d[2] * view.ahead[2];
    const float sx = static_cast<float>(eye.width / 2.0 + x / std::max(z, kNearMetres) * eye.focal);
    const float sy = static_cast<float>(eye.height / 2.0 - y / std::max(z, kNearMetres) * eye.focal);
    const bool inView = z > kNearMetres && sx > eye.edge && sx < eye.width - eye.edge && sy > eye.edge && sy < eye.height - eye.edge;
    return {x, y, z, std::hypot(d[0], d[1], d[2]), sx, sy, inView};
}

} // namespace

// At each frame the menu is closed: each point where the camera sees it, or the closest of its line as an arrow.
void draw(PwCanvas* canvas)
{
    if (!on() || cursorShown() || g_gameHides.load() || nowMs() - g_viewAt > kViewFreshMs)
        return;
    std::vector<Point> points;
    xm::cry::View view{};
    {
        std::lock_guard lock(g_lock);
        if (!g_view)
            return;
        points = g_points;
        view = *g_view;
    }
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    if (std::atomic_ref(g_radar).load(std::memory_order_relaxed)) {
        std::vector<alerts::RadarDot> dots;
        dots.reserve(points.size());
        // CryEngine's axes turn the other way than Unreal's, which the shared radar counts in (its right is ahead's left
        // here): given mirrored, y and the heading both turned over, its right is the screen's right again.
        for (const Point& point : points)
            dots.push_back({point.x - view.place[0], view.place[1] - point.y, colorOf(point)});
        alerts::drawRadar(*g_host, canvas, dots, -std::atan2(view.ahead[1], view.ahead[0]), rangeMetres(), height, scale);
    }
    if (std::atomic_ref(g_summary).load(std::memory_order_relaxed)) {
        std::vector<alerts::SummaryLine> lines;
        double walked = 0;
        {
            std::lock_guard lock(g_lock);
            for (std::size_t l = 0; l < g_done.size(); ++l)
                lines.push_back({g_manifest->marks[l].label, g_done[l], kLineColors[l % kLineColors.size()]});
            walked = g_walked;
        }
        alerts::drawSummary(*g_host, canvas, lines, walked, alerts::underRadar(std::atomic_ref(g_radar).load(), height, scale), scale);
    }
    if (std::atomic_ref(g_threat).load(std::memory_order_relaxed))
        alerts::drawThreat(*g_host, canvas, fresh(g_enemyMetres), width, height, scale);
    const Eye eye = eyeOf(view, width, height, scale);
    std::vector<Seen> seen;
    seen.reserve(points.size());
    for (const Point& point : points)
        seen.push_back(seenBy(eye, point));
    // Per line: its closest point in view gets the label, its closest out of view the one arrow.
    std::vector<std::ptrdiff_t> closest(g_manifest->marks.size(), -1), closestHidden(g_manifest->marks.size(), -1);
    for (std::size_t i = 0; i < points.size(); ++i) {
        auto& best = seen[i].inView ? closest[points[i].line] : closestHidden[points[i].line];
        if (best < 0 || seen[i].distance < seen[static_cast<std::size_t>(best)].distance)
            best = static_cast<std::ptrdiff_t>(i);
    }
    // Far ones first: the near ones drawn over them.
    std::vector<std::size_t> order(points.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return seen[a].distance > seen[b].distance; });
    const bool arrows = std::atomic_ref(g_arrows).load(std::memory_order_relaxed);
    for (const std::size_t i : order) {
        const Seen& s = seen[i];
        if (s.inView)
            drawMarker(canvas, points[i], s.distance, s.sx, s.sy, closest[points[i].line] == static_cast<std::ptrdiff_t>(i), scale);
        else if (arrows && closestHidden[points[i].line] == static_cast<std::ptrdiff_t>(i))
            drawArrow(canvas, s.x, s.y, s.z, colorOf(points[i]), width, height, scale);
    }
}

void start(const PwHost* host, const xm::cry::Manifest& manifest, Calls calls)
{
    if (manifest.marks.empty() || !PW_HAS(host, overlay))
        return;
    g_host = host;
    g_manifest = &manifest;
    g_calls = std::move(calls);
    PwPage* page = host->page(host->root, "Overlay");
    host->decorate(page, "radar", "Marks around you, menu closed"); // translated when drawn: follows a change of language
    host->toggle(page, "Show the overlay", &g_on);
    host->describe(page, "Markers over what is switched on below, while the menu is closed.");
    host->choice(page, "Range", &g_range, kRanges.data(), static_cast<int>(kRanges.size()));
    host->describe(page, "How far around you things are marked.");
    if (std::ranges::any_of(manifest.marks, [](const xm::cry::Mark& mark) { return mark.lua.find("{minimum}") != std::string::npos; })) {
        host->choice(page, "Minimum value", &g_minimum, alerts::kMinimums.data(), static_cast<int>(alerts::kMinimums.size()));
        host->describe(page, "Items worth less are not marked.");
    }
    g_shown = std::make_unique<bool[]>(manifest.marks.size());
    for (std::size_t i = 0; i < manifest.marks.size(); ++i) {
        g_shown[i] = true;
        host->toggle(page, manifest.marks[i].label.c_str(), &g_shown[i]);
        host->describe(page, "Marked when it is near.");
    }
    const bool sounds = PW_HAS(host, tone);
    if (sounds) {
        host->toggle(page, "Threat alert", &g_threat);
        host->describe(page, "An enemy within 20 m: two low beeps and a red warning at the top of the screen.");
    }
    host->toggle(page, "Radar", &g_radar);
    host->describe(page, "A small map at the screen's left: what is around you, the view's direction up.");
    host->toggle(page, "Session summary", &g_summary);
    host->describe(page, "What you emptied, gathered and defeated while the overlay was on, and how far you walked.");
    host->toggle(page, "Arrows at the screen's edge", &g_arrows);
    host->describe(page, "What is out of view shows as an arrow, where to turn.");
    if (sounds) {
        host->toggle(page, "Treasure detector", &g_sound);
        host->describe(page, "Beeps faster and higher as you near the closest treasure, within 30 m.");
        // Quiet too while the game hides the overlay (its photo mode, its pauses).
        alerts::startSounds(host, {[] { return on() && std::atomic_ref(g_sound).load() && !g_gameHides.load(); },
                                   [] { return on() && std::atomic_ref(g_threat).load() && !g_gameHides.load(); },
                                   [] { return fresh(g_treasureMetres); }, [] { return fresh(g_enemyMetres); }});
    }
    std::thread(readPoints).detach();
    std::thread(readView).detach();
}

} // namespace cryoverlay
