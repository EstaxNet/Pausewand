// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "first_person.hpp"

#include "objects.hpp"
#include "switch_groups.hpp"
#include "core/detour.hpp"
#include "core/own_memory.hpp"
#include "unreal/attachment.hpp"
#include "unreal/calls.hpp"
#include "../common/module.hpp"
#include "../common/view_row.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace firstperson {
namespace {

using xm::modules::g_host;
using Three = std::array<double, 3>;
using ViewPoint = void (*)(void* player, void* view, std::uintptr_t, std::uintptr_t); // its later arguments, on an older engine, passed on

constexpr DWORD kLookMs = 50;                // the choice looked at
constexpr unsigned long long kFindMs = 1000; // what it needs found again (a load makes another character, an outfit other parts)
constexpr float kSettle = 0.06f;             // seconds: the head's swing around the character, all but 1/e of it gone by then
constexpr double kCut = 60;                  // cm between two pictures: the head went elsewhere, nothing to smooth
constexpr int kDeepest = 6;                  // parts hung on parts hung on the character

const xm::ManifestEyes* g_line = nullptr; // set once, before the thread starts
std::atomic<void*> g_original{nullptr};

// A function without side effects asked on the game's thread: its parameters, filled once, and where its answer goes.
struct Asked {
    std::uintptr_t object = 0, function = 0;
    std::vector<std::uint8_t> params;
    std::size_t out = 0;
};
// What the view needs, found on the holder's thread, then only read.
struct Known {
    std::uintptr_t pawn = 0;
    std::uintptr_t controllerAt = 0, pawnAt = 0;     // the local player's controller, and its character, as they are now
    std::uintptr_t controller = 0;
    std::uintptr_t targetAt = 0, pendingAt = 0;      // what the camera manager looks at, and blends to
    std::int32_t place = 0, turn = 0;                // in the view given back
    bool doubles = true;
    Asked head, actor;
};

std::mutex g_lock; // guards these two
std::shared_ptr<Known> g_known;
std::optional<Three> g_eyes;

Three threeIn(const std::uint8_t* at, bool doubles)
{
    Three three{};
    for (std::size_t i = 0; i < three.size(); ++i)
        if (doubles) {
            std::memcpy(&three[i], at + i * sizeof(double), sizeof(double));
        } else {
            float narrow = 0;
            std::memcpy(&narrow, at + i * sizeof(float), sizeof(float));
            three[i] = narrow;
        }
    return three;
}

void writeThree(std::uint8_t* at, const Three& three, bool doubles)
{
    for (std::size_t i = 0; i < three.size(); ++i)
        if (const float narrow = static_cast<float>(three[i]); doubles)
            std::memcpy(at + i * sizeof(double), &three[i], sizeof(double));
        else
            std::memcpy(at + i * sizeof(float), &narrow, sizeof(float));
}

std::optional<Three> answerOf(Asked& asked, bool doubles)
{
    if (!calls::callHere(asked.object, asked.function, asked.params.data()))
        return std::nullopt;
    return threeIn(asked.params.data() + asked.out, doubles);
}

// The head's place around the character, its swing softened: the character's own place, which moves evenly, is not.
Three steadied(const Three& head, const Three& actor)
{
    static Three last{}; // the game's thread only
    static std::chrono::steady_clock::time_point at;
    const auto now = std::chrono::steady_clock::now();
    const double part = 1 - std::exp(-std::chrono::duration<float>(now - std::exchange(at, now)).count() / kSettle);
    Three eyes;
    const Three around{head[0] - actor[0], head[1] - actor[1], head[2] - actor[2]};
    const bool cut = !objects::within(around, last, kCut);
    for (std::size_t i = 0; i < eyes.size(); ++i) {
        last[i] = cut ? around[i] : last[i] + (around[i] - last[i]) * part;
        eyes[i] = actor[i] + last[i];
    }
    return eyes;
}

// The eyes for that view: the head's place, then ahead along the look (the neck turns with it) and up.
std::optional<Three> eyesFor(Known& known, const std::uint8_t* view)
{
    const auto head = answerOf(known.head, known.doubles), actor = answerOf(known.actor, known.doubles);
    if (!head || !actor)
        return std::nullopt;
    const Three turn = threeIn(view + known.turn, known.doubles); // pitch, yaw, roll
    const double pitch = turn[0] * xm::unreal::kRadiansPerDegree, yaw = turn[1] * xm::unreal::kRadiansPerDegree;
    Three eyes = steadied(*head, *actor);
    eyes[0] += std::cos(pitch) * std::cos(yaw) * g_line->ahead - std::sin(pitch) * std::cos(yaw) * g_line->up;
    eyes[1] += std::cos(pitch) * std::sin(yaw) * g_line->ahead - std::sin(pitch) * std::sin(yaw) * g_line->up;
    eyes[2] += std::sin(pitch) * g_line->ahead + std::cos(pitch) * g_line->up;
    return eyes;
}

std::uintptr_t pointerAt(std::uintptr_t address) { return xm::own_memory::readPointer(address).value_or(0); }

// In place of the game's function, on its thread, before each picture.
void viewPoint(void* player, void* view, std::uintptr_t third, std::uintptr_t fourth)
{
    reinterpret_cast<ViewPoint>(g_original.load())(player, view, third, fourth);
    std::shared_ptr<Known> known;
    if (xm::modules::otherViewWanted()) {
        const std::lock_guard lock(g_lock);
        known = g_known;
    }
    std::optional<Three> eyes;
    if (known && pointerAt(known->controllerAt) == known->controller && pointerAt(known->pawnAt) == known->pawn) {
        // What it blends to counts at once, as it does for bOwnerNoSee: the head is never missing from a view outside.
        const std::uintptr_t pending = pointerAt(known->pendingAt);
        if ((pending ? pending : pointerAt(known->targetAt)) == known->pawn)
            eyes = eyesFor(*known, static_cast<std::uint8_t*>(view));
    }
    if (eyes)
        writeThree(static_cast<std::uint8_t*>(view) + known->place, *eyes, known->doubles);
    const std::lock_guard lock(g_lock);
    g_eyes = eyes;
}

// Said when it changes, by the holder's thread.
void say(const std::string& text)
{
    static std::string last;
    xm::modules::sayChanged(last, "first person: " + text);
}

// The function of that name made ready to be asked; none when the object has not got it.
std::optional<Asked> asked(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name, const std::vector<std::string>& args)
{
    Asked made{.object = object, .function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0};
    if (!made.function || !calls::fillParams(ue, objects::gameRead(g_host), made.function, args, made.params).empty())
        return std::nullopt;
    const auto fields = ue.fields(made.function);
    const auto out = std::ranges::find(fields, std::string("ReturnValue"), &xm::unreal::Field::name);
    if (out == fields.end() || static_cast<std::size_t>(out->offset + out->size) > made.params.size())
        return std::nullopt;
    made.out = static_cast<std::size_t>(out->offset);
    return made;
}

// Everything the view needs of that character; none, said why, when the game lacks some of it.
std::shared_ptr<Known> find(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    auto known = std::make_shared<Known>();
    known->pawn = pawn;
    known->controller = objects::controllerOf(ue, *g_host, pawn);
    const std::uintptr_t player = known->controller ? objects::follow(ue, *g_host, known->controller, std::string_view("Player")) : 0;
    const std::uintptr_t manager = known->controller ? objects::follow(ue, *g_host, known->controller, std::string_view("PlayerCameraManager")) : 0;
    const std::uintptr_t mesh = objects::follow(ue, *g_host, pawn, std::string_view("Mesh"));
    if (!mesh)
        return nullptr; // a title screen's pawn
    if (!player || !manager)
        return say("no local player or camera on this character"), nullptr;
    known->controllerAt = objects::fieldAddress(ue, *g_host, player, "PlayerController");
    known->pawnAt = objects::fieldAddress(ue, *g_host, known->controller, "Pawn");
    known->targetAt = objects::fieldAddress(ue, *g_host, manager, "ViewTarget.Target");
    known->pendingAt = objects::fieldAddress(ue, *g_host, manager, "PendingViewTarget.Target");
    const auto view = objects::fieldAt(ue, *g_host, manager, "ViewTarget.POV");
    const auto place = view ? objects::fieldOf(ue, view->field.structure, "Location") : std::nullopt;
    const auto turn = view ? objects::fieldOf(ue, view->field.structure, "Rotation") : std::nullopt;
    auto head = asked(ue, mesh, "GetSocketLocation", {"name:" + g_line->bone});
    auto actor = asked(ue, pawn, "K2_GetActorLocation", {});
    if (!known->controllerAt || !known->pawnAt || !known->targetAt || !known->pendingAt || !place || !turn || !head || !actor)
        return say("the engine's view or body is not as expected"), nullptr;
    known->place = place->offset;
    known->turn = turn->offset;
    known->doubles = place->size == 3 * sizeof(double);
    known->head = std::move(*head);
    known->actor = std::move(*actor);
    if (!g_original.load()) {
        const std::uintptr_t function = pointerAt(pointerAt(player) + static_cast<std::uintptr_t>(g_line->slot) * sizeof(void*));
        if (const std::string failed = xm::detour::replaceWith(function, reinterpret_cast<const void*>(&viewPoint), g_original); !failed.empty())
            return say("the view's function cannot be followed: " + failed), nullptr;
    }
    return known;
}

// The character's parts of the line's names, and all that hangs on them (`within` one of them): a head's hair, its helmet.
void partsUnder(const xm::unreal::Reader& ue, std::uintptr_t component, int depth, bool within, std::vector<std::uintptr_t>& found)
{
    if (!component || depth > kDeepest)
        return;
    if (within = within || std::ranges::contains(g_line->hidden, ue.nameOf(component)); within)
        found.push_back(component);
    const std::uintptr_t children = objects::fieldAddress(ue, *g_host, component, "AttachChildren");
    if (children)
        for (const std::uintptr_t at : objects::arrayElements(*g_host, children, sizeof(void*)))
            partsUnder(ue, pointerAt(at), depth + 1, within, found);
}

// A part hidden from its owner's view, and whether it was made to cast its shadow while hidden.
struct Hidden {
    std::uintptr_t part = 0;
    std::int32_t index = -1;
    bool shadowed = false;
};
std::vector<Hidden> g_hidden; // the holder's thread only

// A part's function called with those arguments: its answer's bytes, empty without one; none, said why, when it was not.
std::optional<std::vector<std::uint8_t>> callOn(const xm::unreal::Reader& ue, std::uintptr_t part, const std::string& name,
                                                const std::vector<std::string>& args)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(part), name);
    std::vector<std::uint8_t> params;
    const std::string failed = function ? objects::callFilled(ue, *g_host, part, function, args, params) : "no such function";
    if (!failed.empty())
        return say(std::format("{} on {}: {}", name, ue.nameOf(part), failed)), std::nullopt;
    return objects::returned(ue, function, params);
}

