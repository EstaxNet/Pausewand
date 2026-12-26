// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/game_thread.hpp"

#include "core/detour.hpp"
#include "core/executable.hpp"
#include "red4/engine.hpp" // ticking, stalls: the kit's

#include <atomic>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <format>
#include <memory>
#include <mutex>

namespace xm::red4 {
namespace {

std::mutex g_workLock;
std::condition_variable g_workDone;
std::deque<std::function<void()>> g_work;
std::uint64_t g_ticks = 0; // ticks since the hook: none, the game is not running yet
std::chrono::steady_clock::time_point g_lastTick; // under g_workLock
std::atomic<unsigned> g_stalls{0};
constexpr auto kStall = std::chrono::seconds(2); // no tick for this long: a load, a menu, the game paused
using Tick = bool (*)(void*, void*);
Tick g_tick = nullptr; // the tick our vtable entry replaced; null when the function itself is detoured
bool g_hooked = false; // the kit's work runs in the game, either way (hookTick's lock)

void ticked()
{
    std::deque<std::function<void()>> work;
    {
        const std::lock_guard guard(g_workLock);
        const auto now = std::chrono::steady_clock::now();
        if (g_ticks && now - g_lastTick > kStall)
            ++g_stalls;
        g_lastTick = now;
        ++g_ticks;
        work.swap(g_work);
    }
    for (auto& job : work)
        job();
    if (!work.empty())
        g_workDone.notify_all();
}

bool tick(void* state, void* app)
{
    const bool result = g_tick(state, app);
    ticked();
    return result;
}

// Where the hooked tick's vtable entry is noted for the process (hexadecimal), so that another module chains after it.
constexpr const wchar_t* kTickSlotVariable = L"PAUSEWAND_RED4_TICK_SLOT";

} // namespace

std::string hookTick(std::uintptr_t onTick)
{
    static std::mutex lock;
    const std::lock_guard guard(lock);
    if (g_hooked)
        return "";
    const auto [first, last] = executable::extent(executable::base());
    std::uintptr_t* slot = nullptr;
    MEMORY_BASIC_INFORMATION info{};
    for (std::uintptr_t at = first; at < last && !slot; at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)))
            break;
        const DWORD protect = info.Protect & 0xFF;
        if (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || protect == PAGE_EXECUTE_READ || protect == PAGE_EXECUTE ||
            protect == PAGE_NOACCESS)
            continue; // read directly below: a guard page would fault
        auto* words = static_cast<std::uintptr_t*>(info.BaseAddress);
        for (std::size_t i = 0; i < info.RegionSize / 8; ++i)
            if (words[i] == onTick) {
                slot = words + i;
                break;
            }
    }
    // Another module hooked it first (the entry no longer points at OnTick): the entry it noted, chained after it.
    wchar_t noted[32] = {};
    if (!slot && GetEnvironmentVariableW(kTickSlotVariable, noted, 32))
        slot = reinterpret_cast<std::uintptr_t*>(std::wcstoull(noted, nullptr, 16));
    // A mod loader took the entry (RED4ext puts its own functions in the state's vtable, and calls OnTick from them): the
    // function itself, which works beside a detour another mod made there (Cyber Engine Tweaks).
    if (!slot) {
        const std::string failed = detour::callAfter(onTick, [](void*) { ticked(); });
        g_hooked = failed.empty();
        return failed.empty() ? "" : "no vtable entry points at the running state's OnTick, and it cannot be detoured: " + failed;
    }
    DWORD protection = 0;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &protection))
        return "the running state's vtable entry cannot be written";
    g_tick = reinterpret_cast<Tick>(*slot);
    *slot = reinterpret_cast<std::uintptr_t>(&tick);
    g_hooked = true;
    VirtualProtect(slot, 8, protection, &protection);
    SetEnvironmentVariableW(kTickSlotVariable, std::format(L"{:X}", reinterpret_cast<std::uintptr_t>(slot)).c_str());
    return "";
}

bool onGameThread(std::function<void()> job, std::chrono::milliseconds timeout, std::string& error)
{
    enum class State { queued, running, done, cancelled };
    auto state = std::make_shared<State>(State::queued);
    std::unique_lock guard(g_workLock);
    g_work.push_back([job = std::move(job), state] {
        {
            const std::lock_guard lock(g_workLock);
            if (*state == State::cancelled)
                return;
            *state = State::running;
        }
        job();
        const std::lock_guard lock(g_workLock);
        *state = State::done;
    });
    if (g_workDone.wait_for(guard, timeout, [&] { return *state == State::done; }))
        return true;
    if (*state == State::running) {
        g_workDone.wait(guard, [&] { return *state == State::done; });
        return true;
    }
    *state = State::cancelled;
    error = g_ticks ? "the game did not tick in time" : "the game is not running yet";
    return false;
}

bool ticking()
{
    const std::lock_guard guard(g_workLock);
    return g_ticks && std::chrono::steady_clock::now() - g_lastTick < kStall;
}

unsigned stalls()
{
    return g_stalls.load();
}

} // namespace xm::red4
