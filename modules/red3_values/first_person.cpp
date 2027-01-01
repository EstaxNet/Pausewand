// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "first_person.hpp"

#include "red3/console.hpp"
#include "red3/objects.hpp"
#include "red3/player_camera.hpp"
#include "../common/free_camera.hpp"
#include "../common/module.hpp"
#include "../common/steadied.hpp"
#include "../common/view_row.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace firstperson {
namespace {

using Three = xm::modules::Steadied::Three;
namespace objects = xm::red3::objects;
using xm::modules::freecam::kRadiansPerDegree;

constexpr double kCut = 0.6;          // m between two pictures: the head went elsewhere, nothing to smooth
constexpr double kPastTheBack = 0.33; // m further ahead when they look behind them: past what is on their back
constexpr float kNearest = 0.05f;     // m: what is closer is not drawn, the eyes just ahead of their own collar
constexpr double kFurthest = 50;      // m from the head: a camera there is not as this kit knows it
constexpr float kTurnFrom = 40;       // degrees between the body and the look: closer, the body stays
constexpr float kAskedAgain = 5;      // degrees the look has to move for the body to be asked again, if it did not turn
constexpr auto kLookAgain = std::chrono::seconds(1); // what is worn: a helmet or a haircut changed meanwhile
constexpr unsigned kTicksWithout = 5; // of the engine's, no picture from the eyes: another camera films

const xm::red3::Manifest* g_manifest = nullptr; // these two set once, before the worker's first pass
std::function<std::optional<bool>(const std::string&)> g_flag;

// The character as the camera needs them, found by the worker, then only read.
struct Known {
    std::uintptr_t character = 0, placeAt = 0;
    std::function<std::optional<std::array<float, 3>>()> head;
};
std::mutex g_lock; // guards it
std::shared_ptr<const Known> g_known;
std::shared_ptr<const Known> knownNow()
{
    const std::lock_guard lock(g_lock);
    return g_known;
}
std::atomic<bool> g_lost{false};    // the character is gone: to be found again
std::atomic<bool> g_strange{false}; // the camera's answer was not as expected, and was left alone
std::atomic<float> g_yaw{0};        // where the player looks
std::atomic<unsigned> g_pictures{0}; // seen from the eyes so far

// Said when it changes, by the worker.
void say(const std::string& text)
{
    static std::string last;
    xm::modules::sayChanged(last, "first person: " + text);
}

// On the game's thread, with what its camera just answered.
void atTheEyes(xm::red3::PlayerCamera& camera)
{
    const std::shared_ptr<const Known> known = knownNow();
    if (!known)
        return;
    const auto stands = objects::placeKept(known->placeAt);
    const auto faces = objects::headingKept(known->placeAt);
    const auto head = stands && faces ? known->head() : std::nullopt;
    if (!head) {
        g_lost = true;
        return;
    }
    const Three skull{(*head)[0], (*head)[1], (*head)[2]}, actor{(*stands)[0], (*stands)[1], (*stands)[2]};
    const double away = std::hypot(camera.place[0] - skull[0], camera.place[1] - skull[1], camera.place[2] - skull[2]);
    g_strange = !(away < kFurthest) || !std::isfinite(camera.pitch) || !std::isfinite(camera.yaw) || !(camera.farthest > kNearest);
    if (g_strange)
        return;
    g_yaw = camera.yaw;
    const double pitch = camera.pitch * kRadiansPerDegree, yaw = camera.yaw * kRadiansPerDegree;
    const double ahead = g_manifest->eyes->ahead / xm::modules::kCmPerMetre + kPastTheBack * (1 - std::cos((camera.yaw - *faces) * kRadiansPerDegree)) / 2;
    const double up = g_manifest->eyes->up / xm::modules::kCmPerMetre;
    static xm::modules::Steadied steadied(kCut); // the game's thread only
    Three eyes = steadied.at(skull, actor);
    eyes[0] += -std::sin(yaw) * (std::cos(pitch) * ahead - std::sin(pitch) * up);
    eyes[1] += std::cos(yaw) * (std::cos(pitch) * ahead - std::sin(pitch) * up);
    eyes[2] += std::sin(pitch) * ahead + std::cos(pitch) * up;
    for (std::size_t i = 0; i < eyes.size(); ++i)
        camera.place[i] = static_cast<float>(eyes[i]);
    camera.nearest = kNearest;
    camera.ownNearest = true;
    ++g_pictures;
}

// The character now; none, said why, when the game lacks some of it.
std::shared_ptr<const Known> find()
{
    const auto spot = objects::spot(g_manifest->position);
    if (!spot)
        return nullptr; // no character yet
    std::string why;
    auto known = std::make_shared<Known>(Known{spot->object, spot->placeAt, objects::boneOf(spot->object, g_manifest->eyes->bone, why)});
    if (!known->head)
        return say(why), nullptr;
    static const std::string missing = xm::red3::followPlayerCamera(atTheEyes);
    return missing.empty() ? known : (say(missing), nullptr);
}

// The angle between two looks, 0 to 180 degrees.
float apart(float a, float b) { return std::abs(std::remainder(a - b, 360.0f)); }

// The character asked to face where the player looks, once they stand still: walking, they face where they go.
void face(const Known& known)
{
    static std::optional<float> asked;
    const xm::red3::EyesLine& line = *g_manifest->eyes;
    const auto faces = objects::headingKept(known.placeAt);
    const float look = g_yaw;
    if (!line.turn || !faces || g_flag(line.still) != true || apart(*faces, look) < kTurnFrom) {
        asked.reset();
        return;
    }
    if (asked && apart(*asked, look) < kAskedAgain)
        return;
    asked = look;
    xm::red3::ScriptCall turn = *line.turn;
    std::ranges::replace(turn.arguments, std::string("{yaw}"), std::format("{:.1f}", look));
    if (std::string why; !objects::callEach({known.character}, {turn}, why) || !why.empty())
        say(why);
}

std::vector<objects::Worn> g_done; // what is worn on the head, as showHead last left it (the worker's)

// What is worn on the head drawn or not: done at each change, and looked at again meanwhile.
void showHead(bool shown)
{
    static bool was = true; // as the game has it
    static std::chrono::steady_clock::time_point next;
    const auto now = std::chrono::steady_clock::now();
    if (g_manifest->eyes->hidden.empty() || (shown == was && (shown || now < next)))
        return;
    if (shown != was)
        g_done.clear();
    next = now + kLookAgain;
    if (std::string why; !objects::showWorn(g_manifest->inventory, g_manifest->eyes->hidden, g_manifest->items, shown, g_done, why))
        return say(why); // tried again at the next pass
    was = shown;
}

// Whether the game draws from the eyes now. Another camera filming (a scene this kit is not told of): the engine ticks, with
// no picture from them. Counted in ticks: two passes may follow at once (a job between them), and a stalled game draws
// nothing at all.
bool picturesFromEyes()
{
    static unsigned seen = 0, seenAt = 0;
    const unsigned pictures = g_pictures, ticks = xm::red3::ticks();
    if (std::exchange(seen, pictures) != pictures)
        seenAt = ticks;
    return pictures != 0 && ticks - seenAt < kTicksWithout;
}

} // namespace

void add(const PwHost* host, const xm::red3::Manifest& manifest, std::function<std::optional<bool>(const std::string&)> flag)
{
    g_manifest = &manifest;
    g_flag = std::move(flag);
    xm::modules::addViewRow(host, manifest.eyes->label, xm::modules::View::ThirdPerson);
}

void pass(bool elsewhere)
{
    const bool wanted = xm::modules::otherViewWanted() && !elsewhere &&
                        std::ranges::none_of(g_manifest->eyes->filmed, [](const std::string& flag) { return g_flag(flag) == true; });
    std::shared_ptr<const Known> known = knownNow(); // the worker alone changes it
    if (const bool lost = g_lost.exchange(false); wanted && (!known || lost)) {
        known = find();
        g_done.clear(); // another character's, after a load
    }
    if (!wanted)
        known = nullptr;
    {
        const std::lock_guard lock(g_lock);
        g_known = known;
    }
    if (g_strange)
        say("the game's camera is not as expected: its view is left alone");
    const bool pictures = picturesFromEyes(); // asked at each pass: it counts from one to the next
    const bool atEyes = known && pictures;
    showHead(!atEyes);
    if (atEyes)
        face(*known);
}

} // namespace firstperson