// The same, for a function that takes a bool.
bool setOn(const xm::unreal::Reader& ue, std::uintptr_t part, const char* name, bool value)
{
    return callOn(ue, part, name, {value ? "true" : "false"}).has_value();
}

// The head's parts hidden from their owner's view, but those the game hides itself. A part it made since is done at the
// next pass.
void hideHead(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    std::vector<std::uintptr_t> parts;
    partsUnder(ue, objects::follow(ue, *g_host, pawn, std::string_view("RootComponent")), 0, false, parts);
    std::erase_if(g_hidden, [&](const Hidden& hidden) { return !objects::alive(ue, *g_host, hidden.part, hidden.index); });
    const auto isOn = [&](std::uintptr_t part, std::string_view field) { // unread: as if on, left alone
        const auto at = objects::fieldAt(ue, *g_host, part, field);
        return !at || objects::boolAt(*g_host, at->address, at->field).value_or(true);
    };
    for (const std::uintptr_t part : parts) {
        if (isOn(part, "bOwnerNoSee"))
            continue;
        auto hidden = std::ranges::find(g_hidden, part, &Hidden::part);
        if (hidden == g_hidden.end())
            hidden = g_hidden.insert(hidden, {part, objects::indexOf(*g_host, part)});
        if (!isOn(part, "bCastHiddenShadow") && setOn(ue, part, "SetCastHiddenShadow", true)) // the shadow first: it never goes
            hidden->shadowed = true;
        setOn(ue, part, "SetOwnerNoSee", true);
    }
}

