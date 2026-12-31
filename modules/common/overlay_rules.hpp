// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The rules every engine's overlay follows, apart from the game and the menu so that the tests run them
// (tests/core_tests.cpp): when anything may be drawn, the corner choice, the minimap's slide and the session's summary.
// Standard library only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace overlay {

// A place in the world: metres, z up.
using Place = std::array<double, 3>;

// A point a mark line found: where (metres), what (its title, empty for the line's label), the thing's own id (with it,
// the session summary counts a point gone while near), and its kind.
struct Point {
    double x = 0, y = 0, z = 0;
    std::string title;
    std::string id;
    std::size_t line = 0; // one past the last mark line: a point of no line (the map's marker), named by its title
    bool stolen = false, locked = false, hostile = false, treasure = false;
    float bar = -1; // a health bar's fill, 0 to 1; -1 none
    float posture = -1; // under it, what is left before the enemy staggers, 0 to 1; -1 none
    std::uint32_t color = 0; // its own (0xAABBGGRR: a rarity's), 0 its line's
    int value = -1;          // its price, said after its title; -1 none
    bool missing = false;    // an ingredient a recipe lacks
    bool pinned = false;     // the map's marker: its arrow always
    double countedWithin = std::numeric_limits<double>::infinity(); // metres: gone from further, the game only stopped saying it
    std::uintptr_t placeAt = 0; // something that moves: where the game keeps its place, for the kit to read again at each frame; 0 none
};

