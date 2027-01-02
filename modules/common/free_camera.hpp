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
#include <array>
#include <chrono>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>

namespace xm::modules::freecam {

inline constexpr auto kFrame = std::chrono::milliseconds(16); // the driver's pace: about 60 moves a second
inline constexpr float kSpeed = 6, kFastSpeed = 24;           // metres a second
inline constexpr float kTurn = 90;                            // degrees a second, by the arrows
inline constexpr float kMouseDegrees = 0.07f;                 // degrees per Raw Input count
inline constexpr float kMostPitch = 89;                       // degrees, up or down
inline constexpr float kRadiansPerDegree = 3.14159265f / 180;

// What the player reads, the same in every kit: under the switches, and when one turns off by itself.
inline constexpr const char* kLine = "The view leaves the character: the mouse turns it as the game's camera, the game's movement keys move it "
                                     "along the view (jump up, crouch down, sprint faster).";
inline constexpr const char* kFlyLine = "The character flies with the game's own keys: moving along the view, jump (or E) up, "
                                        "crouch (or Q) down, sprint faster.";
inline constexpr const char* kNotAvailable = "Free camera not available in this game";
inline constexpr const char* kTakenBack = "Free camera turned off: the game took its view back";
inline constexpr const char* kOffToFly = "Free camera turned off: flying is on";
inline constexpr const char* kFlyOff = "Fly turned off: the free camera is on";
// Keys by position (scan codes), for a key the player's bindings do not give.
inline constexpr UINT kForwardScan = 0x11, kBackScan = 0x1F, kLeftScan = 0x1E, kRightScan = 0x20, kUpScan = 0x12, kDownScan = 0x10;
// The key going up or down where the game binds none: the one at its place, or `standIn` when the player has given that one to
// another movement (a jump moved to Q: up and down at once would cancel out).
inline constexpr int kUpStandIn = VK_SPACE, kDownStandIn = VK_CONTROL;
template <typename Bound> // whether a virtual key moves the character already
int spareKey(const Bound& bound, int byPlace, int standIn)
{
    return bound(byPlace) ? standIn : byPlace;
}

// A driver's frames (a camera, a flight): each waited for, then its length.
class Frames {
public:
    static constexpr float kLongest = 0.1f; // seconds: a longer frame (a load, the game in the background) moves this much: no leap

    float next()
    {
        std::this_thread::sleep_for(kFrame);
        const auto now = std::chrono::steady_clock::now();
        return std::min(std::chrono::duration<float>(now - std::exchange(last_, now)).count(), kLongest);
    }

private:
    std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
};

// While a camera is driven: the keyboard and mouse kept from the game, and sleeps of a frame that last one (a 1 ms timer,
// not Windows' 15.6 ms ticks rounded up). Always given back together. `host`: the menu's, or a module's part of it.
template <typename Host>
void takeInput(const Host& host)
{
    timeBeginPeriod(1);
    host.holdInput(true);
}
template <typename Host>
void giveInputBack(const Host& host)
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

// The virtual key a place of the keyboard has on that layout.
inline int keyAt(UINT scan, HKL layout)
{
    return static_cast<int>(MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout));
}

inline Motion heldMotion(HWND window, const Keys& own)
{
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window, nullptr));
    const auto key = [](int code) { return (GetAsyncKeyState(code) & 0x8000) != 0; };
    const auto at = [&](UINT scan) { return key(keyAt(scan, layout)); };
    const auto held = [&](const std::vector<int>& keys) { return float(std::ranges::any_of(keys, key)); };
    const bool bound = own.directions();
    Motion motion;
    motion.forward = bound ? held(own.forward) - held(own.back) : float(at(kForwardScan)) - float(at(kBackScan));
    motion.side = bound ? held(own.right) - held(own.left) : float(at(kRightScan)) - float(at(kLeftScan));
    const auto taken = [&](int code) {
        return bound && std::ranges::any_of(std::array{&own.forward, &own.back, &own.left, &own.right, &own.up, &own.down},
                                            [&](const std::vector<int>* keys) { return std::ranges::contains(*keys, code); });
    };
    const auto spare = [&](UINT scan, int standIn) { return float(key(spareKey(taken, keyAt(scan, layout), standIn))); };
    motion.up = (bound && !own.up.empty() ? held(own.up) : spare(kUpScan, kUpStandIn)) -
                (bound && !own.down.empty() ? held(own.down) : spare(kDownScan, kDownStandIn));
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
