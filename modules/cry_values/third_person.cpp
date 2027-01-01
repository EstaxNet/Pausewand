// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "third_person.hpp"

#include "../common/clock.hpp"
#include "../common/found_bases.hpp"
#include "../common/module.hpp"
#include "../common/third_person.hpp"
#include "core/detour.hpp"
#include "core/executable.hpp"
#include "core/own_memory.hpp"
#include "cry/script.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace thirdperson {
namespace {

using namespace std::chrono_literals;
namespace view = xm::modules::thirdperson;
using view::Matrix;
using view::Offset;
using view::Vector;
using xm::modules::say;

constexpr auto kIdle = 50ms;            // between two looks at the switch while it is off
constexpr float kLongestEase = 0.1f;    // seconds: after a longer frame (a load), the view is eased as after this
constexpr long long kCharacterMs = 500; // after the last answer, the character is there: later it may be a load, and he gone

using BuildCamera = void (*)(void* camera);
using ShowHead = void (*)(void* character, bool hidden, std::uint8_t how);

const xm::cry::Line::View* g_line = nullptr;
BuildCamera g_build = nullptr; // the game's function, through our detour
std::atomic<void*> g_showHead{nullptr}; // the game's own, past ours
std::uintptr_t g_viewTable = 0; // the virtual table of the game's views
xm::modules::FoundBases g_bases;

std::atomic<bool> g_following{false};    // the switch on, or the view not back at the eyes yet
std::atomic<DWORD> g_building{0};        // the thread building the view again from ours
std::atomic<void*> g_character{nullptr}; // whose head the game last showed or hid
std::atomic<bool> g_hiddenByGame{true};  // what it asked then
std::atomic<bool> g_outOfHead{false};    // the view far enough from the head, as last built: it shows

std::mutex g_lock; // guards what follows: the view is built on the game's thread, the answers come on ours
std::optional<Offset> g_wanted;                          // the last answer; none: the game's own view
long long g_answeredAt = 0;                              // and when
std::optional<Offset> g_now;                             // where the view is, none at the eyes
std::optional<Matrix> g_eyes;                            // the game's own view as last built, none before the first
Matrix g_written{};                                      // and ours
Vector g_late{};                                         // how late ours follows
std::chrono::steady_clock::time_point g_builtAt;

// The game's own function on a character's head, past ours.
void gameShowsHead(void* character, bool hidden, std::uint8_t how)
{
    reinterpret_cast<ShowHead>(g_showHead.load())(character, hidden, how);
}

// The head shown or hidden, unless it is so already. On the game's thread, its character still there.
void showHead(bool shown)
{
    void* const character = g_character;
    const auto last = character ? xm::own_memory::readAs<std::array<std::uint8_t, 2>>(reinterpret_cast<std::uintptr_t>(character) + g_line->headHidden)
                                : std::nullopt;
    const bool hidden = !shown && g_hiddenByGame;
    if (!last || ((*last)[0] != 0) == hidden)
        return;
    gameShowsHead(character, hidden, (*last)[1]);
}

// In place of the game's function on a character's head, on its thread. The game hides it again at each frame: shown
// from there when the view is out, never hidden then shown, which a thread drawing meanwhile sees (the head flickers).
void headShown(void* character, bool hidden, std::uint8_t how)
{
    g_character = character;
    g_hiddenByGame = hidden;
    gameShowsHead(character, hidden && !g_outOfHead, how);
}

// The view to build for the game's own `eyes`, `elapsed` seconds after the last one; none to leave it. g_lock held.
std::optional<Matrix> viewFrom(const Matrix& eyes, float elapsed)
{
    const float seconds = std::min(elapsed, kLongestEase);
    const Vector place = view::column(eyes, view::kPlace), last = view::column(g_eyes.value_or(eyes), view::kPlace);
    const Vector step{place[0] - last[0], place[1] - last[1], place[2] - last[2]};
    if (view::elsewhere(step, elapsed)) { // the answer was about the place left
        g_now.reset();
        g_wanted.reset();
        g_late = {};
    } else
        g_late = view::trailed(g_late, step, seconds);
    g_eyes = eyes;
    if (!g_wanted && !g_now)
        return std::nullopt;
    const Offset wanted = g_wanted ? *g_wanted : Offset{.ahead = g_now->ahead};
    g_now = view::eased(g_now.value_or(Offset{.ahead = wanted.ahead}), wanted, seconds);
    if (!g_wanted && g_now->length() < view::kAtTheEyes) {
        g_now.reset();
        return std::nullopt;
    }
    return view::moved(eyes, *g_now, g_late);
}

// After the game built a camera: each of its many, on the threads that build them. Only its view's goes further.
void cameraBuilt(void* camera)
{
    if (!g_following.load() || g_building.load() == GetCurrentThreadId() ||
        xm::own_memory::readPointer(reinterpret_cast<std::uintptr_t>(camera) - g_line->camera.offset) != g_viewTable)
        return;
    auto& matrix = *static_cast<Matrix*>(camera); // where a camera starts: the game just read it there
    bool answered = false;
    {
        const std::lock_guard lock(g_lock);
        const auto now = std::chrono::steady_clock::now();
        const float elapsed = std::chrono::duration<float>(now - std::exchange(g_builtAt, now)).count();
        answered = xm::modules::nowMs() - g_answeredAt < kCharacterMs;
        const auto moved = viewFrom(g_eyes && matrix == g_written ? *g_eyes : matrix, elapsed); // built twice a frame, maybe from ours
        g_outOfHead = g_now && g_now->length() > view::kOutOfHead;
        if (!moved && !g_wanted)
            g_following = false; // its driver raises it again while the switch is on
        if (moved) {
            matrix = g_written = *moved;
            g_building = GetCurrentThreadId();
            g_build(camera);
            g_building = 0;
        }
    }
    if (answered)
        showHead(g_outOfHead);
}

void answer(std::optional<Offset> wanted)
{
    const std::lock_guard lock(g_lock);
    g_wanted = wanted;
    g_answeredAt = xm::modules::nowMs();
}

// Where the game's own view is; none before it was first built.
std::optional<Vector> eyesPlace()
{
    const std::lock_guard lock(g_lock);
    return g_eyes ? std::optional(view::column(*g_eyes, view::kPlace)) : std::nullopt;
}

// The game's functions found and followed; false, said in the log, when one is not there.
bool follow(const xm::cry::Manifest& manifest)
{
    g_bases.of(manifest.startPatches.bases);
    const auto code = reinterpret_cast<std::uintptr_t>(GetModuleHandleA(manifest.script.empty() ? nullptr : manifest.script.c_str()));
    g_bases.look([code](const std::string& signature) { return xm::executable::find(code, signature); });
    const std::uintptr_t build = g_bases.named(g_line->built), head = g_bases.named(g_line->headShown);
    g_viewTable = xm::cry::classTable(g_line->camera.name);
    g_build = reinterpret_cast<BuildCamera>(build);
    std::string failed = !build || !head ? "its functions are not in this game's code (a game update?)"
                         : !g_viewTable  ? "no class " + g_line->camera.name
                                         : xm::detour::replaceWith(head, reinterpret_cast<const void*>(&headShown), g_showHead);
    if (failed.empty())
        failed = xm::detour::callAfter(build, cameraBuilt);
    say("third person: " + (failed.empty() ? std::string("the game's view followed") : failed));
    return failed.empty();
}

// Whether the line's eyes= or aim= asks for the game's own view now.
bool ownView()
{
    const auto character = reinterpret_cast<std::uintptr_t>(g_character.load());
    if (g_line->aiming && character && xm::own_memory::readAs<std::uint8_t>(character + *g_line->aiming).value_or(0) != 0)
        return true;
    const auto at = g_line->eyes ? g_bases.addressOf(*g_line->eyes) : std::nullopt;
    return at && xm::own_memory::readAs<std::uint32_t>(*at).value_or(0) != 0;
}

void drive(const xm::cry::Manifest& manifest, const std::string& lua, const bool* on, const Calls& calls)
{
    while (!xm::cry::ready())
        std::this_thread::sleep_for(kIdle);
    if (!follow(manifest))
        return;
    if (g_line->eyes && !g_bases.named(g_line->eyes->base)) // the others may be missing: a start patch changed their code
        say("third person: " + g_line->eyes->base + " is not in this game's code (a game update?): its eyes= never holds");
    std::string lastError;
    for (;;) {
        if (!std::atomic_ref(*const_cast<bool*>(on)).load() || !calls.ready()) {
            {
                const std::lock_guard lock(g_lock);
                g_wanted.reset(); // the last answer's time kept: a load's must go old
            }
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        g_following = true;
        const auto place = eyesPlace();
        if (!place) {
            std::this_thread::sleep_for(kIdle);
            continue;
        }
        const auto metres = [&](std::size_t axis) { return std::format("{}", (*place)[axis]); };
        std::string out;
        const bool ran = calls.lua(xm::syntax::fill(lua, {{"x", metres(0)}, {"y", metres(1)}, {"z", metres(2)}}), out); // at the game's next update: its pace
        const auto wanted = ran ? view::offsetOf(out) : std::nullopt;
        if (ran)
            answer(ownView() ? std::nullopt : wanted);
        xm::modules::sayChanged(lastError, ran && (wanted || out.empty()) ? "" : "third person: " + (ran ? "not four numbers: " + out : out));
    }
}

} // namespace

void start(const xm::cry::Manifest& manifest, const xm::cry::Line& line, const bool* on, Calls calls)
{
    g_line = &*line.view;
    std::thread([&manifest, &line, on, calls = std::move(calls)] { drive(manifest, line.lua, on, calls); }).detach();
}

std::optional<std::array<double, 3>> eyes()
{
    const std::lock_guard lock(g_lock);
    if (!g_now)
        return std::nullopt;
    const Vector place = view::column(*g_eyes, view::kPlace); // known: g_now is set as the view is built
    return std::array<double, 3>{place[0], place[1], place[2]};
}

} // namespace thirdperson