// Those parts shown again, wherever they hang now, their shadow as it was; false while one is still to be.
bool showHead(const xm::unreal::Reader& ue)
{
    std::erase_if(g_hidden, [&](const Hidden& hidden) {
        return !objects::alive(ue, *g_host, hidden.part, hidden.index) ||
               (setOn(ue, hidden.part, "SetOwnerNoSee", false) && (!hidden.shadowed || setOn(ue, hidden.part, "SetCastHiddenShadow", false)));
    });
    return g_hidden.empty();
}

// The character made to face where they look while `wanted`, as the line says; given back to the game after: false when
// that is still to be done. Another character (a load) starts as the game made them. The holder's thread.
bool face(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool wanted)
{
    struct Faced {
        std::uintptr_t part = 0;
        std::int32_t index = -1;
        std::string answer; // the first function's, for the second
    };
    static std::optional<Faced> faced;
    if (!g_line->facing)
        return true;
    const auto& facing = *g_line->facing;
    const std::uintptr_t part = objects::follow(ue, *g_host, pawn, facing.part);
    if (faced && (faced->part != part || !objects::alive(ue, *g_host, faced->part, faced->index)))
        faced.reset();
    if (!part || faced.has_value() == wanted)
        return true;
    if (!wanted) {
        const bool given = callOn(ue, part, facing.giveBack, {faced->answer}).has_value();
        if (given)
            faced.reset();
        return given;
    }
    if (const auto said = callOn(ue, part, facing.take, facing.args)) { // not taken: tried again at the next pass
        std::int32_t answer = 0;
        std::memcpy(&answer, said->data(), std::min(said->size(), sizeof(answer)));
        faced = Faced{part, objects::indexOf(*g_host, part), std::to_string(answer)};
    }
    return true;
}

