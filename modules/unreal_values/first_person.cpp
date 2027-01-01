// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "first_person.hpp"

#include "asked.hpp"
#include "objects.hpp"
#include "outside_view.hpp"
#include "switch_groups.hpp"
#include "core/detour.hpp"
#include "core/own_memory.hpp"
#include "unreal/attachment.hpp"
#include "unreal/calls.hpp"
#include "../common/module.hpp"
#include "../common/steadied.hpp"
#include "../common/view_row.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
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
using asked::Asked;
using asked::Three;
// GetViewPoint(view), its later arguments, on an older engine, passed on; or GetProjectionData(viewport, projection, eye), a bool.
using ViewPoint = std::uintptr_t (*)(void* player, std::uintptr_t, std::uintptr_t, std::uintptr_t);

constexpr DWORD kLookMs = 50;                // the choice looked at
constexpr unsigned long long kFindMs = 1000; // what it needs found again (a load makes another character, an outfit other parts)
constexpr double kCut = 60;                  // cm between two pictures: the head went elsewhere, nothing to smooth
constexpr int kDeepest = 6;                  // parts hung on parts hung on the character

const xm::ManifestEyes* g_line = nullptr; // set once, before the thread starts
std::atomic<void*> g_original{nullptr};
std::atomic<std::uintptr_t> g_pawnAt{0}; // where the local player's controller keeps its character

// What the view needs, found on the holder's thread, then only read.
struct Known {
    std::uintptr_t pawn = 0;
    std::uintptr_t controllerAt = 0, pawnAt = 0;     // the local player's controller, and its character, as they are now
    std::uintptr_t controller = 0;
    std::uintptr_t targetAt = 0, pendingAt = 0;      // what the camera manager looks at, and blends to
    std::int32_t place = 0, turn = 0;                // in the view given back
    bool doubles = true;
    Asked head, actor;
    std::vector<objects::FieldAt> filmed;            // the line's unless=: one true, the game films the character
    std::vector<Asked> says;                         // its functions, asked on the game's thread at each picture
    std::atomic<bool> said{false};                   // one of them answered true at the last one
    std::shared_ptr<outside::View> outside;          // behind=: the view goes there instead of the eyes
};

std::mutex g_lock; // guards these two
std::shared_ptr<Known> g_known;
std::optional<Three> g_eyes;

// A view the game answered: where its place is, and its turn (pitch, yaw, degrees).
struct Seen {
    std::uint8_t* place = nullptr;
    Three turn{};
};

// In a projection (FSceneViewProjectionData): its origin first, then the matrix turning the world to the view, whose third
// column is the look.
Seen seenInProjection(std::uint8_t* projection, bool doubles)
{
    const std::size_t number = doubles ? sizeof(double) : sizeof(float), matrix = 4 * number; // aligned on 16 bytes
    Three look{};
    for (std::size_t row = 0; row < look.size(); ++row)
        look[row] = asked::numberIn(projection + matrix + (row * 4 + 2) * number, doubles);
    return {projection, {std::atan2(look[2], std::hypot(look[0], look[1])) / xm::unreal::kRadiansPerDegree,
                         std::atan2(look[1], look[0]) / xm::unreal::kRadiansPerDegree, 0}};
}

// The eyes for that view: the head's place, then ahead along the look (the neck turns with it) and up.
std::optional<Three> eyesFor(Known& known, const Seen& view)
{
    const auto head = asked::placeFrom(known.head, known.doubles), actor = asked::placeFrom(known.actor, known.doubles);
    if (!head || !actor)
        return std::nullopt;
    const double pitch = view.turn[0] * xm::unreal::kRadiansPerDegree, yaw = view.turn[1] * xm::unreal::kRadiansPerDegree;
    static xm::modules::Steadied steadied(kCut); // the game's thread only
    Three eyes = steadied.at(*head, *actor);
    eyes[0] += std::cos(pitch) * std::cos(yaw) * g_line->ahead - std::sin(pitch) * std::cos(yaw) * g_line->up;
    eyes[1] += std::cos(pitch) * std::sin(yaw) * g_line->ahead - std::sin(pitch) * std::sin(yaw) * g_line->up;
    eyes[2] += std::sin(pitch) * g_line->ahead + std::cos(pitch) * g_line->up;
    return eyes;
}

