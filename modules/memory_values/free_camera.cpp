// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "free_camera.hpp"

#include "game.hpp"
#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "../common/free_camera.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace freecamera {
namespace {

using namespace game;
namespace freecam = xm::modules::freecam; // the pace and speed every kit's free camera shares

constexpr std::size_t kFloats = 16;        // the matrix: right, up, forward and place, four floats each
constexpr std::size_t kPlaceRow = 12;      // the place's first float
constexpr std::size_t kRightRow = 0, kForwardRow = 8;
constexpr std::size_t kInputFloats = 4;          // the movement input: left, (unused), back, (unused)
constexpr std::size_t kLeftAt = 0, kBackAt = 2; // the movement input's floats: left, back (each -1 to 1)

constexpr std::size_t kAxes = 3;          // a place's floats

bool g_on = false; // the switch (read through atomic_ref)
std::atomic<bool> g_active{false}; // on: the holds written (written by the driver only; read by the worker and the overlay)
std::mutex g_placeLock;
float g_place[kAxes] = {}; // the driven camera's place while g_active, for the overlay's view (under g_placeLock)

void publish(const float (&place)[kAxes])
{
    const std::scoped_lock lock(g_placeLock);
    std::copy_n(place, kAxes, g_place);
}

const xm::memory::FreeCamera& line() { return *g_manifest->freeCamera; }

// A camera's matrix at the camera line's offset from that place; none unread or not numbers (a loading screen).
std::optional<std::uintptr_t> matrixAt(const xm::memory::Place& place)
{
    const auto at = addressOf(place);
    return at ? std::optional(*at + g_manifest->camera->matrix) : std::nullopt;
}

bool readMatrix(const xm::memory::Place& place, float (&matrix)[kFloats])
{
    const auto at = matrixAt(place);
    return at && readBytes(*at, matrix, sizeof matrix) && std::ranges::all_of(matrix, [](float v) { return std::isfinite(v); });
}

// What the freecameraactions line's bits ask now (the player's jump, crouch and run keys, as the game reads them).
struct Actions {
    bool up = false, down = false, fast = false;
};
Actions actions()
{
    const auto& camera = line();
    std::uint64_t bits = 0;
    const auto at = camera.actions ? addressOf(*camera.actions) : std::nullopt;
    if (!at || !readBytes(*at, &bits, sizeof bits))
        return {};
    const auto set = [&](int bit) { return bit >= 0 && (bits >> bit & 1) != 0; };
    return {set(camera.up), set(camera.down), set(camera.fast)};
}

// The holds' values written (each time: a load remakes their objects); each one's own read before its first write, again
// while unread (not made yet), so that none is left held once off. False when one held before is not there any more.
bool hold(std::vector<std::optional<std::uint32_t>>& own)
{
    bool there = true;
    const auto& holds = line().holds;
    own.resize(holds.size());
    for (std::size_t i = 0; i < holds.size(); ++i) {
        if (!own[i])
            own[i] = valueAt(holds[i].place, holds[i].kind);
        if (own[i])
            there &= setValue(holds[i].place, holds[i].kind, holds[i].value);
    }
    return there;
}

void giveBack(std::vector<std::optional<std::uint32_t>>& own)
{
    const auto& holds = line().holds;
    for (std::size_t i = 0; i < holds.size() && i < own.size(); ++i)
        if (own[i])
            setValue(holds[i].place, holds[i].kind, *own[i]);
    own.clear();
}

// The place moved for `seconds` as the game's movement input and action requests say, along the game camera `game`'s
// view; false when the input cannot be read (the place left as it is).
bool moveAlongView(float (&place)[kAxes], const float (&game)[kFloats], float seconds)
{
    float input[kInputFloats] = {};
    const auto moveAt = addressOf(line().move);
    if (!moveAt || !readBytes(*moveAt, input, sizeof input))
        return false;
    const Actions asked = actions();
    const float forward = -input[kBackAt], right = -input[kLeftAt];
    const float step = (asked.fast ? freecam::kFastSpeed : freecam::kSpeed) * seconds;
    for (std::size_t i = 0; i < kAxes; ++i)
        place[i] += (game[kForwardRow + i] * forward + game[kRightRow + i] * right) * step;
    place[g_manifest->camera->yUp ? 1 : 2] += (float(asked.up) - float(asked.down)) * step; // straight up or down
    return true;
}

// The camera driven about 60 times a second while the switch is on: it looks where the game's camera looks, and goes
// forward or sideways as the game's movement input says (only with the game in front and the menu closed). The game's
// camera or what is held gone for kGoneFrames: a load, the view is the game's again.
void drive()
{
    constexpr int kGoneFrames = 30; // about half a second: not a read missed once
    int gone = 0;
    float place[kAxes] = {};
    std::vector<std::optional<std::uint32_t>> own; // the holds' own values, while active
    freecam::Frames frames;
    for (;;) {
        const float seconds = frames.next();
        const bool wanted = std::atomic_ref(g_on).load();
        float game[kFloats];
        if (wanted != g_active) {
            if (!wanted) {
                giveBack(own);
                g_active = false;
                say("free camera: off");
                continue;
            }
            if (!readMatrix(g_manifest->camera->place, game))
                continue; // no camera yet (a load): tried again at the next frame
            std::copy_n(game + kPlaceRow, kAxes, place);
            publish(place);
            g_active = true;
            say("free camera: on");
        }
        if (!g_active)
            continue;
        const bool held = hold(own);
        const bool seen = readMatrix(g_manifest->camera->place, game);
        gone = held && seen ? 0 : gone + 1;
        if (gone >= kGoneFrames) {
            gone = 0;
            giveBack(own);
            g_active = false;
            std::atomic_ref(g_on).store(false);
            say("free camera: off, a load");
            g_host->notify(xm::tr(freecam::kTakenBack));
            continue;
        }
        if (!seen)
            continue;
        const auto window = static_cast<HWND>(g_host->window());
        if (!g_host->menuOpen() && xm::gameInFront(window) && moveAlongView(place, game, seconds))
            publish(place);
        std::copy_n(place, kAxes, game + kPlaceRow);
        if (const auto view = matrixAt(line().view))
            writeBytes(*view, game, sizeof game);
    }
}

} // namespace

bool holds(std::uintptr_t address)
{
    return g_manifest->freeCamera && g_active &&
           std::ranges::any_of(line().holds, [&](const xm::memory::FreeCamera::Held& held) { return addressOf(held.place) == address; });
}

void placeInto(float* place)
{
    if (!g_active)
        return;
    const std::scoped_lock lock(g_placeLock);
    std::copy_n(g_place, kAxes, place);
}

void start(const PwHost* host)
{
    if (!g_manifest->freeCamera)
        return;
    PwPage* world = host->page(host->root, "World");
    host->toggle(world, "Free camera", &g_on);
    host->describe(world, freecam::kLine);
    std::thread(drive).detach();
}

} // namespace freecamera
