// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A free camera's controls, the same in every kit that drives one: the player's own movement keys (forward, back, left,
// right, up, down, faster), else keys by position (W S A D on QWERTY, Z S Q D on AZERTY, E up, Q down, A on AZERTY,
// Shift faster); the mouse or the arrows to turn. A view looks along +y at yaw 0 and turns left as yaw grows, z up.
// Header only.

#include <pausewand.h>
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib") // timeBeginPeriod

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

namespace xm::modules::freecam {

inline constexpr auto kFrame = std::chrono::milliseconds(16); // the driver's pace: about 60 moves a second
inline constexpr float kSpeed = 6, kFastSpeed = 24;           // metres a second
inline constexpr float kTurn = 90;                            // degrees a second, by the arrows
inline constexpr float kMouseDegrees = 0.07f;                 // degrees per Raw Input count
inline constexpr float kMostPitch = 89;                       // degrees, up or down
inline constexpr float kRadiansPerDegree = 3.14159265f / 180;
// Keys by position (scan codes), for a key the player's bindings do not give.
inline constexpr UINT kForwardScan = 0x11, kBackScan = 0x1F, kLeftScan = 0x1E, kRightScan = 0x20, kUpScan = 0x12, kDownScan = 0x10;

// The seconds since `last`, which becomes now, `most` at most (a long wait: no leap): a driver's frame.
inline float frameSeconds(std::chrono::steady_clock::time_point& last, float most = std::numeric_limits<float>::infinity())
{
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - last).count();
    last = now;
    return std::min(seconds, most);
}

// While a camera is driven: the keyboard and mouse kept from the game, and sleeps of a frame that last one (a 1 ms timer,
// not Windows' 15.6 ms ticks rounded up). Always given back together.
inline void takeInput(const PwHost& host)
{
    timeBeginPeriod(1);
    host.holdInput(true);
}
inline void giveInputBack(const PwHost& host)
{
    host.holdInput(false);
    timeEndPeriod(1);
}

// The player's own keys (virtual keys), each list maybe empty: the four directions all given, or keys by position for
// them; up, down and faster each by position when empty.
struct Keys {
    std::vector<int> forward, back, left, right, up, down, fast;

    bool directions() const { return !forward.empty() && !back.empty() && !left.empty() && !right.empty(); }
};

// What the keys held ask of the camera: along the view, to the side and up (each -1, 0 or 1), turn and tilt by the
// arrows, faster.
struct Motion {
    float forward = 0, side = 0, up = 0, turn = 0, tilt = 0;
    bool fast = false;

    bool any(long dx, long dy) const { return forward || side || up || turn || tilt || dx || dy; }
};

inline Motion heldMotion(HWND window, const Keys& own)
{
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window, nullptr));
    const auto at = [&](UINT scan) { return (GetAsyncKeyState(static_cast<int>(MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout))) & 0x8000) != 0; };
    const auto key = [](int code) { return (GetAsyncKeyState(code) & 0x8000) != 0; };
    const auto held = [&](const std::vector<int>& keys) { return float(std::ranges::any_of(keys, key)); };
    const bool bound = own.directions();
    Motion motion;
    motion.forward = bound ? held(own.forward) - held(own.back) : float(at(kForwardScan)) - float(at(kBackScan));
    motion.side = bound ? held(own.right) - held(own.left) : float(at(kRightScan)) - float(at(kLeftScan));
    motion.up = (bound && !own.up.empty() ? held(own.up) : float(at(kUpScan))) -
                (bound && !own.down.empty() ? held(own.down) : float(at(kDownScan)));
    motion.fast = bound && !own.fast.empty() ? held(own.fast) != 0 : key(VK_SHIFT);
    motion.turn = float(key(VK_LEFT)) - float(key(VK_RIGHT));
    motion.tilt = float(key(VK_UP)) - float(key(VK_DOWN));
    return motion;
}

// A view's axes, from its angles in degrees.
struct Axes {
    float ahead[3], right[3], up[3]; // up = right x ahead
};

inline Axes axesOf(float yawDegrees, float pitchDegrees)
{
    const float yaw = yawDegrees * kRadiansPerDegree, pitch = pitchDegrees * kRadiansPerDegree;
    const float sy = std::sin(yaw), cy = std::cos(yaw), sp = std::sin(pitch), cp = std::cos(pitch);
    return {{-sy * cp, cy * cp, sp}, {cy, sy, 0}, {sy * sp, -cy * sp, cp}};
}

// A view (its x, y, z, yaw and pitch) turned by the arrows and the mouse (its counts dx, dy), then moved along it, for
// `seconds`.
template <typename View>
void moveView(View& view, const Motion& motion, long dx, long dy, float seconds)
{
    view.yaw += motion.turn * kTurn * seconds - float(dx) * kMouseDegrees;
    view.pitch = std::clamp(view.pitch + motion.tilt * kTurn * seconds - float(dy) * kMouseDegrees, -kMostPitch, kMostPitch);
    const float step = (motion.fast ? kFastSpeed : kSpeed) * seconds;
    const Axes axes = axesOf(view.yaw, view.pitch);
    view.x += (motion.forward * axes.ahead[0] + motion.side * axes.right[0]) * step;
    view.y += (motion.forward * axes.ahead[1] + motion.side * axes.right[1]) * step;
    view.z += (motion.forward * axes.ahead[2] + motion.up) * step;
}

// `place` (metres, z up) moved by a frame of flight, as the keys ask: along the ground ahead, to its right, and up.
template <typename Place, typename Ground>
void flyBy(Place& place, const Motion& motion, const Ground& ahead, const Ground& right, float seconds)
{
    const float step = (motion.fast ? kFastSpeed : kSpeed) * seconds;
    place[0] += (motion.forward * ahead[0] + motion.side * right[0]) * step;
    place[1] += (motion.forward * ahead[1] + motion.side * right[1]) * step;
    place[2] += motion.up * step;
}

} // namespace xm::modules::freecam
