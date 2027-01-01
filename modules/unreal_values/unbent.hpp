// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A body made to carry its player's eyes, seen from outside (a hold line's bends=). There the game turns the top of the back
// about the eyes by all the look goes up or down: seen from a side, a body folded in two. Made again here on the bones about
// to be drawn: the whole back bends, by a few degrees, the head turns part of the way, and the arms and what they hold keep
// the turn the game gave them, moved along with the shoulders.

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace unbent {

using Three = std::array<double, 3>;
using Turn = std::array<double, 4>; // a quaternion: x, y, z, w

struct Bone { // in its body
    Turn turn{0, 0, 0, 1};
    Three place{};
};

inline Three plus(const Three& a, const Three& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
inline Three minus(const Three& a, const Three& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

// By that angle (radians) about an axis of length 1.
inline Turn about(const Three& axis, double angle)
{
    const double part = std::sin(angle / 2);
    return {axis[0] * part, axis[1] * part, axis[2] * part, std::cos(angle / 2)};
}

// `b`, then `a`.
inline Turn then(const Turn& a, const Turn& b)
{
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

inline Three turned(const Turn& by, const Three& v)
{
    const Turn back{-by[0], -by[1], -by[2], by[3]}, all = then(then(by, {v[0], v[1], v[2], 0}), back);
    return {all[0], all[1], all[2]};
}

struct Skeleton {
    std::size_t eyes = 0;
    std::vector<std::size_t> back; // from the lowest; the game turns the last
    std::size_t head = 0;
    std::vector<std::size_t> carried;
    std::vector<std::size_t> shoulders; // those of them that hang on the back
    std::vector<int> movedBy;           // for each bone: itself or the first above it among the back, the head, then what is carried; -1: none
};

// The bones of those names among `names`, each below the one `parents` gives (-1: none); none when one is missing.
inline std::optional<Skeleton> skeletonOf(const std::vector<std::string>& names, const std::vector<int>& parents, const std::string& eyes,
                                          const std::vector<std::string>& back, const std::string& head, const std::vector<std::string>& carried)
{
    Skeleton made;
    std::vector<int> mover(names.size(), -1);
    int movers = 0;
    const auto find = [&](const std::string& name, std::size_t& bone) {
        for (bone = 0; bone < names.size(); ++bone)
            if (names[bone] == name)
                return true;
        return false;
    };
    const auto move = [&](const std::string& name, std::size_t& bone) { return find(name, bone) && (mover[bone] = movers++, true); };
    if (names.size() != parents.size() || back.empty() || !find(eyes, made.eyes))
        return std::nullopt;
    for (const std::string& name : back)
        if (!move(name, made.back.emplace_back()))
            return std::nullopt;
    if (!move(head, made.head))
        return std::nullopt;
    for (const std::string& name : carried)
        if (!move(name, made.carried.emplace_back()))
            return std::nullopt;
    for (std::size_t bone = 0; bone < names.size(); ++bone) {
        int from = static_cast<int>(bone);
        for (std::size_t up = 0; from >= 0 && mover[static_cast<std::size_t>(from)] < 0 && up < names.size(); ++up)
            from = parents[static_cast<std::size_t>(from)];
        made.movedBy.push_back(from < 0 ? -1 : mover[static_cast<std::size_t>(from)]);
    }
    for (const std::size_t bone : made.carried)
        if (const int above = parents[bone]; above >= 0 && made.movedBy[static_cast<std::size_t>(above)] >= 0)
            made.shoulders.push_back(bone);
    return made.shoulders.empty() ? std::nullopt : std::optional(std::move(made));
}

// Bends these bones, as the game posed them for a look `pitch` up, by no more than `most` (radians). `across`: the axis, of
// length 1, about which a look goes up.
inline void bend(const Skeleton& body, std::vector<Bone>& bones, const Three& across, double pitch, double most)
{
    constexpr double kHead = 0.5; // the part of the rest of the look that the head follows
    struct Move {
        Turn turn{0, 0, 0, 1};
        Three from{}, to{};
    };
    const double kept = most * std::tanh(pitch / most), each = kept / static_cast<double>(body.back.size());
    const auto placeOf = [&](std::size_t bone) { return bones[bone].place; };
    const Three eyes = placeOf(body.eyes), top = placeOf(body.back.back());
    const auto level = [&](const Three& place) { return plus(eyes, turned(about(across, -pitch), minus(place, eyes))); };
    std::vector<Move> moves;
    double angle = 0; // of the part of the back below this bone
    for (std::size_t i = 0; i < body.back.size(); ++i) {
        const bool last = i + 1 == body.back.size();
        const Three from = placeOf(body.back[i]), rest = last ? level(from) : from;
        const Three to = i ? plus(moves.back().to, turned(about(across, angle), minus(rest, moves.back().from))) : rest;
        angle += each;
        moves.push_back({about(across, last ? kept - pitch : angle), from, to});
    }
    const Three topNow = moves.back().to;
    const auto along = [&](const Three& place) { return plus(topNow, turned(about(across, kept), minus(level(place), level(top)))); };
    moves.push_back({about(across, (kHead - 1) * (pitch - kept)), placeOf(body.head), along(placeOf(body.head))});
    Three shift{};
    for (const std::size_t bone : body.shoulders)
        for (std::size_t i = 0; i < shift.size(); ++i)
            shift[i] += minus(along(placeOf(bone)), placeOf(bone))[i] / static_cast<double>(body.shoulders.size());
    for (const std::size_t bone : body.carried)
        moves.push_back({{0, 0, 0, 1}, placeOf(bone), plus(placeOf(bone), shift)});
    for (std::size_t bone = 0; bone < bones.size(); ++bone)
        if (const int by = body.movedBy[bone]; by >= 0) {
            const Move& move = moves[static_cast<std::size_t>(by)];
            bones[bone] = {then(move.turn, bones[bone].turn), plus(move.to, turned(move.turn, minus(bones[bone].place, move.from)))};
        }
}

} // namespace unbent
