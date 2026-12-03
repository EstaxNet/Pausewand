// The field of view. Every frame, the engine lets each camera modifier of the player's camera manager change the view
// it computed (APlayerCameraManager::ApplyCameraModifiers); the base modifier asks its blueprint event,
// BlueprintModifyCamera, through ProcessEvent. One of the engine's own base modifiers is added to the camera manager
// (again after each load, which makes a new one), and the ProcessEvent detour adds the chosen degrees to the FOV that
// event gives back (calls::addAfter). The game's code is untouched and its own changes of view (aiming, sprinting) are
// kept, the degrees added on top. Cutscenes go through the same camera manager, and get them too. A game whose camera
// system of its own never asks the modifiers, sets the view after them, or starts each frame from the view of the one
// before (the degrees piled up to 165) gets the choice greyed out, the degrees no longer added.

#include "fov.hpp"

#include "descriptions.hpp"
#include "objects.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <format>
#include <iterator>
#include <string>
#include <thread>

namespace fov {
namespace {

const PwHost* g_host = nullptr;

constexpr const char* kNames[] = {"-10°", "-5°", "+0°", "+5°", "+10°", "+15°", "+20°", "+25°", "+30°"};
constexpr float kDegrees[] = {-10, -5, 0, 5, 10, 15, 20, 25, 30};
int g_choice = 2;     // written by the menu
float g_degrees = 0;  // read by the detour at each frame

std::atomic<bool> g_queued = false; // one request waiting at most: the holder keeps them while no character is there

// The base modifier's class, and the one added to the camera manager of now (with its index in the object table, to
// tell it from another object made at its address later).
std::uintptr_t g_modifierClass = 0;
std::uintptr_t g_manager = 0, g_modifier = 0;
std::int32_t g_modifierIndex = -1;
bool g_told = false;
// Per camera manager (a main menu has its own): when a modifier was found or added on it, its effect looked at from
// then; whether the game starts each frame from the view of the one before was looked at; the checks in a row whose
// view was not the one the event gave back (-1 once one was, kMisses once greyed out for good).
std::atomic<unsigned long long> g_fittedAt = 0;
std::atomic<bool> g_probed = false;
std::atomic<int> g_misses = 0;

constexpr unsigned long long kAwaitMs = 3000; // a camera manager asks its modifiers every frame
constexpr unsigned long long kProbeMs = 1000; // a game starting from the frame before piles the degrees up meanwhile
constexpr int kMisses = 3;                    // one may fall during a zoom's change, three in three seconds do not

template <class T>
T readAt(std::uintptr_t address)
{
    T value{};
    g_host->read(address, &value, sizeof(value));
    return value;
}

void say(const std::string& text) { g_host->log(g_host, ("field of view: " + text).c_str()); }

// Once: the detour told where the FOV the base modifier's event gives back is.
bool hook(const xm::unreal::Reader& ue)
{
    if (g_modifierClass)
        return true;
    const std::uintptr_t modifierClass = ue.findClass("CameraModifier");
    const std::uintptr_t function = modifierClass ? calls::findFunction(ue, modifierClass, "BlueprintModifyCamera") : 0;
    const auto fields = function ? ue.fields(function) : decltype(ue.fields(function)){};
    const auto oldFov = std::ranges::find(fields, std::string("FOV"), &xm::unreal::Field::name);
    const auto newFov = std::ranges::find(fields, std::string("NewFOV"), &xm::unreal::Field::name);
    if (oldFov == fields.end() || oldFov->type != "FloatProperty" || newFov == fields.end() || newFov->type != "FloatProperty") {
        if (!std::exchange(g_told, true))
            say("no CameraModifier.BlueprintModifyCamera with a FOV and a NewFOV in this game");
        return false;
    }
    calls::addAfter(function, oldFov->offset, newFov->offset, &g_degrees);
    g_modifierClass = modifierClass;
    return true;
}

// The player's camera manager holds one of our base modifiers: the one of a manager made at a load is added again.
void fit(const xm::unreal::Reader& ue)
{
    if (!hook(ue))
        return;
    const std::uintptr_t controller = ue.playerController();
    const std::int32_t managerAt = controller ? ue.offsetOf(ue.classOf(controller), "PlayerCameraManager") : -1;
    const std::uintptr_t manager = managerAt >= 0 ? readAt<std::uintptr_t>(controller + managerAt) : 0;
    if (!manager || (manager == g_manager && objects::alive(ue, *g_host, g_modifier, g_modifierIndex)))
        return;
    g_fittedAt = GetTickCount64();
    g_probed = false;
    if (g_misses != kMisses)
        g_misses = 0;
    // A base modifier already in its list (ours, from before a module reload) is taken as it is.
    g_manager = manager;
    g_modifier = 0;
    if (const std::int32_t listAt = ue.offsetOf(ue.classOf(manager), "ModifierList"); listAt >= 0) {
        const auto data = readAt<std::uintptr_t>(manager + listAt);
        const auto count = std::min(readAt<std::int32_t>(manager + listAt + 8), 64);
        for (std::int32_t i = 0; data && i < count && !g_modifier; ++i)
            if (const auto modifier = readAt<std::uintptr_t>(data + 8 * i); modifier && ue.classOf(modifier) == g_modifierClass)
                g_modifier = modifier;
    }
    if (!g_modifier) {
        const std::uintptr_t add = calls::findFunction(ue, ue.classOf(manager), "AddNewCameraModifier");
        struct {
            std::uintptr_t modifierClass;
            std::uintptr_t returned;
        } params{g_modifierClass, 0};
        const std::string error = add ? calls::call(manager, add, &params) : "no AddNewCameraModifier";
        g_modifier = error.empty() ? params.returned : 0;
        say(g_modifier ? std::format("a modifier added to {}", ue.nameOf(manager)) : "none added: " + (error.empty() ? "none returned" : error));
    }
    g_modifierIndex = g_modifier ? objects::indexOf(*g_host, g_modifier) : -1;
}

// Whether the view the camera manager keeps (GetFOVAngle) is the one the event last gave back, a while after the first
// modifier was given, once a second until it is (then never again) or kMisses times it was not: the choice greyed out.
void check(const xm::unreal::Reader& ue)
{
    if (g_misses < 0 || g_misses >= kMisses || !g_fittedAt || GetTickCount64() - g_fittedAt < kAwaitMs || !g_manager)
        return;
    const std::uintptr_t get = calls::findFunction(ue, ue.classOf(g_manager), "GetFOVAngle");
    float kept = 0; // its parameters: the return value alone
    if (const std::string error = get ? calls::call(g_manager, get, &kept) : "no GetFOVAngle"; !error.empty()) {
        g_misses = -1; // cannot tell: left as it is
        say("not checked: " + error);
        return;
    }
    const float given = calls::addedLast();
    if (calls::addedCalls() && std::abs(kept - given) < 0.5f) {
        g_misses = -1;
        say(std::format("the camera keeps the {:.1f} degrees given", kept));
        return;
    }
    if (++g_misses == kMisses) {
        calls::setAdding(false);
        g_host->unavailable("Field of view", "Not available in this game");
        say(std::format("the camera keeps {:.1f} degrees, not the {:.1f} given ({} calls): greyed out", kept, given, calls::addedCalls()));
    }
}

// The view the game gives the modifiers, averaged over a few frames.
float viewGiven()
{
    float sum = 0;
    for (int i = 0; i < 10; ++i, Sleep(30))
        sum += calls::addedLastIn();
    return sum / 10;
}

// Once, a while after the first modifier was given: the degrees taken away for a moment. A game whose view of a frame
// starts from the one before (the degrees in) follows them away; a game that computes it anew gives the same.
void probe()
{
    const float degrees = std::atomic_ref(g_degrees).load(), with = viewGiven();
    calls::setAdding(false);
    Sleep(400);
    const float without = viewGiven();
    if ((with - without) * degrees < degrees * degrees / 2) {
        calls::setAdding(true);
        say(std::format("the game's view stays {:.1f} degrees without them: added", without));
        return;
    }
    g_misses = kMisses; // no other check
    g_host->unavailable("Field of view", "Not available in this game");
    say(std::format("the game's view went from {:.1f} to {:.1f} degrees without them: it starts from the frame before, they would "
                    "pile up; greyed out",
                    with, without));
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, PwPage* page)
{
    g_host = host;
    host->choice(page, "Field of view", &g_choice, kNames, static_cast<int>(std::size(kNames)));
    host->describe(page, descriptions::of("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
    // Each second while not +0: the degrees for the detour, and the camera manager looked at (a new one after a load).
    std::thread([&holder] {
        for (;; Sleep(1000)) {
            const int choice = std::atomic_ref(g_choice).load();
            const float degrees = choice >= 0 && choice < static_cast<int>(std::size(kDegrees)) ? kDegrees[choice] : 0;
            std::atomic_ref(g_degrees).store(degrees);
            if (degrees == 0 || g_queued.exchange(true))
                continue;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t) {
                fit(ue);
                check(ue);
                g_queued = false;
            });
            if (const unsigned long long fittedAt = g_fittedAt;
                g_misses != kMisses && !g_probed && fittedAt && GetTickCount64() - fittedAt > kProbeMs && calls::addedCalls()) {
                g_probed = true;
                probe();
            }
        }
    }).detach();
}

} // namespace fov