// Behind the character for that view, out of their eyes: their swing softened, which shakes a view from further away.
std::optional<Three> behindFor(Known& known, const Seen& view)
{
    const auto actor = asked::placeFrom(known.actor, known.doubles);
    if (!actor)
        return std::nullopt;
    static xm::modules::Steadied steadied(kCut); // the game's thread only
    return known.outside->placeFor(steadied.at(asked::threeIn(view.place, known.doubles), *actor), view.turn[0], view.turn[1]);
}

std::uintptr_t pointerAt(std::uintptr_t address) { return xm::own_memory::readPointer(address).value_or(0); }

// The game films the character while still looking at them. Any thread.
bool filmed(const Known& known)
{
    return known.said || std::ranges::any_of(known.filmed, [](const auto& at) { return objects::boolAt(*g_host, at.address, at.field).value_or(false); });
}

// In place of the game's function, on its thread, before each picture.
std::uintptr_t viewPoint(void* player, std::uintptr_t second, std::uintptr_t third, std::uintptr_t fourth)
{
    const std::uintptr_t answer = reinterpret_cast<ViewPoint>(g_original.load())(player, second, third, fourth);
    if (g_line->projection && !static_cast<std::uint8_t>(answer)) // no picture to draw: nothing filled
        return answer;
    std::shared_ptr<Known> known;
    if (xm::modules::otherViewWanted()) {
        const std::lock_guard lock(g_lock);
        known = g_known;
    }
    static std::shared_ptr<outside::View> worn; // the last one shown, until given back
    std::optional<Three> eyes;
    Seen seen;
    if (known && pointerAt(known->controllerAt) == known->controller && pointerAt(known->pawnAt) == known->pawn) {
        known->said = std::ranges::any_of(known->says, [](Asked& says) { return says.call() && says.params[says.out] != 0; });
        // What it blends to counts at once, as it does for bOwnerNoSee: the head is never missing from a view outside.
        const std::uintptr_t pending = pointerAt(known->pendingAt);
        if (!filmed(*known) && (pending ? pending : pointerAt(known->targetAt)) == known->pawn) {
            if (auto* const view = reinterpret_cast<std::uint8_t*>(g_line->projection ? third : second); g_line->projection)
                seen = seenInProjection(view, known->doubles);
            else
                seen = {view + known->place, asked::threeIn(view + known->turn, known->doubles)};
            eyes = known->outside ? behindFor(*known, seen) : eyesFor(*known, seen);
        }
        worn = known->outside;
    }
    if (worn) {
        // shortcut: the character's place in memory is enough to know them, until a game where another one comes at the same.
        const auto at = g_pawnAt.load();
        if (at && pointerAt(at) == worn->pawn()) {
            worn->show(eyes.has_value());
            if (!known) // kept until then: turned off while the character is not played, it is still to be given back
                worn.reset();
        }
    }
    if (eyes)
        asked::writeNumbers(seen.place, *eyes, known->doubles);
    const std::lock_guard lock(g_lock);
    g_eyes = eyes;
    return answer;
}

// Said when it changes, by the holder's thread.
void say(const std::string& text)
{
    static std::string last;
    xm::modules::sayChanged(last, "first person: " + text);
}

