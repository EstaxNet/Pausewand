// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "first_person.hpp"

#include "free_camera.hpp"
#include "game.hpp"
#include "core/detour.hpp"
#include "../common/free_camera.hpp"
#include "../common/steadied.hpp"
#include "../common/view_row.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace firstperson {
namespace {

using namespace game;
using Three = xm::modules::Steadied::Three;

constexpr double kCut = 0.6;      // m between two pictures: the head went elsewhere, nothing to smooth
constexpr double kFurthest = 10;  // m from the character: a head there is not theirs (a body not made yet)
constexpr float kLookedAt = 10;   // m ahead of the eyes: the place the body is made to face
constexpr float kSteepest = static_cast<float>(80 * xm::modules::freecam::kRadiansPerDegree); // the look's angles, up and down

using PointOf = void (*)(std::uintptr_t character, float* matrix, const std::uint32_t* point, int count);
using Face = void (*)(std::uintptr_t character, bool target);
using Fades = bool (*)(void*, void*, std::uintptr_t, std::uintptr_t);

// The game's functions, set by the worker before the detours that read them.
PointOf g_pointOf = nullptr;
Face g_face = nullptr;
std::atomic<void*> g_fades{nullptr}; // the game's own, run while the view is its own

std::atomic<bool> g_fromEyes{false}; // the last picture was drawn from the eyes (written by the game's thread)
std::mutex g_placeLock;
float g_place[3] = {}; // where the eyes were in it (under g_placeLock), for the overlay

// Below, the game's thread only.
float g_lookedAt[4] = {};             // the place looked at, as the game keeps a target's
std::vector<std::uintptr_t> g_hidden; // by the line's parts: the flags of what is not drawn there, 0 none
std::vector<std::uintptr_t> g_masked; // by the line's masks: the byte whose bit is set by us, 0 none
struct Limits {
    std::uintptr_t follow = 0;
    float lowest = 0, highest = 0;
};
std::optional<Limits> g_limits; // the look's own angles, while ours are there

const xm::memory::Eyes& line() { return *g_manifest->eyes; }

// Where what is drawn for a part of the character's model keeps its flags; 0 without that part.
std::uintptr_t flagsOf(std::uintptr_t character, std::uint32_t part)
{
    const auto model = readPointer(character + line().model);
    const auto worn = model && *model ? readPointer(*model + line().parts + part * sizeof(void*)) : std::nullopt;
    const auto drawn = worn && *worn ? readPointer(*worn + line().drawn) : std::nullopt;
    return drawn && *drawn ? *drawn + line().flags : 0;
}

// That bit of what is at the address made so; false when it was already, or cannot be written.
template <typename T>
bool setBit(std::uintptr_t address, T bit, bool on)
{
    const auto was = readAs<T>(address);
    const T now = on ? static_cast<T>(was.value_or(0) | bit) : static_cast<T>(was.value_or(0) & ~bit);
    return was && now != *was && writeBytes(address, &now, sizeof now);
}

constexpr std::uint32_t kDrawn = 1; // the flags' bit

// Where the line's masks are counted from; none without any.
std::optional<std::uintptr_t> masksOf(std::uintptr_t character)
{
    const auto bytes = line().masks.empty() ? std::nullopt : readPointer(character + line().masksAt);
    return bytes && *bytes ? bytes : std::nullopt;
}

// What is on the head not drawn: at each picture, another helmet or haircut coming meanwhile. What the game hid itself is
// not ours to give back.
void hideHead(std::uintptr_t character)
{
    g_hidden.resize(line().hidden.size());
    for (std::size_t i = 0; i < g_hidden.size(); ++i)
        if (const std::uintptr_t flags = flagsOf(character, line().hidden[i]); flags && setBit(flags, kDrawn, false))
            g_hidden[i] = flags;
    const auto bytes = masksOf(character);
    if (!bytes)
        return;
    g_masked.resize(line().masks.size());
    for (std::size_t i = 0; i < g_masked.size(); ++i)
        if (const auto& [offset, bit] = line().masks[i]; setBit(*bytes + offset, bit, true))
            g_masked[i] = *bytes + offset;
}

// The head drawn again: what is still where it was hidden (a part taken off is gone, with its flags).
void showHead()
{
    const auto character = addressOf(line().character);
    const auto bytes = character ? masksOf(*character) : std::nullopt;
    for (std::size_t i = 0; i < g_hidden.size(); ++i)
        if (g_hidden[i] && character && flagsOf(*character, line().hidden[i]) == g_hidden[i])
            setBit(g_hidden[i], kDrawn, true);
    for (std::size_t i = 0; i < g_masked.size(); ++i)
        if (g_masked[i] && bytes && *bytes + line().masks[i].first == g_masked[i])
            setBit(g_masked[i], line().masks[i].second, false);
    g_hidden.clear();
    g_masked.clear();
}

// The matrix of the camera about to be drawn, while it is the one that follows the character (the camera line's); none for
// another (a scene's).
std::optional<Matrix> followingMatrix(std::uintptr_t shown)
{
    const auto own = addressOf(g_manifest->camera->place);
    const auto picture = matrixOf(shown), follows = own ? matrixOf(*own) : std::nullopt;
    const bool same = picture && follows && std::ranges::equal(picture->at, follows->at); // as numbers: one may hold 0, the other -0
    return same ? picture : std::nullopt;
}

// Where the character's head is, its swing softened; none when it is not near them.
std::optional<Three> headOf(std::uintptr_t character)
{
    float actor[3] = {};
    const auto stands = addressOf(*g_manifest->position);
    if (!stands || !readBytes(*stands, actor, sizeof actor))
        return std::nullopt;
    Matrix point;
    g_pointOf(character, point.at, &line().pointId, 1);
    const float* const skull = point.at + Matrix::kPlaceRow;
    if (!(std::hypot(skull[0] - actor[0], skull[1] - actor[1], skull[2] - actor[2]) < kFurthest))
        return std::nullopt;
    static xm::modules::Steadied steadied(kCut);
    return steadied.at({skull[0], skull[1], skull[2]}, {actor[0], actor[1], actor[2]});
}

// The camera about to be drawn moved to the eyes; false, left alone, when the player does not want it, when it is not the
// one that follows the character, or when something is not as expected.
bool toTheEyes(std::uintptr_t settled)
{
    if (!xm::modules::otherViewWanted() || freecamera::isOn())
        return false;
    const auto character = addressOf(line().character), shown = readPointer(settled + line().shownAt);
    auto picture = character && shown && *shown ? followingMatrix(*shown) : std::nullopt;
    const auto head = picture ? headOf(*character) : std::nullopt;
    if (!head)
        return false;
    float* const place = picture->at + Matrix::kPlaceRow;
    const float *const ahead = picture->at + Matrix::kForwardRow, *const up = picture->at + Matrix::kUpRow;
    for (std::size_t i = 0; i < head->size(); ++i) {
        place[i] = static_cast<float>((*head)[i] + (ahead[i] * line().ahead + up[i] * line().up) / xm::modules::kCmPerMetre);
        g_lookedAt[i] = place[i] + ahead[i] * kLookedAt;
    }
    g_lookedAt[3] = 1;
    if (!writeBytes(*shown + g_manifest->camera->matrix, picture->at, sizeof picture->at))
        return false;
    {
        const std::scoped_lock lock(g_placeLock);
        std::copy_n(place, std::size(g_place), g_place);
    }
    hideHead(*character);
    return true;
}

// After shown='s function.
void onShown(void* settled)
{
    const bool fromEyes = toTheEyes(reinterpret_cast<std::uintptr_t>(settled));
    if (g_fromEyes.exchange(fromEyes) && !fromEyes)
        showHead();
}

// Whether each of the line's free bytes holds its value: not riding, on no ladder...
bool freeToTurn(std::uintptr_t character)
{
    return std::ranges::all_of(line().turn->free, [&](const auto& byte) {
        std::optional<std::uintptr_t> at = character;
        for (std::size_t i = 0; i + 1 < byte.first.size() && at; ++i)
            at = readPointer(*at + byte.first[i]);
        return at && readAs<std::uint8_t>(*at + byte.first.back()) == byte.second;
    });
}

// After turn='s first function, which made the character face their target, or none: then what the player looks at. Undone by
// that function itself at its next call, once the view is the game's again.
void onTargets(void* targets)
{
    const xm::memory::Eyes::Turn& turn = *line().turn;
    if (!g_fromEyes || readAs<std::uint8_t>(reinterpret_cast<std::uintptr_t>(targets) + turn.locked) != 0)
        return;
    const auto character = addressOf(line().character);
    if (character && freeToTurn(*character) && writeBytes(*character + turn.at, g_lookedAt, sizeof g_lookedAt))
        g_face(*character, true);
}

// The look's lowest and highest angles, in what follows the character.
void setLimits(std::uintptr_t follow, float lowest, float highest)
{
    writeBytes(follow + line().follow->lowest, &lowest, sizeof lowest);
    writeBytes(follow + line().follow->highest, &highest, sizeof highest);
}

// Before follow='s function. Trailing behind, the camera would turn by itself as the character steps aside; and its look does
// not go as far down as one's own.
void beforeFollow()
{
    const xm::memory::Eyes::Follow& fields = *line().follow;
    const auto camera = addressOf(g_manifest->camera->place);
    const auto follow = camera ? readPointer(*camera + fields.at) : std::nullopt;
    if (!follow || !*follow)
        return;
    if (g_limits && g_limits->follow != *follow)
        g_limits.reset();
    const bool fromEyes = g_fromEyes;
    if (!fromEyes && !g_limits)
        return;
    const auto lowest = readAs<float>(*follow + fields.lowest), highest = readAs<float>(*follow + fields.highest);
    if (!lowest || !highest)
        return;
    constexpr std::uint8_t kNot = 0; // written again by the game from its own setting, before each call
    constexpr float kLowest = -kSteepest;
    if (!g_limits)
        g_limits = Limits{*follow, *lowest, *highest};
    // Written by the game meanwhile (another camera setting: a mount, a place): those are the ones to give back.
    if (*lowest != kLowest)
        g_limits->lowest = *lowest;
    if (*highest != kSteepest)
        g_limits->highest = *highest;
    if (!fromEyes) {
        setLimits(*follow, g_limits->lowest, g_limits->highest);
        g_limits.reset();
        return;
    }
    writeBytes(*follow + fields.trails, &kNot, sizeof kNot);
    setLimits(*follow, kLowest, kSteepest);
}

// In place of fades='s function: a camera behind the character makes what comes near it fade, a foe's face would.
bool fades(void* model, void* out, std::uintptr_t third, std::uintptr_t fourth)
{
    return !g_fromEyes && reinterpret_cast<Fades>(g_fades.load())(model, out, third, fourth);
}

// The functions detoured, the one that moves the camera last; what could not be is said, and the view goes without it.
void detourAll()
{
    std::string failed;
    const auto made = [&](const std::string& name, auto detour) {
        const std::string why = detourNamed(name, detour);
        if (!why.empty())
            failed += std::format("; {} not detoured: {}", name, why);
        return why.empty();
    };
    g_pointOf = reinterpret_cast<PointOf>(baseNamed(line().point));
    if (!g_pointOf)
        return say(std::format("first person: {}: {}", line().point, kNoSignature));
    if (line().follow)
        made(line().follow->function, [](std::uintptr_t code) { return xm::detour::callBefore(code, beforeFollow); });
    if (!line().fades.empty())
        made(line().fades, [](std::uintptr_t code) { return xm::detour::replaceWith(code, reinterpret_cast<const void*>(&fades), g_fades); });
    if (line().turn) {
        g_face = reinterpret_cast<Face>(baseNamed(line().turn->face));
        if (g_face)
            made(line().turn->targets, [](std::uintptr_t code) { return xm::detour::callAfter(code, onTargets); });
        else
            failed += std::format("; {}: {}", line().turn->face, kNoSignature);
    }
    const bool ready = made(line().shown, [](std::uintptr_t code) { return xm::detour::callAfter(code, onShown); });
    say(std::string("first person: ") + (ready ? "ready" : "left out") + failed);
}

} // namespace

void start(const PwHost* host)
{
    if (g_manifest->eyes)
        xm::modules::addViewRow(host, line().label, xm::modules::View::ThirdPerson);
}

void pass()
{
    static bool tried = false;
    if (g_manifest->eyes && !tried && xm::modules::otherViewWanted()) {
        tried = true;
        detourAll();
    }
}

void placeInto(float* place)
{
    if (!g_fromEyes)
        return;
    const std::scoped_lock lock(g_placeLock);
    std::copy_n(g_place, std::size(g_place), place);
}

} // namespace firstperson
