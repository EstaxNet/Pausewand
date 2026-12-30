// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The field of view. Every frame, the engine lets each camera modifier of the player's camera manager change the view
// it computed (APlayerCameraManager::ApplyCameraModifiers); the base modifier asks its blueprint event,
// BlueprintModifyCamera, through ProcessEvent. One of the engine's own base modifiers is added to the camera manager
// (again after each load, which makes a new one), and the ProcessEvent detour adds the chosen degrees to the FOV that
// event gives back (calls::addAfter). The game's code is untouched and its own changes of view (aiming, sprinting) are
// kept, the degrees added on top. Cutscenes go through the same camera manager, and get them too. A game's own modifiers
// go through the same event in the same frame (four of them seen, 2026-12-24): the degrees are added at ours alone, else
// they pile up. A game whose camera system of its own never asks the modifiers gets the choice greyed out.
//
// The black bars are taken away there too: a cutscene can write its camera's bConstrainAspectRatio at each frame (seen
// 2026-12-24), faster than any set line. The view has just been computed from it when the event is called: the bit is
// cleared in that view, not in the camera.

#include "fov.hpp"

#include "objects.hpp"
#include "sets.hpp"
#include "switch_groups.hpp"
#include "unreal/calls.hpp"
#include "../common/fov.hpp"
#include "../common/module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <iterator>
#include <string>
#include <thread>

