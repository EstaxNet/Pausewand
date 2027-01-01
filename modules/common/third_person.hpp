// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A view moved out of the character's eyes, behind their shoulder: where it goes, how it gets there, and its axes there.
// Header only, nothing of any engine's.

#include "core/read_number.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <sstream>
#include <string>

namespace xm::modules::thirdperson {

// Times to go most of the way (all but 1/e), in seconds: in front of a wall, back out from it, and the look's turn.
inline constexpr float kPullIn = 0.05f, kLetOut = 0.25f, kTurn = 0.15f;
inline constexpr float kFollow = 0.06f, kRise = 0.2f; // the same, for the view to follow the character along the ground and up
inline constexpr float kMostBehind = 0.3f;  // metres it may be late by: no further, a wall could be there
inline constexpr float kSoftFrom = 1;       // metres from the eyes: closer, less and less late, not at all at the eyes
inline constexpr float kAtTheEyes = 0.01f;  // metres: closer, the view is the game's own again
inline constexpr float kOutOfHead = 0.35f;  // metres: closer, the head would fill the view
inline constexpr float kFromWall = 0.2f;    // metres kept between the view and a wall behind it
inline constexpr float kNoRoom = 0.5f, kRoomAgain = 1; // metres: less room, the view goes back to the eyes; out again from there
inline constexpr float kAside = 0.2f, kAbove = 0.15f;  // metres from the view's centre to the corners a wall must not reach
inline constexpr float kFarAhead = 1000;    // metres: no turn to see there
inline constexpr float kCut = 2;            // metres between two frames: the view went elsewhere (a scene, a load)
inline constexpr float kFastest = 20;       // metres a second: faster than a gallop, which goes past kCut in one long frame
inline constexpr float kLongFrame = 0.25f;  // seconds: a longer one (a load) lets the character go no further

// From the game's own view, in metres: back along its look, to its right, up in the world, and how far ahead along that
// look lies the point the moved view looks at too (what the crosshair is on stays what the character looks at).
struct Offset {
    float back = 0, right = 0, up = 0, ahead = kFarAhead;

    float length() const { return std::sqrt(back * back + right * right + up * up); }
};

// "back right up ahead"; none for anything else, or a point that is not ahead.
inline std::optional<Offset> offsetOf(const std::string& text)
{
    std::istringstream words(text);
    Offset read;
    std::string word, more;
    for (float* const part : {&read.back, &read.right, &read.up, &read.ahead})
        if (!(words >> word) || !readNumber(word, *part) || !std::isfinite(*part))
            return std::nullopt;
    return !(words >> more) && read.ahead > 0 ? std::optional(read) : std::nullopt;
}

// `now` on its way to `wanted`, `seconds` later: in fast (a wall must not come between), out slowly.
inline Offset eased(const Offset& now, const Offset& wanted, float seconds)
{
    const auto toward = [seconds](float from, float to, float time) { return to + (from - to) * std::exp(-seconds / time); };
    const float time = wanted.length() < now.length() ? kPullIn : kLetOut;
    return {toward(now.back, wanted.back, time), toward(now.right, wanted.right, time), toward(now.up, wanted.up, time),
            1 / toward(1 / now.ahead, 1 / wanted.ahead, kTurn)}; // the angle goes as the inverse of the distance
}

// How much of the way to a place `length` metres off is free, 0 to 1, a wall met after `reached` metres (none: no wall).
inline float freeShare(std::optional<float> reached, float length)
{
    return reached ? std::clamp((*reached - kFromWall) / length, 0.0f, 1.0f) : 1.0f;
}

// A view's matrix, row by row: its right, ahead and up axes in columns, then its place.
using Matrix = std::array<float, 12>;
inline constexpr std::size_t kRow = 4, kRight = 0, kAhead = 1, kUp = 2, kPlace = 3;
using Vector = std::array<float, 3>;

inline Vector column(const Matrix& matrix, std::size_t at) { return {matrix[at], matrix[kRow + at], matrix[2 * kRow + at]}; }
inline float dot(const Vector& a, const Vector& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline Vector unit(const Vector& v)
{
    const float length = std::sqrt(dot(v, v));
    return {v[0] / length, v[1] / length, v[2] / length};
}

// How late the view is behind the eyes, `late` last time, `seconds` after: they went `step` further since. The steps'
// swing, which the eyes have, is taken off it.
inline Vector trailed(const Vector& late, const Vector& step, float seconds)
{
    Vector now;
    for (std::size_t i = 0; i < 3; ++i)
        now[i] = (late[i] - step[i]) * std::exp(-seconds / (i == 2 ? kRise : kFollow));
    const float length = std::sqrt(dot(now, now)), kept = length > kMostBehind ? kMostBehind / length : 1;
    return {now[0] * kept, now[1] * kept, now[2] * kept};
}

// Whether the eyes went `step` further in `seconds` because the view is elsewhere, not because the character moved.
inline bool elsewhere(const Vector& step, float seconds)
{
    const float most = std::max(kCut, kFastest * std::min(seconds, kLongFrame));
    return dot(step, step) > most * most;
}

// The game's own view `eyes` moved by `offset`, `late` behind them, turned to the point they look at, its tilt kept.
inline Matrix moved(const Matrix& eyes, const Offset& offset, const Vector& late = {})
{
    const float soft = std::min(offset.length() / kSoftFrom, 1.0f);
    const Vector right = column(eyes, kRight), ahead = column(eyes, kAhead), place = column(eyes, kPlace);
    Vector from{}, toward{};
    for (std::size_t i = 0; i < 3; ++i) {
        from[i] = place[i] + late[i] * soft - ahead[i] * offset.back + right[i] * offset.right + (i == 2 ? offset.up : 0);
        toward[i] = place[i] + ahead[i] * offset.ahead - from[i];
    }
    toward = unit(toward);
    const float along = dot(right, toward);
    const Vector side = unit({right[0] - toward[0] * along, right[1] - toward[1] * along, right[2] - toward[2] * along});
    const Vector up{side[1] * toward[2] - side[2] * toward[1], side[2] * toward[0] - side[0] * toward[2], side[0] * toward[1] - side[1] * toward[0]};
    Matrix to{};
    for (std::size_t i = 0; i < 3; ++i) {
        to[i * kRow + kRight] = side[i];
        to[i * kRow + kAhead] = toward[i];
        to[i * kRow + kUp] = up[i];
        to[i * kRow + kPlace] = from[i];
    }
    return to;
}

} // namespace xm::modules::thirdperson
