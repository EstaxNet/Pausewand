// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Where an attached component is in the world: the engine keeps its place relative to its parent's.

#include <array>
#include <cmath>

namespace xm::unreal {

inline constexpr double kRadiansPerDegree = 3.14159265358979323846 / 180;

// How a component lies in its parent: its RelativeLocation, RelativeRotation (pitch, yaw, roll in degrees), RelativeScale3D.
struct Attachment {
    std::array<double, 3> location{}, rotation{}, scale{1, 1, 1};
};

// A point given in a component's own frame, in the frame that component lies in.
inline std::array<double, 3> outOf(const Attachment& component, const std::array<double, 3>& point)
{
    const double sp = std::sin(component.rotation[0] * kRadiansPerDegree), cp = std::cos(component.rotation[0] * kRadiansPerDegree);
    const double sy = std::sin(component.rotation[1] * kRadiansPerDegree), cy = std::cos(component.rotation[1] * kRadiansPerDegree);
    const double sr = std::sin(component.rotation[2] * kRadiansPerDegree), cr = std::cos(component.rotation[2] * kRadiansPerDegree);
    // The component's axes, as the engine's rotation matrix gives them.
    const std::array<std::array<double, 3>, 3> axes{{{cp * cy, cp * sy, sp},
                                                     {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp},
                                                     {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp}}};
    std::array<double, 3> out = component.location;
    for (std::size_t axis = 0; axis < 3; ++axis)
        for (std::size_t i = 0; i < 3; ++i)
            out[i] += axes[axis][i] * point[axis] * component.scale[axis];
    return out;
}

} // namespace xm::unreal