std::atomic<bool> g_owed{false}; // something not given back to the game yet (its thread held): tried again

// On the holder's thread: the head hidden before the view goes to the eyes, shown after it is back.
void pass(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const bool faced = face(ue, pawn, eyes().has_value());
    const bool on = xm::modules::otherViewWanted();
    std::shared_ptr<Known> known = on ? find(ue, pawn) : nullptr;
    if (known)
        hideHead(ue, pawn);
    {
        const std::lock_guard lock(g_lock);
        g_known = known;
    }
    const bool shown = known || showHead(ue);
    g_owed = !faced || !shown;
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEyes& line)
{
    g_line = &line;
    xm::modules::addViewRow(host, line.label, xm::modules::View::ThirdPerson);
    std::thread([&holder] {
        static std::atomic<bool> queued = false; // one pass waiting at most: the holder keeps it while no character is there
        std::pair<bool, bool> was; // the choice, and the view at the eyes
        for (unsigned long long passedAt = 0;; Sleep(kLookMs)) {
            const std::pair now{xm::modules::otherViewWanted(), eyes().has_value()};
            const bool again = (now.first || g_owed) && GetTickCount64() - passedAt >= kFindMs;
            if ((now == was && !again) || queued.exchange(true))
                continue;
            was = now;
            passedAt = GetTickCount64();
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                pass(ue, pawn);
                queued = false;
            });
        }
    }).detach();
}

std::optional<std::array<double, 3>> eyes()
{
    const std::lock_guard lock(g_lock);
    return g_eyes;
}

} // namespace firstperson
