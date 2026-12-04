// The field of view. Every frame, the engine lets each camera modifier of the player's camera manager change the view
// it computed (APlayerCameraManager::ApplyCameraModifiers); the base modifier asks its blueprint event,
// BlueprintModifyCamera, through ProcessEvent. One of the engine's own base modifiers is added to the camera manager
// (again after each load, which makes a new one), and the ProcessEvent detour adds the chosen degrees to the FOV that
// event gives back (calls::addAfter). The game's code is untouched and its own changes of view (aiming, sprinting) are
// kept, the degrees added on top. Cutscenes go through the same camera manager, and get them too. A game whose view
// moves each frame part of the way from the one of the frame before (two seen, a third of the way) would pile the
// degrees up (165 seen): there only that part is added, measured once (probe). A game whose camera system of its own
// never asks the modifiers, or whose view does not settle so, gets the choice greyed out.

#include "fov.hpp"

#include "descriptions.hpp"
#include "objects.hpp"
#include "sets.hpp"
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
constexpr unsigned long long kEveryMs = 1000;      // the choice read, the camera manager looked at
constexpr unsigned long long kFieldsEveryMs = 200; // the choice read for the set lines' walk, which writes a change at once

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
    const auto seconds = std::ranges::find(fields, std::string("DeltaTime"), &xm::unreal::Field::name);
    const auto oldFov = std::ranges::find(fields, std::string("FOV"), &xm::unreal::Field::name);
    const auto newFov = std::ranges::find(fields, std::string("NewFOV"), &xm::unreal::Field::name);
    const auto isFloat = [&](auto field) { return field != fields.end() && field->type == "FloatProperty"; };
    if (!isFloat(seconds) || !isFloat(oldFov) || !isFloat(newFov)) {
        if (!std::exchange(g_told, true))
            say("no CameraModifier.BlueprintModifyCamera with a DeltaTime, a FOV and a NewFOV in this game");
        return false;
    }
    calls::addAfter(function, seconds->offset, oldFov->offset, newFov->offset, &g_degrees);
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

// What the detour last saw, averaged over a few frames: the view the game gives the modifiers, the one given back, and
// the frame time.
struct Seen {
    float in = 0, out = 0, seconds = 0;
};
Seen seen()
{
    Seen sum;
    for (int i = 0; i < 10; ++i, Sleep(30)) {
        sum.in += calls::addedLastIn();
        sum.out += calls::addedLast();
        sum.seconds += calls::addedLastSeconds();
    }
    return {sum.in / 10, sum.out / 10, sum.seconds / 10};
}

// Once per camera manager, a while after its modifier was given: the degrees taken away for a moment. A game that
// computes its view anew gives the same view; one whose view moves each frame part of the way from the one of the frame
// before (an interpolation) follows them away, and would pile them up: there, only that part of them is added each
// frame (rate × frame time), so that the view settles at the game's plus the degrees, which is checked; greyed out if
// it does not.
float g_rate = 0; // the follow rate found, kept for the camera managers of later loads (fov thread)

void probe()
{
    const float degrees = std::atomic_ref(g_degrees).load();
    // A rate found before (a load since): checked as it is, without the degrees piling up meanwhile.
    if (g_rate > 0) {
        calls::setAdding(false);
        Sleep(400);
        const Seen without = seen();
        calls::setAdding(true);
        Sleep(600);
        if (const Seen followed = seen(); std::abs(followed.out - (without.in + degrees)) < std::max(1.0f, std::abs(degrees) / 5)) {
            say(std::format("the rate found before still holds: {:.1f} degrees, {:.1f} with them", without.in, followed.out));
            return;
        }
        g_rate = 0;
    }
    calls::setFollow(0);
    const Seen with = seen();
    calls::setAdding(false);
    Sleep(400);
    const Seen without = seen();
    if ((with.in - without.in) * degrees < degrees * degrees / 2) {
        calls::setAdding(true);
        say(std::format("the game's view stays {:.1f} degrees without them: added", without.in));
        return;
    }
    // Settled with the degrees: in = (1 - part) x (in + degrees) + part x game's, so part = degrees / (in - game's + degrees).
    const float part = degrees / (with.in - without.in + degrees);
    float rate = with.seconds > 0 ? part / with.seconds : 0;
    calls::setFollow(rate);
    calls::setAdding(true);
    Sleep(600);
    Seen followed = seen();
    // The model is close, not exact (the frame time varies): the rate corrected once by how far the view settled.
    if (const float reached = (followed.out - without.in) / degrees; rate > 0 && reached > 0.5f && reached < 2) {
        rate /= reached;
        calls::setFollow(rate);
        Sleep(600);
        followed = seen();
    }
    if (rate > 0 && std::abs(followed.out - (without.in + degrees)) < std::max(1.0f, std::abs(degrees) / 5)) {
        g_rate = rate;
        say(std::format("the game's view moves {:.2f} of the way each frame ({:.1f} ms) from the one before: {:.1f} degrees, "
                        "{:.1f} with them",
                        part, with.seconds * 1000, without.in, followed.out));
        return;
    }
    calls::setAdding(false);
    g_misses = kMisses; // no other check
    g_host->unavailable("Field of view", "Not available in this game");
    say(std::format("the game's view does not settle: {:.1f} degrees, {:.1f} with them where {:.1f} was wanted; greyed out",
                    without.in, followed.out, without.in + degrees));
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, PwPage* page, const std::vector<xm::ManifestSet>& fields)
{
    g_host = host;
    host->choice(page, "Field of view", &g_choice, kNames, static_cast<int>(std::size(kNames)));
    host->describe(page, descriptions::of("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
    // A game naming its camera modes' own view (fov lines): the degrees go there, the set lines' walk keeping them.
    const bool inFields = !fields.empty();
    sets::addDegrees(host, fields, &g_degrees);
    // Each second while not +0: the degrees for the detour, and the camera manager looked at (a new one after a load).
    std::thread([&holder, inFields] {
        for (;; Sleep(inFields ? kFieldsEveryMs : kEveryMs)) {
            const int choice = std::atomic_ref(g_choice).load();
            const float degrees = choice >= 0 && choice < static_cast<int>(std::size(kDegrees)) ? kDegrees[choice] : 0;
            std::atomic_ref(g_degrees).store(degrees);
            if (inFields || degrees == 0 || g_queued.exchange(true))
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
