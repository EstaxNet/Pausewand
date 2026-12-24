// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Regions of a map as the game outlines them: closed lines on the ground, one per region, smaller ones inside.

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace xm::unreal {

struct Outline {
    std::vector<std::array<double, 2>> points; // the world's x and y, in order, the last joined to the first
    int region = 0;
};

inline double areaOf(const Outline& outline)
{
    double twice = 0;
    for (std::size_t i = 0, before = outline.points.size() - 1; i < outline.points.size(); before = i++)
        twice += outline.points[before][0] * outline.points[i][1] - outline.points[i][0] * outline.points[before][1];
    return std::abs(twice) / 2;
}

// Whether a point is inside: a line from it crosses the outline an odd number of times.
inline bool holds(const Outline& outline, double x, double y)
{
    bool inside = false;
    for (std::size_t i = 0, before = outline.points.size() - 1; i < outline.points.size(); before = i++) {
        const auto& [ax, ay] = outline.points[i];
        const auto& [bx, by] = outline.points[before];
        if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax)
            inside = !inside;
    }
    return inside;
}

// The region a point lies in: the smallest outline around it (a hamlet's rather than its valley's); 0 for none.
inline int regionAt(const std::vector<Outline>& outlines, double x, double y)
{
    const Outline* smallest = nullptr;
    for (const Outline& outline : outlines)
        if (holds(outline, x, y) && (!smallest || areaOf(outline) < areaOf(*smallest)))
            smallest = &outline;
    return smallest ? smallest->region : 0;
}

} // namespace xm::unreal