// Everything the view needs of that character; none, said why, when the game lacks some of it.
std::shared_ptr<Known> find(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    auto known = std::make_shared<Known>();
    known->pawn = pawn;
    known->controller = objects::controllerOf(ue, *g_host, pawn);
    const std::uintptr_t player = objects::engineObject(ue, *g_host, known->controller, "Player");
    const std::uintptr_t manager = objects::engineObject(ue, *g_host, known->controller, "PlayerCameraManager");
    const std::uintptr_t mesh = objects::engineObject(ue, *g_host, pawn, "Mesh");
    if (!mesh)
        return nullptr; // a title screen's pawn
    if (!player || !manager)
        return say("no local player or camera on this character"), nullptr;
    known->controllerAt = objects::engineFieldAddress(ue, player, "PlayerController");
    known->pawnAt = objects::engineFieldAddress(ue, known->controller, "Pawn");
    known->targetAt = objects::fieldAddress(ue, *g_host, manager, "ViewTarget.Target");
    known->pendingAt = objects::fieldAddress(ue, *g_host, manager, "PendingViewTarget.Target");
    const auto view = objects::fieldAt(ue, *g_host, manager, "ViewTarget.POV");
    const auto place = view ? objects::fieldOf(ue, view->field.structure, "Location") : std::nullopt;
    const auto turn = view ? objects::fieldOf(ue, view->field.structure, "Rotation") : std::nullopt;
    auto head = g_line->behind ? std::optional<Asked>(std::in_place) : asked::ready(ue, *g_host, mesh, "GetSocketLocation", {"name:" + g_line->bone});
    auto actor = asked::ready(ue, *g_host, pawn, "K2_GetActorLocation", {});
    if (!known->controllerAt || !known->pawnAt || !known->targetAt || !known->pendingAt || !place || !turn || !head || !actor)
        return say("the engine's view or body is not as expected"), nullptr;
    for (const std::string& path : g_line->filmed)
        if (path.ends_with("()")) {
            auto says = asked::ready(ue, *g_host, pawn, path.substr(0, path.size() - 2), {});
            if (!says || !asked::parameterOf(ue, says->function, "ReturnValue"))
                return say("no " + path + " that answers on the character"), nullptr;
            known->says.push_back(std::move(*says));
        } else if (const auto at = objects::fieldAt(ue, *g_host, pawn, path))
            known->filmed.push_back(*at);
        else
            return say("no " + path + " on the character"), nullptr;
    known->place = place->offset;
    known->turn = turn->offset;
    known->doubles = place->size == 3 * sizeof(double);
    known->head = std::move(*head);
    known->actor = std::move(*actor);
    g_pawnAt = known->pawnAt;
    if (g_line->behind) {
        static std::shared_ptr<outside::View> made; // the holder's thread only
        static std::int32_t madeFor = -1;           // its character in the object table: a load may make another at the same address
        std::string why;
        if (const std::int32_t index = objects::indexOf(*g_host, pawn); !made || made->pawn() != pawn || madeFor != index) {
            made = outside::View::make(ue, pawn, mesh, *g_line, known->doubles, why);
            madeFor = index;
        }
        if (made)
            made->dress(ue, why);
        if (!why.empty())
            say(why);
        if (!made)
            return nullptr;
        known->outside = made;
    }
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

// An object of the game's we changed, known again by its place in the object table.
struct Kept {
    std::uintptr_t object = 0;
    std::int32_t index = -1;

    explicit Kept(std::uintptr_t of) : object(of), index(objects::indexOf(*g_host, of)) {}
    bool alive(const xm::unreal::Reader& ue) const { return objects::alive(ue, *g_host, object, index); }
};

// A part hidden from its owner's view, and whether it was made to cast its shadow while hidden.
struct Hidden : Kept {
    using Kept::Kept;
    bool shadowed = false;
};
std::vector<Hidden> g_hidden; // the holder's thread only

// A part's function called with those arguments: its answer's bytes, empty without one; none, said why, when it was not.
std::optional<std::vector<std::uint8_t>> callOn(const xm::unreal::Reader& ue, std::uintptr_t part, const std::string& name,
                                                const std::vector<std::string>& args)
{
    std::string why;
    auto answer = asked::callNow(ue, *g_host, part, name, args, why);
    if (!why.empty())
        say(why);
    return answer;
}

// The same, for a function that takes a bool.
bool setOn(const xm::unreal::Reader& ue, std::uintptr_t part, const char* name, bool value)
{
    return callOn(ue, part, name, {value ? "true" : "false"}).has_value();
}

std::optional<Kept> g_headless; // the body whose head's bone is hidden; the holder's thread only

// +headless: the head of a body of one piece, drawn no more with all that follows its bone (shortcut: its shadow goes too,
// until a game where it shows). Asked again at each pass: another outfit's body has it back.
void hideBone(const xm::unreal::Reader& ue, std::uintptr_t mesh)
{
    if (callOn(ue, mesh, "HideBoneByName", {"name:" + g_line->bone, "0"})) // 0: its physics kept
        g_headless = Kept(mesh);
}

// False while it is still to be shown again.
bool showBone(const xm::unreal::Reader& ue)
{
    if (g_headless && (!g_headless->alive(ue) ||
                       callOn(ue, g_headless->object, "UnHideBoneByName", {"name:" + g_line->bone})))
        g_headless.reset();
    return !g_headless;
}

// The head's parts hidden from their owner's view, but those the game hides itself. A part it made since is done at the
// next pass.
void hideHead(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    std::vector<std::uintptr_t> parts;
    partsUnder(ue, objects::follow(ue, *g_host, pawn, std::string_view("RootComponent")), 0, false, parts);
    std::erase_if(g_hidden, [&](const Hidden& hidden) { return !hidden.alive(ue); });
    const auto isOn = [&](std::uintptr_t part, std::string_view field) { // unread: as if on, left alone
        const auto at = objects::fieldAt(ue, *g_host, part, field);
        return !at || objects::boolAt(*g_host, at->address, at->field).value_or(true);
    };
    for (const std::uintptr_t part : parts) {
        if (isOn(part, "bOwnerNoSee"))
            continue;
        auto hidden = std::ranges::find(g_hidden, part, &Hidden::object);
        if (hidden == g_hidden.end())
            hidden = g_hidden.insert(hidden, Hidden(part));
        if (!isOn(part, "bCastHiddenShadow") && setOn(ue, part, "SetCastHiddenShadow", true)) // the shadow first: it never goes
            hidden->shadowed = true;
        setOn(ue, part, "SetOwnerNoSee", true);
    }
}

// Those parts shown again, wherever they hang now, their shadow as it was; false while one is still to be.
bool showHead(const xm::unreal::Reader& ue)
{
    std::erase_if(g_hidden, [&](const Hidden& hidden) {
        return !hidden.alive(ue) ||
               (setOn(ue, hidden.object, "SetOwnerNoSee", false) && (!hidden.shadowed || setOn(ue, hidden.object, "SetCastHiddenShadow", false)));
    });
    return g_hidden.empty();
}

// The character made to face where they look while `wanted`, as the line says; given back to the game after: false when
// that is still to be done. Another character (a load) starts as the game made them. The holder's thread.
bool face(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool wanted)
{
    struct Faced : Kept {
        std::string answer; // the first function's, for the second
    };
    static std::optional<Faced> faced;
    if (!g_line->facing)
        return true;
    const auto& facing = *g_line->facing;
    const std::uintptr_t part = facing.part == "pawn" ? pawn : objects::follow(ue, *g_host, pawn, facing.part);
    if (faced && (faced->object != part || !faced->alive(ue)))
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
        faced = Faced{Kept(part), std::to_string(answer)};
    }
    return true;
}

