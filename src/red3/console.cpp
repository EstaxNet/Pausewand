// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 3: the console's executor, found from its own text, called from the game engine's Tick (its virtual table slot
// replaced), so that a command runs on the game's thread between two frames, as one typed in the debug console does.
//
// Found offline in the engine's executable (2026-12-05): the debug server's command loop copies "Spam: Command executed
// without errors" next to its call of the executor, bool Execute(unused, const TString<char>& command, TString<char>& out),
// right after "lea rdx, [rbx+4]" (the command in its queue entry); the output is freed by the engine's free, called just
// after with "mov rcx, rbp". The loop only runs when the debug server is on: the executor is called here instead. Only
// the scripts' exec functions run so: a plain function is refused.
//
// Each module linking this kit hooks the slot once (the player module, a creator's discovery module): the second chains
// to the first. Safe because the menu never unloads a module that started.
#include "red3/console.hpp"
#include "red3/image.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <deque>
#include <functional>
#include <mutex>
#include <string_view>
#include <vector>

namespace xm::red3 {
namespace {

#pragma pack(push, 4)
struct TString {  // the engine's string: its characters (with the final zero) and their count
    char* data;
    std::uint32_t size;
};
#pragma pack(pop)

using Execute = bool (*)(void*, const TString*, TString*);
using Free = void (*)(void*);
using Tick = void (*)(void*, float);



const std::uint8_t* callTarget(const std::uint8_t* call)
{
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    return call + 5 + rel;
}

// A call's target that is a function's start: in the code, after the padding or the return that ends the function
// before it. An 0xE8 byte inside another instruction lands elsewhere: refused.
const std::uint8_t* functionCalled(const Image& image, const std::uint8_t* call)
{
    const std::uint8_t* target = callTarget(call);
    if (!inCode(image, target) || !inCode(image, target - 1))
        return nullptr;
    return target[-1] == 0xCC || target[-1] == 0xC3 || target[-1] == 0x90 ? target : nullptr;
}

constexpr int kTickSlot = 11;  // CR4GameEngine::Tick(float): it calls CBaseEngine::Tick, the main loop's frame

struct Request {
    std::string command;
    std::function<void()> native; // run instead of a command: native code on the game's thread (runNative)
    std::string out;
    bool ok = false;
    bool done = false;
    bool* groupFailed = nullptr; // its caller's, for commands run as one: one failed, the others after it are not run
};

std::mutex g_mutex;
std::condition_variable g_doneSignal;
std::deque<Request*> g_pending;
Execute g_execute = nullptr;
Free g_free = nullptr;
Tick g_tick = nullptr;
std::string g_installError = "not installed";

// One command, on the game's thread. A fault in the game's command is caught: it says so instead of ending the game.
// A native job, an access violation inside it caught as a console command's is: the game goes on.
bool nativeGuarded(const std::function<void()>& work)
{
    __try {
        work();
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool executeGuarded(const TString* command, TString* out)
{
    __try {
        return g_execute(nullptr, command, out);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

constexpr auto kStall = std::chrono::seconds(2); // no tick for this long: the game was loading (or paused)
std::atomic<unsigned> g_stalls = 0;

void tick(void* engine, float seconds)
{
    static std::chrono::steady_clock::time_point last;
    const auto now = std::chrono::steady_clock::now();
    if (last != std::chrono::steady_clock::time_point{} && now - last > kStall)
        ++g_stalls;
    last = now;
    std::deque<Request*> batch;
    {
        std::lock_guard lock(g_mutex);
        batch.swap(g_pending); // its callers wait for each request taken, and free it
    }
    for (Request* request : batch) {
        if (request->native) {
            const bool ok = nativeGuarded(request->native);
            std::lock_guard lock(g_mutex);
            request->ok = ok;
            request->out = ok ? "" : "the call faulted (an object gone since it was asked for?)";
            request->done = true;
            continue;
        }
        std::string text = request->command;
        TString command{text.data(), static_cast<std::uint32_t>(text.size() + 1)};
        if (request->groupFailed && *request->groupFailed) { // an earlier one of its caller's failed
            std::lock_guard lock(g_mutex);
            request->out = "not run: the command before it failed";
            request->done = true;
            continue;
        }
        TString out{nullptr, 0};
        const bool ok = executeGuarded(&command, &out);
        if (!ok && request->groupFailed)
            *request->groupFailed = true;
        std::string printed = out.data && out.size ? std::string(out.data, strnlen(out.data, out.size)) : "";
        if (out.data)
            g_free(out.data);
        std::lock_guard lock(g_mutex);
        request->ok = ok;
        request->out = std::move(printed);
        request->done = true;
    }
    if (!batch.empty())
        g_doneSignal.notify_all();
    g_tick(engine, seconds);
}

// Queues the requests for the engine's next tick and waits for them, under `lock` (g_mutex). False when no tick took them
// within `timeoutMs`: still queued (the tick takes a whole batch, so all of them are), they are taken out and freed, never
// run later, since the caller is told they failed. Taken by the tick already: they run now, waited for, so that the
// caller is told what ran; then the caller frees them.
bool submit(const std::vector<Request*>& requests, std::unique_lock<std::mutex>& lock, std::string& out, int timeoutMs)
{
    g_pending.insert(g_pending.end(), requests.begin(), requests.end());
    const auto allDone = [&] { return std::ranges::all_of(requests, [](const Request* r) { return r->done; }); };
    if (g_doneSignal.wait_for(lock, std::chrono::milliseconds(timeoutMs), allDone))
        return true;
    if (std::ranges::find(g_pending, requests.front()) == g_pending.end()) {
        g_doneSignal.wait(lock, allDone);
        return true;
    }
    for (Request* request : requests) {
        g_pending.erase(std::ranges::find(g_pending, request));
        delete request;
    }
    out = "no engine tick within the time given (the game paused, or still loading)";
    return false;
}

} // namespace

std::string install()
{
    static std::once_flag once;
    std::call_once(once, [] {
        const Image image = game();
        const std::uint8_t* text = findBytes(image, std::string_view("Spam: Command executed without errors\0", 38));
        const std::uint8_t* use = text ? firstReference(image, text) : nullptr;
        if (!use) {
            g_installError = "the console's command loop was not found (its text, then its use)";
            return;
        }
        // Back from the text's use to "lea rdx, [rbx+4]; ... call Execute"; on to "mov rcx, rbp; call Free".
        for (const std::uint8_t* p = use; p > use - 0x100 && !g_execute; --p)
            if (std::memcmp(p, "\x48\x8D\x53\x04", 4) == 0)
                for (const std::uint8_t* q = p + 4; q < p + 0x20 && !g_execute; ++q)
                    if (*q == 0xE8)
                        if (const std::uint8_t* target = functionCalled(image, q))
                            g_execute = reinterpret_cast<Execute>(const_cast<std::uint8_t*>(target));
        for (const std::uint8_t* p = use; p < use + 0x80 && !g_free; ++p)
            if (std::memcmp(p, "\x48\x8B\xCD\xE8", 4) == 0)
                if (const std::uint8_t* target = functionCalled(image, p + 3))
                    g_free = reinterpret_cast<Free>(const_cast<std::uint8_t*>(target));
        void** table = vtableOf(image, ".?AVCR4GameEngine@@");
        if (!g_execute || !g_free || !table) {
            g_installError = !table ? "CR4GameEngine's virtual table was not found" : "the console's executor was not found";
            return;
        }
        DWORD protection;
        if (!VirtualProtect(table + kTickSlot, 8, PAGE_READWRITE, &protection)) {
            g_installError = "the engine's virtual table cannot be written";
            return;
        }
        g_tick = reinterpret_cast<Tick>(table[kTickSlot]);
        table[kTickSlot] = reinterpret_cast<void*>(&tick);
        VirtualProtect(table + kTickSlot, 8, protection, &protection);
        g_installError.clear();
    });
    return g_installError;
}

unsigned stalls()
{
    return g_stalls.load();
}


bool run(const std::vector<std::string>& commands, std::string& out, int timeoutMs)
{
    if (commands.empty()) { // a switch's on or off part left empty: nothing run is no success
        out = "no command given";
        return false;
    }
    if (const std::string error = install(); !error.empty()) {
        out = error;
        return false;
    }
    // Queued together: the tick takes them all in one batch, run one after the other within the same frame.
    std::vector<Request*> requests; // freed by this caller once done
    bool groupFailed = false;       // lives until they are all done: waited for below
    for (const std::string& command : commands)
        requests.push_back(new Request{.command = command, .groupFailed = &groupFailed});
    std::unique_lock lock(g_mutex);
    if (!submit(requests, lock, out, timeoutMs))
        return false;
    bool ok = true;
    out.clear();
    for (Request* request : requests) {
        if (ok) { // what the first one that failed printed, or the last one's
            out = request->out;
            ok = request->ok;
        }
        delete request;
    }
    return ok;
}

bool run(const std::string& command, std::string& out, int timeoutMs)
{
    return run(std::vector<std::string>{command}, out, timeoutMs);
}

bool runNative(std::function<void()> work, std::string& out, int timeoutMs)
{
    if (const std::string error = install(); !error.empty()) {
        out = error;
        return false;
    }
    auto* request = new Request{.native = std::move(work)};
    std::unique_lock lock(g_mutex);
    if (!submit({request}, lock, out, timeoutMs))
        return false;
    const bool ok = request->ok;
    out = std::move(request->out);
    delete request;
    return ok;
}

} // namespace xm::red3