// Whether a point's place is numbers: one the game had not set yet is not, and nothing can be sorted by its distance.
inline bool placed(const Point& point)
{
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

// Where something is at this frame, read again just now, instead of where the last look saw it (`seen`): what moves is not left behind
// its marker until the next one. The place read is not its own any more (the thing freed since) when it is no number, or
// further than anything goes between two looks: the last look's then.
inline Place placeAtFrame(const Place& seen, const std::optional<Place>& now)
{
    constexpr double kFurthestMetres = 60;
    return now && std::hypot((*now)[0] - seen[0], (*now)[1] - seen[1], (*now)[2] - seen[2]) <= kFurthestMetres ? *now : seen;
}

// Point::countedWithin of a passer-by or an ally: gone, they walked away or turned on the player, nothing the session did.
inline constexpr double kNeverCounted = -1;

// The mark lines a look asks for: those switched `on`, and while a +neutral one is, the +hostile and +friend ones too (their
// ids alone are kept), so that neither an enemy nor an ally is ever shown as a passer-by.
template <typename Marks>
std::vector<bool> linesToAsk(const std::vector<bool>& on, const Marks& marks)
{
    std::vector<bool> asked = on;
    bool neutral = false;
    for (std::size_t i = 0; i < marks.size(); ++i)
        neutral = neutral || (on[i] && marks[i].side.neutral);
    for (std::size_t i = 0; i < marks.size(); ++i)
        asked[i] = on[i] || (neutral && marks[i].side.any());
    return asked;
}

// How far `point` is from `place`.
inline double metresFrom(const Place& place, const Point& point)
{
    return std::hypot(point.x - place[0], point.y - place[1], point.z - place[2]);
}

// What decides whether anything of the overlay is drawn (or heard) at a moment.
struct Moment {
    bool atTitle = false;    // the game's title screen
    bool playing = false;    // a save in, its loading over
    bool hidden = false;     // the game's photo mode, its map, its menus
    bool cursor = false;     // a mouse cursor shown: the game's menu, or the player in another window
};

// The one gate of the markers, the radar, the minimap, the crosshair and the sounds. A new display goes behind it too.
inline bool mayShow(const Moment& now)
{
    return !now.atTitle && now.playing && !now.hidden && !now.cursor;
}

// Where the radar or the minimap sits: 0 top right, 1 top left, 2 bottom right, 3 bottom left, 4 middle right, 5 middle left.
enum class Row { Top, Bottom, Middle };
struct Spot {
    bool left = false;
    Row row = Row::Top;
};
inline Spot spotOf(int choice)
{
    return {choice % 2 == 1, static_cast<Row>(choice / 2)};
}

// The top of what is `side` tall at that row of a screen `height` tall: `top` from its top, or `bottom` from its bottom.
inline float topOf(Row row, float height, float side, float top, float bottom)
{
    switch (row) {
    case Row::Bottom: return height - bottom - side;
    case Row::Middle: return (height - side) / 2;
    default: return top;
    }
}

// What the minimap is centred on: told a few times a second, slid from one place to the next so that it moves at every
// frame. Times in milliseconds.
class Slide {
public:
    static constexpr long long kLostMs = 3000;   // not told for so long (a load): nowhere
    static constexpr long long kLongestMs = 400; // a slide lasts as long as the last two were apart, this at most
    static constexpr double kTravelMetres = 50;  // further between two: a travel, shown at once

    // The character at (u, v) of `layer`'s map, (x, y) in the world (metres).
    void to(std::size_t layer, double u, double v, double x, double y, long long now)
    {
        const bool follows = at_ && layer == layer_ && now - at_ < kLostMs && std::hypot(x - x_, y - y_) < kTravelMetres;
        const auto from = follows ? place(now) : std::pair{u, v};
        took_ = follows ? std::min(now - at_, kLongestMs) : 0;
        fromU_ = from.first, fromV_ = from.second, toU_ = u, toV_ = v, x_ = x, y_ = y, layer_ = layer, at_ = now;
    }
    bool known(long long now) const { return at_ && now - at_ <= kLostMs; }
    std::size_t layer() const { return layer_; }
    std::pair<double, double> place(long long now) const
    {
        const double share = took_ > 0 ? std::clamp(static_cast<double>(now - at_) / static_cast<double>(took_), 0.0, 1.0) : 1.0;
        return {std::lerp(fromU_, toU_, share), std::lerp(fromV_, toV_, share)};
    }

private:
    std::size_t layer_ = 0;
    double fromU_ = 0, fromV_ = 0, toU_ = 0, toV_ = 0, x_ = 0, y_ = 0;
    long long at_ = 0, took_ = 0; // when last told (0 never), how long its slide lasts
};

// How many map pixels a metre covers on one map, from what the kit measures near the character: their mean, so that a map
// painted to no single scale (stretched more in places) keeps one zoom instead of pulsing as the character walks.
class MapScale {
public:
    static constexpr int kMostWeighed = 200; // past this many, older measures weigh less: a long walk still adapts

    void add(double pixelsPerMetre)
    {
        if (!(pixelsPerMetre > 0))
            return;
        count_ = std::min(count_ + 1, kMostWeighed);
        mean_ += (pixelsPerMetre - mean_) / count_;
    }
    double pixelsPerMetre() const { return mean_; } // 0 until measured

private:
    double mean_ = 0;
    int count_ = 0;
};

// The session's summary, from reads that follow each other: a point of a line read both times, near enough both times,
// that is gone the second (a chest emptied, an item picked up, an enemy defeated) is done; and the way walked.
class Session {
public:
    // Two reads further apart than this (the overlay off, a loading screen), or a stride longer than this between them
    // (a teleport), and what changed meanwhile is not the session's.
    static constexpr long long kFollowedMs = 3000;
    static constexpr double kStrideMetres = 25;
    static constexpr double kGoneMarginMetres = 10; // nearer the range's edge, a point may only have been walked away from

    struct Read {
        const std::vector<Point>& points;
        const std::vector<bool>& lines; // by line: it answered this time
        Place here;
        double range;
        int minimum; // another range or minimum value leaves out points that are still there
        long long now; // milliseconds
        // The lines done something with since the last read, where the game's objects tell; none: from the ids.
        const std::optional<std::vector<std::size_t>>& done;
    };

    void next(const Read& read)
    {
        const double stride = std::hypot(read.here[0] - here_[0], read.here[1] - here_[1]);
        const bool follows = at_ && read.now - at_ <= kFollowedMs;
        done_.resize(std::max(done_.size(), read.lines.size()));
        if (read.done) // the kit's own comparison, which knows a jump from a thing used up
            for (const std::size_t line : *read.done)
                ++done_[line];
        if (follows && stride <= kStrideMetres) {
            walked_ += stride;
            if (!read.done && read.range == range_ && read.minimum == minimum_)
                countGone(read);
        }
        before_ = read.points;
        linesBefore_ = read.lines;
        here_ = read.here;
        range_ = read.range, minimum_ = read.minimum, at_ = read.now;
    }
    const std::vector<int>& done() const { return done_; } // by line
    double walked() const { return walked_; }              // metres

private:
    // A thing marked by another line now (a boss, once its line is switched on) is still there.
    void countGone(const Read& read)
    {
        for (const Point& point : before_) {
            const double nearEnough = std::min(read.range - kGoneMarginMetres, point.countedWithin);
            if (point.id.empty() || !placed(point) || !read.lines[point.line] || !linesBefore_[point.line] || metresFrom(here_, point) > nearEnough ||
                metresFrom(read.here, point) > nearEnough)
                continue;
            if (std::ranges::none_of(read.points, [&](const Point& p) { return p.id == point.id; }))
                ++done_[point.line];
        }
    }

    std::vector<Point> before_;
    std::vector<bool> linesBefore_;
    std::vector<int> done_;
    Place here_{};
    double range_ = 0, walked_ = 0;
    int minimum_ = 0;
    long long at_ = 0;
};

} // namespace overlay