namespace fov {
namespace {

using xm::modules::g_host;

float g_degrees = 0;                    // read by the detour at each frame

std::atomic<bool> g_queued = false; // one request waiting at most: the holder keeps them while no character is there

// The base modifier's class, and the one added to the camera manager of now (with its index in the object table, to
// tell it from another object made at its address later).
std::uintptr_t g_modifierClass = 0;
std::atomic<std::uintptr_t> g_manager = 0;
std::atomic<std::uintptr_t> g_modifier = 0;
std::int32_t g_modifierIndex = -1;

// The black bars' switch, and where that manager's views (the one shown, the one it blends to) say that they keep their
// aspect ratio: the byte, 0 when not found, and the bit in it.
bool* g_noBars = nullptr;
struct BarsBit {
    std::atomic<std::uintptr_t> byte = 0;
    std::atomic<std::uint8_t> mask = 0;
};
std::array<BarsBit, 2> g_barsBits;
constexpr std::array kViews{"ViewTarget.POV.bConstrainAspectRatio", "PendingViewTarget.POV.bConstrainAspectRatio"};

// Per camera manager (a main menu has its own): when a modifier was found or added on it, its effect looked at from
// then; the checks in a row whose view was not the one the event gave back (kSettled once one was or none can be
// told, kMisses once greyed out for good).
std::atomic<unsigned long long> g_fittedAt = 0;
std::atomic<int> g_misses = 0;

bool g_noneTaken = false; // greyed out by a manager that takes no modifier: the next one is tried (holder's thread)

constexpr unsigned long long kAwaitMs = 3000; // a camera manager asks its modifiers every frame
constexpr int kMisses = 3;                    // one may fall during a zoom's change, three in three seconds do not
constexpr int kSettled = -1;
constexpr float kSameView = 0.5f;             // degrees: the view kept is the one given
constexpr std::int32_t kMostModifiers = 64;   // of a camera manager: more is not a list read right
constexpr unsigned long long kEveryMs = 1000;      // the choice read, the camera manager looked at
constexpr unsigned long long kFieldsEveryMs = 200; // the choice read for the set lines' walk, which writes a change at once

template <class T>
T readAt(std::uintptr_t address)
{
    T value{};
    g_host->read(address, &value, sizeof(value));
    return value;
}

void say(const std::string& text) { xm::modules::say("field of view: " + text); }

// On the game's thread, once our modifier's event was called: the manager it was made in is alive, its view just computed.
// After a load, until fit runs again, another modifier may be at that address: the kept bytes are the old manager's, freed.
void clearBars(std::uintptr_t modifier)
{
    if (!switchedOn(g_noBars) || readAt<std::uintptr_t>(modifier + xm::unreal::kOuter) != g_manager)
        return;
    for (const BarsBit& bit : g_barsBits)
        if (const std::uintptr_t byte = bit.byte)
            *reinterpret_cast<std::uint8_t*>(byte) &= static_cast<std::uint8_t>(~bit.mask);
}

// Where the manager's views keep that bit, before its modifier is known (the event does nothing until then).
void findBarsBits(const xm::unreal::Reader& ue, std::uintptr_t manager)
{
    for (std::size_t i = 0; i < g_barsBits.size(); ++i) {
        const auto found = objects::fieldAt(ue, *g_host, manager, kViews[i]);
        const bool usable = found && found->field.boolMask;
        g_barsBits[i].mask = usable ? found->field.boolMask : 0;
        g_barsBits[i].byte = usable ? found->address + static_cast<std::uintptr_t>(found->field.boolByte) : 0;
        if (!usable)
            say(std::format("no {} in {}: the black bars left to the cameras' own fields", kViews[i], ue.nameOf(manager)));
    }
}

// Once: the detour told where the FOV the base modifier's event gives back is.
bool hook(const xm::unreal::Reader& ue)
{
    if (g_modifierClass)
        return true;
    const std::uintptr_t modifierClass = ue.findClass("CameraModifier");
    const std::uintptr_t function = modifierClass ? calls::findFunction(ue, modifierClass, "BlueprintModifyCamera") : 0;
    const auto fields = function ? ue.fields(function) : decltype(ue.fields(function)){};
    const auto newFov = std::ranges::find(fields, std::string("NewFOV"), &xm::unreal::Field::name);
    if (newFov == fields.end() || newFov->type != "FloatProperty") {
        static bool told = false; // said once
        if (!std::exchange(told, true))
            say("no CameraModifier.BlueprintModifyCamera with a NewFOV in this game");
        return false;
    }
    calls::addAfter(function, g_modifier, newFov->offset, &g_degrees, clearBars);
    g_modifierClass = modifierClass;
    return true;
}

// The base modifier of that camera manager: one already in its list (ours, from before a module reload), else one added;
// 0 when the game gives none.
std::uintptr_t modifierIn(const xm::unreal::Reader& ue, std::uintptr_t manager)
{
    if (const std::int32_t listAt = ue.offsetOf(ue.classOf(manager), "ModifierList"); listAt >= 0) {
        const auto data = readAt<std::uintptr_t>(manager + listAt);
        const auto count = std::min(readAt<std::int32_t>(manager + listAt + 8), kMostModifiers);
        for (std::int32_t i = 0; data && i < count; ++i)
            if (const auto modifier = readAt<std::uintptr_t>(data + 8 * i); modifier && ue.classOf(modifier) == g_modifierClass)
                return modifier;
    }
    const std::uintptr_t add = calls::findFunction(ue, ue.classOf(manager), "AddNewCameraModifier");
    struct {
        std::uintptr_t modifierClass;
        std::uintptr_t returned;
    } params{g_modifierClass, 0};
    const std::string error = add ? calls::call(manager, add, &params) : "no AddNewCameraModifier";
    const std::uintptr_t added = error.empty() ? params.returned : 0;
    static std::string lastSaid; // asked again each second while none is given
    xm::modules::sayChanged(lastSaid, added ? std::format("a modifier added to {}", ue.nameOf(manager)) : "none added: " + (error.empty() ? "none returned" : error));
    return added;
}

// The player's camera manager holds one of our base modifiers: the one of a manager made at a load is added again.
void fit(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!hook(ue))
        return;
    const std::uintptr_t controller = objects::controllerOf(ue, *g_host, pawn);
    const std::int32_t managerAt = controller ? ue.offsetOf(ue.classOf(controller), "PlayerCameraManager") : -1;
    const std::uintptr_t manager = managerAt >= 0 ? readAt<std::uintptr_t>(controller + managerAt) : 0;
    if (!manager || (manager == g_manager && objects::alive(ue, *g_host, g_modifier, g_modifierIndex)))
        return;
    if (manager != g_manager || !g_fittedAt) { // the same one, no modifier given yet: the wait goes on
        g_fittedAt = GetTickCount64();
        if (std::exchange(g_noneTaken, false)) {
            g_misses = 0;
            calls::setAdding(true);
            g_host->unavailable("Field of view", "");
        } else if (g_misses != kMisses) {
            g_misses = 0;
        }
    }
    g_modifier = 0;
    findBarsBits(ue, manager);
    g_manager = manager; // after its bytes: the event compares it before it writes them
    const std::uintptr_t held = modifierIn(ue, manager);
    g_modifierIndex = held ? objects::indexOf(*g_host, held) : -1;
    g_modifier = held;
}

// Whether the view the camera manager keeps (GetFOVAngle) is the one the event last gave back, a while after the first
// modifier was given, once a second until it is (then never again) or kMisses times it was not: the choice greyed out.
void check(const xm::unreal::Reader& ue)
{
    if (g_misses == kSettled || g_misses >= kMisses || !g_fittedAt || GetTickCount64() - g_fittedAt < kAwaitMs || !g_manager)
        return;
    const std::uintptr_t get = calls::findFunction(ue, ue.classOf(g_manager), "GetFOVAngle");
    float kept = 0; // its parameters: the return value alone
    if (const std::string error = get ? calls::call(g_manager, get, &kept) : "no GetFOVAngle"; !error.empty()) {
        g_misses = kSettled; // cannot tell: left as it is
        say("not checked: " + error);
        return;
    }
    const float given = calls::addedLast();
    if (calls::addedCalls() && std::abs(kept - given) < kSameView) {
        g_misses = kSettled;
        say(std::format("the camera keeps the {:.1f} degrees given", kept));
        return;
    }
    if (++g_misses == kMisses) {
        g_noneTaken = !g_modifier;
        calls::setAdding(false);
        g_host->unavailable("Field of view", "Not available in this game");
        say(std::format("the camera keeps {:.1f} degrees, not the {:.1f} given ({} calls): greyed out", kept, given, calls::addedCalls()));
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestSet>& fields, bool* noBars)
{
    g_noBars = noBars;
    xm::modules::fov::addRow(host);
    // A game naming its camera modes' own view (fov lines): the degrees go there, the set lines' walk keeping them.
    const bool inFields = !fields.empty();
    sets::addDegrees(fields, &g_degrees);
    calls::setAdding(!inFields);
    // Each second while not +0, or while the black bars are taken away: the degrees for the detour, and the camera
    // manager looked at (a new one after a load).
    std::thread([&holder, inFields] {
        bool wasAdding = false;
        for (;; Sleep(inFields ? kFieldsEveryMs : kEveryMs)) {
            const float degrees = static_cast<float>(xm::modules::fov::degreesOf(xm::modules::fov::chosen()));
            std::atomic_ref(g_degrees).store(degrees);
            const bool adding = !inFields && degrees != 0;
            // The modifier may have been there for the bars alone: its effect on the view is measured from now.
            if (adding && !wasAdding && g_fittedAt)
                g_fittedAt = GetTickCount64();
            wasAdding = adding;
            if ((!adding && !switchedOn(g_noBars)) || g_queued.exchange(true))
                continue;
            holder.run([adding](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                fit(ue, pawn);
                if (adding)
                    check(ue);
                g_queued = false;
            });
        }
    }).detach();
}

} // namespace fov
