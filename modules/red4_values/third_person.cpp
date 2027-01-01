// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "third_person.hpp"

#include "../common/module.hpp"
#include "../common/third_person.hpp"
#include "../common/view_row.hpp"
#include "red4/engine.hpp"
#include "red4/game_thread.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace thirdperson {
namespace {

namespace view = xm::modules::thirdperson;
using view::Offset;
using view::Vector;

constexpr auto kIdle = std::chrono::milliseconds(50);     // the switch looked at, while there is nothing to do
constexpr auto kAskEvery = std::chrono::milliseconds(50); // the game asked about its own view, the repeated calls run
constexpr auto kTickWait = std::chrono::milliseconds(3000);
constexpr int kAtOnceMs = 0;         // no wait: the calls are made from the game's thread
constexpr float kInPlace = 0.0005f;  // metres: closer, the camera is not moved again

const xm::red4::Manifest* g_manifest = nullptr; // these four set once, before the thread starts
const xm::modules::FactorChoice* g_factor = nullptr;
Calls g_calls;

// The game's thread's, and the driver's between two of its jobs.
std::optional<Offset> g_now;                            // where the view is, none at the eyes
bool g_out = false;                                     // the line's first calls made, its last ones not yet
bool g_ownView = true;                                  // the game's own view wanted, as last asked
std::uintptr_t g_camera = 0;                            // the camera component, another one after a load
unsigned g_world = 0;                                   // and the character's (xm::red4::worlds)
std::chrono::steady_clock::time_point g_askAt, g_movedAt;
enum Part { Camera, Out, Again, Moved, Back, Walls, Parts }; // what is asked of the game
std::array<bool, Parts> g_refused{};                    // refused the last time: said once, not at each tick

std::mutex g_eyesLock;
std::optional<std::array<double, 3>> g_eyes; // under g_eyesLock

bool taken(Part part, bool done, const std::string& error)
{
    if (!std::exchange(g_refused[part], !done) && !done)
        xm::modules::say("third person: " + error);
    return done;
}

bool run(Part part, const std::string& calls, xm::red4::Kept& kept)
{
    std::string out;
    const bool ran = xm::red4::run(xm::red4::calls(calls), out, kAtOnceMs, &kept);
    return taken(part, ran, out);
}

// The axes of a turn (a quaternion, i j k r): the look's right, ahead and up.
std::array<Vector, 3> axesOf(const std::array<float, 4>& turn)
{
    const auto [i, j, k, r] = turn;
    return {{{1 - 2 * (j * j + k * k), 2 * (i * j + k * r), 2 * (i * k - j * r)},
             {2 * (i * j - k * r), 1 - 2 * (i * i + k * k), 2 * (j * k + i * r)},
             {2 * (i * k + j * r), 2 * (j * k - i * r), 1 - 2 * (i * i + j * j)}}};
}

// `from`, then `by` metres to the right, ahead and up along those axes.
Vector along(const Vector& from, const std::array<Vector, 3>& axes, const Vector& by)
{
    Vector to = from;
    for (std::size_t axis = 0; axis < 3; ++axis)
        for (std::size_t i = 0; i < 3; ++i)
            to[i] += axes[axis][i] * by[axis];
    return to;
}

// Where the view goes, seen from `eyes`: the line's place, as far back as chosen, closer in front of a wall; none when that
// leaves it no room but in the character's head.
std::optional<Offset> roomFor(const Vector& eyes, const std::array<Vector, 3>& axes)
{
    const auto& [back, right, up] = *g_manifest->view->view;
    const Offset full{.back = back * g_factor->factor(), .right = right, .up = up};
    const float length = full.length(), further = 1 + view::kFromWall / length; // a wall just behind the place counts too
    std::vector<Vector> ends{along(eyes, axes, {full.right * further, -full.back * further, full.up * further})};
    for (const float aside : {-view::kAside, view::kAside})
        for (const float above : {-view::kAbove, view::kAbove})
            ends.push_back(along(ends.front(), axes, {aside, 0, above}));
    std::vector<std::optional<float>> reached;
    std::string error;
    taken(Walls, xm::red4::readWays(eyes, ends, reached, error), error); // refused: no wall seen, the view stays out
    float share = 1;
    for (const auto& wall : reached)
        share = std::min(share, view::freeShare(wall, length));
    if (share * length < (g_now ? view::kNoRoom : view::kRoomAgain))
        return std::nullopt;
    return Offset{.back = full.back * share, .right = full.right * share, .up = full.up * share};
}

void tellEyes(std::optional<std::array<double, 3>> eyes)
{
    const std::lock_guard lock(g_eyesLock);
    g_eyes = eyes;
}

// Another character (a load), whose view is at their eyes: nothing to give back. Both kept each time: one left behind would
// tell of the same load again at the next tick, the line's first calls made twice.
void startAfreshIfLoaded(std::uintptr_t camera)
{
    const unsigned world = xm::red4::worlds();
    const bool otherCamera = std::exchange(g_camera, camera) != camera, otherWorld = std::exchange(g_world, world) != world;
    if (otherCamera || otherWorld) {
        g_now.reset();
        g_out = false;
        g_askAt = {};
    }
}

// The camera, now at `pose`, a step nearer to where the view goes, `seconds` after the last one; the line's first calls made
// as it leaves the eyes, its last ones as it is back.
void stepView(const xm::red4::Pose& pose, float seconds, xm::red4::Kept& kept)
{
    const xm::red4::Line& line = *g_manifest->view;
    const auto axes = axesOf(pose.turn);
    const Vector eyes = along(pose.place, axes, {-pose.local[0], -pose.local[1], -pose.local[2]});
    const auto wanted = xm::modules::otherViewWanted() && !g_ownView ? roomFor(eyes, axes) : std::nullopt;
    if (wanted && !g_out) {
        g_out = true;
        run(Out, line.call, kept);
        run(Again, line.again, kept);
    }
    if (wanted || g_now)
        g_now = view::eased(g_now.value_or(Offset{}), wanted.value_or(Offset{}), seconds);
    if (!wanted && g_now && g_now->length() < view::kAtTheEyes)
        g_now.reset();
    const Offset at = g_now.value_or(Offset{});
    if (std::hypot(pose.local[0] - at.right, pose.local[1] + at.back, pose.local[2] - at.up) > kInPlace)
        run(Moved, std::format("$camera.SetLocalTransform({} {} {} 1, 0 0 0 1)", at.right, -at.back, at.up), kept);
    if (g_out && !wanted && at.length() < view::kOutOfHead) {
        g_out = false;
        run(Back, line.off, kept);
    }
    tellEyes(g_now ? std::optional(std::array<double, 3>{eyes[0], eyes[1], eyes[2]}) : std::nullopt);
}

// At one of the game's ticks, on its thread.
void moveView()
{
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::min(std::chrono::duration<float>(now - std::exchange(g_movedAt, now)).count(), view::kLongFrame);
    xm::red4::Kept kept;
    std::uintptr_t camera = 0;
    if (run(Camera, g_manifest->freeCamera, kept))
        std::memcpy(&camera, kept["$camera"].bytes.data(), sizeof(camera));
    if (const auto pose = camera ? xm::red4::poseOf(camera) : std::nullopt) {
        startAfreshIfLoaded(camera);
        if (now >= g_askAt) {
            g_askAt = now + kAskEvery;
            g_ownView = g_calls.ownView();
            if (g_out)
                run(Again, g_manifest->view->again, kept);
        }
        if (!g_calls.cameraTaken())
            stepView(*pose, seconds, kept);
    }
    xm::red4::release(kept, kAtOnceMs);
}

void drive()
{
    for (;;) {
        // Off and at the eyes, or no save in: nothing asked of the game.
        if ((!xm::modules::otherViewWanted() && !g_out && !g_now) || !g_calls.ready()) {
            tellEyes(std::nullopt);
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        std::string why;
        if (!xm::red4::onGameThread(moveView, kTickWait, why)) // a load: its next tick waited for again
            std::this_thread::sleep_for(kIdle);
    }
}

} // namespace

void start(const xm::red4::Manifest& manifest, const xm::modules::FactorChoice& factor, Calls calls)
{
    g_manifest = &manifest;
    g_factor = &factor;
    g_calls = std::move(calls);
    std::thread(drive).detach();
}

std::optional<std::array<double, 3>> eyes()
{
    const std::lock_guard lock(g_eyesLock);
    return g_eyes;
}

} // namespace thirdperson