// The line's fields given their values while `wanted`, their own after; false when one is still to be given back. Looked at
// again at each pass: the game may write one itself, or make the object it is in anew. The holder's thread.
bool holdFields(const xm::unreal::Reader& ue, std::uintptr_t pawn, bool wanted)
{
    struct Own {
        std::uintptr_t address = 0; // 0: nothing of ours there
        bool value = false;
    };
    static std::vector<Own> owns(g_line->held.size());
    bool all = true;
    for (std::size_t i = 0; i < owns.size(); ++i) {
        const auto& held = g_line->held[i];
        Own& own = owns[i];
        if (!wanted && !own.address)
            continue;
        const auto at = objects::fieldAt(ue, *g_host, pawn, held.path);
        const auto now = at && at->field.type == "BoolProperty" ? objects::boolAt(*g_host, at->address, at->field) : std::nullopt;
        if (!now && wanted)
            say("no " + held.path + " on the character");
        if (now && wanted && (own.address != at->address || *now != held.value)) // the game's own, written since too
            own = {at->address, *now};
        if (!now || own.address != at->address) { // its object gone, ours with it
            own = {};
            continue;
        }
        const bool value = wanted ? held.value : own.value;
        const bool good = *now == value || objects::putBool(*g_host, at->address, at->field, value);
        if (good && !wanted)
            own = {};
        all = all && good;
    }
    return all;
}

std::atomic<bool> g_owed{false}; // something not given back to the game yet (its thread held): tried again

// On the holder's thread: the head's parts hidden before the view goes to the eyes, shown after it is back. Its bone, missing
// from every view, only while the view is at the eyes (a scene's camera shows the character whole).
void pass(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const bool atEyes = eyes().has_value();
    const bool faced = face(ue, pawn, atEyes);
    const bool given = holdFields(ue, pawn, atEyes);
    if (g_line->headless && atEyes)
        hideBone(ue, objects::engineObject(ue, *g_host, pawn, "Mesh"));
    const bool whole = atEyes || showBone(ue);
    const bool on = xm::modules::otherViewWanted();
    std::shared_ptr<Known> known = on ? find(ue, pawn) : nullptr;
    if (known) {
        const std::lock_guard lock(g_lock);
        known->said = g_known && g_known->said; // asked again at the next picture only
    }
    const bool hidden = known && !filmed(*known);
    if (hidden)
        hideHead(ue, pawn);
    {
        const std::lock_guard lock(g_lock);
        g_known = known;
    }
    const bool shown = hidden || showHead(ue);
    g_owed = !faced || !given || !whole || !shown;
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEyes& line)
{
    g_line = &line;
    xm::modules::addViewRow(host, line.label, line.behind ? xm::modules::View::FirstPerson : xm::modules::View::ThirdPerson);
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
            holder.runSoon([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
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
