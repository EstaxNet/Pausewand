// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/calls.hpp"

#include "core/detour.hpp"
#include "core/own_memory.hpp"
#include "core/read_number.hpp"
#include "core/replaced.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cctype>
#include <array>
#include <utility>
#include <atomic>
#include <chrono>
#include <deque>
#include <charconv>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace calls {
namespace {

using ProcessEvent = void(__fastcall*)(void* object, void* function, void* params);

struct Pending {
    void* object;
    void* function;
    void* params;
    std::atomic<bool> done{false};
    DWORD exception = 0;
    bool gone = false;           // its object was no longer in the engine's table: not called
    void* const* each = nullptr; // callEach: parameter blocks, one call per block, all in this one pass
    std::size_t count = 0;
    void (*work)(void*) = nullptr; // callNative: run with `params` instead of a call of the object's function
};

ProcessEvent g_original = nullptr; // the trampoline: the game's first instructions, then a jump back
// The calls the module's threads asked, run in order by the game thread at its next ProcessEvent, as many as
// kBatchBudget allows (the rest at the next one, a moment later): a slow call no longer holds the others' callers.
std::mutex g_queueLock;                // guards g_queue
std::deque<Pending*> g_queue;          // under g_queueLock
std::atomic<int> g_queued{0};          // its size, read without the lock at each ProcessEvent
constexpr auto kBatchBudget = std::chrono::milliseconds(2); // game-thread time per ProcessEvent for queued calls
constexpr int kTakeWaitMs = 3000;      // a call not taken by then is dropped: the game is paused or loading
constexpr int kStillRunningMs = 5000;  // a call taken but not back by then is said in the log (the game stuck in it)
std::function<void(const std::string&)> g_warn; // setWarn's, set once before the detour runs
DWORD g_gameThread = 0;
thread_local bool t_running = false;
// install's copy of the engine's tables (atomic: written by the installing thread, read by the game thread).
std::atomic<const xm::unreal::Reader*> g_reader{nullptr};
std::atomic<std::uint64_t> g_seen{0};          // passes through the detour, all threads
std::atomic<std::uint64_t> g_seenOnGame{0};    // of which on the game thread
std::atomic<std::uint32_t> g_lastThread{0};    // last thread seen, to spot the right one if the guess is wrong

// The calls dropped (see block): filled once each, before the count that makes them seen.
struct Block {
    std::uintptr_t function = 0;
    xm::unreal::Location at;
    const bool* active = nullptr;
    const std::atomic<std::uintptr_t>* value = nullptr;
    std::atomic<std::uint64_t> dropped{0};
};
Block g_blocks[kMaxBlocks];
std::atomic<int> g_blockCount{0};
std::mutex g_blocking;

// addAfter's one function: its parameter's offset, the object, the delta and what follows, set before the function that makes them seen. The
// rest is written by the thread making the calls (the game's), read by any.
std::int32_t g_addOut = 0;
const std::atomic<std::uintptr_t>* g_addObject = nullptr;
const float* g_addDelta = nullptr;
void (*g_addThen)(std::uintptr_t object) = nullptr;
std::atomic<std::uintptr_t> g_addFunction{0};
std::atomic<std::uint64_t> g_addCalls{0};
std::atomic<float> g_addLast{0};
std::atomic<bool> g_adding{true};

// The loads askSoft asked which the engine said done, by their ids: it calls this function of the world with the id.
constexpr std::int32_t kFirstLoad = 0x50570000;
constexpr std::uintptr_t kObjectName = 0x18; // UObjectBase::NamePrivate
std::atomic<std::uintptr_t> g_loadDone{0};
std::mutex g_loadLock;
std::unordered_set<std::int32_t> g_loadsDone; // under g_loadLock, each taken out by the one waiting for it

std::atomic<bool> g_tracing{false};
std::mutex g_traceLock;
std::vector<std::uintptr_t> g_watched;
std::unordered_map<std::uintptr_t, Traced> g_traced;

// Words read under a guard: a function with fewer parameters leaves stack memory after them, readable but not always,
// and a word followed as a pointer may be no pointer at all.
bool readWords(const void* from, std::uintptr_t (&words)[kTraceWords])
{
    __try {
        std::memcpy(words, from, sizeof(words));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool isWatched(std::uintptr_t word)
{
    return word && std::ranges::find(g_watched, word) != g_watched.end();
}

void trace(void* function, void* params)
{
    const std::lock_guard guard(g_traceLock);
    Traced& entry = g_traced[reinterpret_cast<std::uintptr_t>(function)];
    ++entry.calls;
    std::uintptr_t words[kTraceWords] = {};
    if (!params || !readWords(params, words))
        return;
    bool found = false;
    for (int i = 0; i < kTraceWords; ++i) {
        if (isWatched(words[i])) {
            entry.direct |= 1u << i;
            found = true;
            continue;
        }
        // Behind it, when it looks like a pointer.
        std::uintptr_t inner[kTraceWords] = {};
        if (!xm::own_memory::couldPoint(words[i]) || !readWords(reinterpret_cast<const void*>(words[i]), inner))
            continue;
        for (int j = 0; j < kTraceWords; ++j)
            if (isWatched(inner[j])) {
                entry.behind |= 1ull << (i * kTraceWords + j);
                found = true;
            }
    }
    if (found)
        ++entry.watched;
}

std::atomic<bool> g_capturing{false};
std::mutex g_eventLock;
std::vector<std::uintptr_t> g_captured;
std::deque<calls::Event> g_events;

// The parameters' first bytes; a block shorter than kEventBytes is followed by the caller's stack, readable but
// meaningless, so the reader decodes only the fields the function declares.
bool copyParams(const void* from, std::uint8_t* to)
{
    __try {
        std::memcpy(to, from, calls::kEventBytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void capture(void* object, void* function, void* params)
{
    const std::lock_guard guard(g_eventLock);
    if (std::ranges::find(g_captured, reinterpret_cast<std::uintptr_t>(function)) == g_captured.end())
        return;
    calls::Event event{reinterpret_cast<std::uintptr_t>(object), reinterpret_cast<std::uintptr_t>(function), GetTickCount64()};
    if (params)
        copyParams(params, event.params.data());
    if (g_events.size() >= calls::kMaxEvents)
        g_events.pop_front();
    g_events.push_back(event);
}

// The word the block compares: at its offset, or behind the pointer there; 0 if it cannot be read.
std::uintptr_t heldAt(const void* params, const xm::unreal::Location& at)
{
    std::uintptr_t word = 0;
    __try {
        std::memcpy(&word, static_cast<const std::uint8_t*>(params) + at.offset, sizeof(word));
        if (at.inner >= 0)
            word = word ? xm::own_memory::wordBehind(word, static_cast<std::uintptr_t>(at.inner)) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return word;
}

bool dropped(void* function, void* params)
{
    for (int n = 0, count = g_blockCount.load(std::memory_order_acquire); n < count; ++n) {
        Block& b = g_blocks[n];
        if (reinterpret_cast<std::uintptr_t>(function) != b.function || !params ||
            !std::atomic_ref(*const_cast<bool*>(b.active)).load(std::memory_order_relaxed))
            continue;
        const std::uintptr_t held = heldAt(params, b.at);
        if (held && held == b.value->load(std::memory_order_relaxed)) {
            b.dropped.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

// No C++ object to destroy here: __try does not allow it.
DWORD runGuarded(Pending* pending)
{
    __try {
        if (pending->work)
            pending->work(pending->params);
        else if (!pending->each)
            g_original(pending->object, pending->function, pending->params);
        for (std::size_t i = 0; pending->each && i < pending->count; ++i)
            g_original(pending->object, pending->function, pending->each[i]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    return 0;
}

// A call asked by another thread, run here on the game thread at its next ProcessEvent; its object checked right before
// (the caller found it alive earlier, maybe before a load or a collection freed it). Not held back until the game is
// between two of its calls: a blocking load run there (an item's picture) waited forever in one game (2026-12-08).
void runPending(Pending* pending)
{
    const xm::unreal::Reader* reader = g_reader.load();
    pending->gone = !reader || !reader->itemOf(reinterpret_cast<std::uintptr_t>(pending->object));
    const bool inAnother = std::exchange(t_running, true); // callHere, from code a queued call runs
    if (!pending->gone)
        pending->exception = runGuarded(pending);
    t_running = inAnother;
    pending->done = true;
    WakeByAddressSingle(&pending->done); // its caller at once, not at its next poll (only the address is used)
}

// The queued calls, in order, until none is left or the batch's time is spent.
void runQueued()
{
    const auto start = std::chrono::steady_clock::now();
    do {
        Pending* pending = nullptr;
        {
            const std::lock_guard lock(g_queueLock);
            if (g_queue.empty())
                return;
            pending = g_queue.front();
            g_queue.pop_front();
            g_queued.fetch_sub(1, std::memory_order_relaxed);
        }
        runPending(pending);
    } while (std::chrono::steady_clock::now() - start < kBatchBudget);
}

void __fastcall detour(void* object, void* function, void* params)
{
    g_seen.fetch_add(1, std::memory_order_relaxed);
    g_lastThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    if (!t_running && GetCurrentThreadId() == g_gameThread) {
        g_seenOnGame.fetch_add(1, std::memory_order_relaxed);
        if (g_queued.load(std::memory_order_relaxed) > 0)
            runQueued();
    }
    if (g_tracing.load(std::memory_order_relaxed))
        trace(function, params);
    if (g_capturing.load(std::memory_order_relaxed))
        capture(object, function, params);
    if (dropped(function, params))
        return;
    if (params && reinterpret_cast<std::uintptr_t>(function) == g_loadDone.load(std::memory_order_relaxed))
        if (const std::int32_t id = *static_cast<const std::int32_t*>(params); id > kFirstLoad) {
            const std::lock_guard guard(g_loadLock);
            g_loadsDone.insert(id);
        }
    g_original(object, function, params);
    if (params && reinterpret_cast<std::uintptr_t>(function) == g_addFunction.load(std::memory_order_acquire)) {
        float& out = *reinterpret_cast<float*>(static_cast<std::uint8_t*>(params) + g_addOut);
        const bool ours = reinterpret_cast<std::uintptr_t>(object) == g_addObject->load(std::memory_order_relaxed);
        if (ours && g_adding.load(std::memory_order_relaxed))
            out += std::atomic_ref(*const_cast<float*>(g_addDelta)).load(std::memory_order_relaxed);
        g_addLast.store(out, std::memory_order_relaxed);
        if (ours) {
            g_addCalls.fetch_add(1, std::memory_order_relaxed);
            g_addThen(reinterpret_cast<std::uintptr_t>(object));
        }
    }
}

// The game thread of Unreal on Windows is the process's main thread: the oldest one.
DWORD mainThread()
{
    DWORD oldest = 0;
    ULONGLONG oldestTime = ~0ull;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof(entry)};
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId())
            continue;
        if (const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID)) {
            FILETIME created{}, unused{};
            if (GetThreadTimes(thread, &created, &unused, &unused, &unused)) {
                const ULONGLONG time = static_cast<ULONGLONG>(created.dwHighDateTime) << 32 | created.dwLowDateTime;
                if (time < oldestTime) {
                    oldestTime = time;
                    oldest = entry.th32ThreadID;
                }
            }
            CloseHandle(thread);
        }
    }
    CloseHandle(snapshot);
    return oldest;
}

using xm::detour::allocateNear;
using xm::detour::buildTrampoline;
using xm::detour::findCave;
using xm::detour::kCallAbsolute;
using xm::detour::kJumpAbsolute;
using xm::detour::resumeAll;
using xm::detour::suspendOthers;
using xm::detour::writeCode;
using xm::detour::writePatch;
using xm::detour::Patched;

// Already detoured by someone else (another of our modules, UE4SS...): the function starts with jmp [rip+disp32],
// whose address sits in a slot, right after the jump or elsewhere (UE4SS). Their trampoline comes back right after
// that jump, so no code byte may change: the slot is pointed to our detour instead, and what it held becomes our
// "original".
std::string chainExisting(std::uintptr_t target, const std::uint8_t* code)
{
    std::int32_t displacement = 0;
    std::memcpy(&displacement, code + 2, 4);
    auto* slotAddress = reinterpret_cast<void**>(target + 6 + static_cast<std::intptr_t>(displacement));
    DWORD protection = 0;
    // The slot may share a page with running code (ours sits right after the jump): it must stay executable.
    if (!VirtualProtect(slotAddress, 8, PAGE_EXECUTE_READWRITE, &protection))
        return "error: cannot write the existing detour's address";
    g_gameThread = mainThread();
    g_original = reinterpret_cast<ProcessEvent>(*slotAddress);
    std::atomic_ref(*slotAddress).store(reinterpret_cast<void*>(&detour)); // one aligned write: no thread sees half of it
    VirtualProtect(slotAddress, 8, protection, &protection);
    return std::format("ok, ProcessEvent 0x{:X} already detoured: chained through its address slot 0x{:X}, game thread {}",
                       target, reinterpret_cast<std::uintptr_t>(slotAddress), g_gameThread);
}

// Unreal's integer properties, signed or not, 8 to 64 bits; a byte or an enum is one too.
bool integerProperty(const std::string& type)
{
    static constexpr const char* kTypes[] = {"IntProperty", "Int8Property", "Int16Property", "Int64Property", "UInt16Property",
                                             "UInt32Property", "ByteProperty", "EnumProperty"};
    return std::ranges::find(kTypes, type) != std::end(kTypes);
}

// The one install error a later try may not get: a thread happened to be in ProcessEvent's first bytes 50 times.
constexpr const char* kBusy = "error: a thread kept running the first bytes of ProcessEvent";
constexpr const char* kRefused = "error: the first bytes of ProcessEvent cannot be written";
constexpr const char* kNotTaken = "error: the game thread did not run the call within 3 s (game paused or loading?)";

} // namespace

bool retryable(const std::string& error)
{
    return error == kBusy;
}

bool notTaken(const std::string& error)
{
    return error == kNotTaken;
}

std::string install(const xm::unreal::Reader& ue, int slot)
{
    // The holder and the inventory install from their own threads: a second one reading the code after the first
    // patched it would take our jump for someone else's and chain the detour to itself.
    static std::mutex installing;
    const std::lock_guard guard(installing);
    if (g_original)
        return "";
    if (!g_reader.load())
        g_reader = new xm::unreal::Reader(ue); // for the process's life: the detour may run until it ends
    const std::uintptr_t object = ue.object(0);
    std::uintptr_t vtable = 0, target = 0;
    SIZE_T done = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(object), &vtable, 8, &done)
        || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(vtable + slot * 8), &target, 8, &done))
        return "error: cannot read the virtual table";

    std::uint8_t code[64] = {};
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(target), code, sizeof(code), &done))
        return std::format("error: cannot read the code at 0x{:X} (wrong processevent slot?)", target);
    if (code[0] == 0xFF && code[1] == 0x25)
        return chainExisting(target, code);

    // The function's start becomes a 5-byte relative jump to a relay near it, which jumps to the detour: a thread inside
    // a call made by these first bytes (Unreal 5.5's thunk starts with one) returns right after that call, which a
    // 14-byte absolute jump would have overwritten.
    const xm::detour::Relay relay = xm::detour::relayNear(target);
    if (!relay.at)
        return "error: no memory within 2 GB of ProcessEvent, and no padding in the game's code to use";
    auto* trampoline = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline) {
        xm::detour::releaseRelay(relay);
        return "error: VirtualAlloc";
    }
    std::size_t length = 0;
    if (std::string failed = buildTrampoline(code, sizeof(code), target, xm::detour::kRelativeJump, trampoline, length); !failed.empty()) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        xm::detour::releaseRelay(relay);
        return failed;
    }
    if (!xm::detour::aimRelay(relay, reinterpret_cast<std::uintptr_t>(&detour))) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        xm::detour::releaseRelay(relay);
        return "error: cannot write the relay";
    }
    std::uint8_t patch[xm::detour::kPatchMost];
    xm::detour::patchToRelay(target, relay, patch);

    g_gameThread = mainThread();
    g_original = reinterpret_cast<ProcessEvent>(trampoline);
    const Patched patched = writePatch(target, patch, length);
    if (patched == Patched::Written)
        return std::format("ok, ProcessEvent 0x{:X} detoured ({} bytes moved), game thread {}", target, length, g_gameThread);
    g_original = nullptr;
    VirtualFree(trampoline, 0, MEM_RELEASE);
    xm::detour::releaseRelay(relay);
    return patched == Patched::Busy ? kBusy : kRefused;
}

// Whether `pending` is done within `ms` milliseconds: woken by the game thread as soon as it is (WaitOnAddress).
static bool waitDone(Pending& pending, int ms)
{
    const auto until = GetTickCount64() + static_cast<ULONGLONG>(ms);
    for (;;) {
        if (pending.done.load())
            return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= until)
            return false;
        bool undone = false;
        WaitOnAddress(&pending.done, &undone, sizeof(undone), static_cast<DWORD>(until - now));
    }
}

// A call put in the game thread's queue.
static void enqueue(Pending& pending)
{
    const std::lock_guard lock(g_queueLock);
    g_queue.push_back(&pending);
    g_queued.fetch_add(1, std::memory_order_relaxed);
}

// A call taken out of the queue if the game thread has not taken it yet; false when it has (it is running).
static bool takeBack(Pending& pending)
{
    const std::lock_guard lock(g_queueLock);
    const auto queued = std::ranges::find(g_queue, &pending);
    if (queued == g_queue.end())
        return false;
    g_queue.erase(queued);
    g_queued.fetch_sub(1, std::memory_order_relaxed);
    return true;
}

// Said in the log: a call the game thread took and has not given back, `ms` after it was asked.
static void warnStillRunning(const void* function, int ms)
{
    if (!g_warn)
        return;
    const xm::unreal::Reader* reader = g_reader.load();
    g_warn(std::format("a call of {} asked {} s ago has not come back from the game thread",
                       !function ? "native code" : reader ? reader->nameOf(reinterpret_cast<std::uintptr_t>(function)) : std::format("{}", function),
                       ms / 1000));
}

void setWarn(std::function<void(const std::string&)> warn)
{
    g_warn = std::move(warn);
}

// `pending` run by the game thread, waited for: "", or an error.
static std::string finish(Pending& pending)
{
    if (!g_original)
        return "error: ProcessEvent not detoured";
    enqueue(pending);
    if (!waitDone(pending, kTakeWaitMs)) {
        if (takeBack(pending))
            return kNotTaken;
        // Running: waited out, said in the log while it does not come back (the game stuck in it).
        for (int waited = kTakeWaitMs + kStillRunningMs; !waitDone(pending, kStillRunningMs); waited += kStillRunningMs)
            warnStillRunning(pending.function, waited);
    }
    if (pending.gone)
        return std::format("error: object 0x{:X} is gone (unloaded or collected): not called", reinterpret_cast<std::uintptr_t>(pending.object));
    return pending.exception ? std::format("error: exception 0x{:08X} in the call", pending.exception) : "";
}

std::string callNative(std::uintptr_t object, void (*work)(void* context), void* context)
{
    Pending pending{reinterpret_cast<void*>(object), nullptr, context};
    pending.work = work;
    return finish(pending);
}

std::string call(std::uintptr_t object, std::uintptr_t function, void* params)
{
    return callEach(object, function, std::span<void* const>(&params, 1));
}

bool callHere(std::uintptr_t object, std::uintptr_t function, void* params)
{
    if (!g_original || GetCurrentThreadId() != g_gameThread)
        return false;
    Pending pending{reinterpret_cast<void*>(object), reinterpret_cast<void*>(function), params};
    runPending(&pending);
    return !pending.gone && !pending.exception;
}

std::string callEach(std::uintptr_t object, std::uintptr_t function, std::span<void* const> params)
{
    if (params.empty()) // nothing to call (every row of a table skipped): a call without parameters would crash
        return {};
    Pending pending{reinterpret_cast<void*>(object), reinterpret_cast<void*>(function), params[0]};
    if (params.size() > 1)
        pending.each = params.data(), pending.count = params.size();
    return finish(pending);
}

std::string callForEach(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t object, std::uintptr_t function,
                        const std::vector<std::vector<std::string>>& argLists, std::vector<std::vector<std::uint8_t>>& blocks)
{
    blocks.assign(argLists.size(), {}); // not resized once filled: their texts are in them
    std::vector<void*> params;
    for (std::size_t i = 0; i < argLists.size(); ++i) {
        if (std::string failed = fillParams(ue, read, function, argLists[i], blocks[i]); !failed.empty())
            return failed;
        params.push_back(blocks[i].data());
    }
    return callEach(object, function, params);
}

const std::atomic<std::uint64_t>* block(std::uintptr_t function, xm::unreal::Location at, const bool* active,
                                        const std::atomic<std::uintptr_t>* value)
{
    const std::lock_guard guard(g_blocking);
    const int n = g_blockCount.load();
    if (n >= kMaxBlocks)
        return nullptr;
    g_blocks[n].function = function;
    g_blocks[n].at = at;
    g_blocks[n].active = active;
    g_blocks[n].value = value;
    g_blockCount.store(n + 1, std::memory_order_release);
    return &g_blocks[n].dropped;
}

std::uint64_t addedCalls() { return g_addCalls.load(std::memory_order_relaxed); }
float addedLast() { return g_addLast.load(std::memory_order_relaxed); }
void setAdding(bool on) { g_adding.store(on, std::memory_order_relaxed); }

void addAfter(std::uintptr_t function, const std::atomic<std::uintptr_t>& object, std::int32_t out, const float* delta,
              void (*then)(std::uintptr_t object))
{
    g_addFunction.store(0, std::memory_order_release); // the detour stops using the old ones before they change
    g_addObject = &object;
    g_addOut = out;
    g_addDelta = delta;
    g_addThen = then;
    g_addFunction.store(function, std::memory_order_release);
}

namespace {

// UFunction's native pointer: the first pointer into executable memory after UStruct's fields (+0xD8 in UE 5.4-5.5,
// 0x50 further where a studio's engine grew UStruct).
constexpr std::uintptr_t kFuncFrom = 0x90, kFuncTo = 0x150;

using Native = void (*)(void* context, void* stack, void* result);
struct Answering {
    Native original = nullptr;
    std::uint64_t value = 0;
    int size = 0;
    const bool* active = nullptr;
};
Answering g_answering[kMaxAnswers];
std::mutex g_answerLock;
int g_answerCount = 0;

bool readPointer(std::uintptr_t at, std::uintptr_t& out)
{
    __try {
        out = *reinterpret_cast<const std::uintptr_t*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool executable(std::uintptr_t address)
{
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) && info.State == MEM_COMMIT &&
           (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

// One per slot: a native function's frame does not say which function runs (from a blueprint, it is the caller's).
template <int Slot>
void answered(void* context, void* stack, void* result)
{
    const Answering& answer = g_answering[Slot];
    if (!*answer.active) {
        answer.original(context, stack, result);
        return;
    }
    // P_FINISH, as the game's own does: from a blueprint, the frame's code is past the (absent) parameters' end mark.
    auto*& code = *reinterpret_cast<std::uint8_t**>(static_cast<std::uint8_t*>(stack) + 0x20);
    if (code)
        ++code;
    if (result)
        std::memcpy(result, &answer.value, static_cast<std::size_t>(answer.size));
}

template <int... Slots>
constexpr std::array<Native, sizeof...(Slots)> thunks(std::integer_sequence<int, Slots...>)
{
    return {&answered<Slots>...};
}
constexpr auto kThunks = thunks(std::make_integer_sequence<int, kMaxAnswers>{});

} // namespace

Patched patchCode(std::uintptr_t at, const std::uint8_t* bytes, std::size_t size)
{
    return at && executable(at) ? writePatch(at, bytes, size) : Patched::Refused;
}

bool answer(std::uintptr_t function, std::uint64_t value, int size, const bool* active)
{
    const std::lock_guard guard(g_answerLock);
    if (g_answerCount >= kMaxAnswers || size < 1 || size > 8)
        return false;
    for (std::uintptr_t at = function + kFuncFrom; at < function + kFuncTo; at += 8) {
        std::uintptr_t native = 0;
        if (!readPointer(at, native) || !native || !executable(native))
            continue;
        if (std::ranges::find(kThunks, reinterpret_cast<Native>(native)) != kThunks.end())
            return true; // answered already
        const int slot = g_answerCount++;
        g_answering[slot] = {reinterpret_cast<Native>(native), value, size, active};
        reinterpret_cast<std::atomic<std::uintptr_t>*>(at)->store(reinterpret_cast<std::uintptr_t>(kThunks[slot]));
        return true;
    }
    return false;
}

std::string answer(const xm::unreal::Reader& ue, std::uintptr_t function, const std::string& text, const bool* active)
{
    const auto fields = ue.fields(function);
    if (fields.size() != 1 || !(fields[0].flags & xm::unreal::kReturnParm))
        return "only a function without parameters, returning a value, can be answered";
    const std::string& type = fields[0].type;
    std::uint64_t value = 0;
    int size = 4;
    if (type == "BoolProperty") {
        if (text != "true" && text != "false")
            return "a bool function answers true or false";
        value = text == "true";
        size = 1;
    } else if (type == "IntProperty") {
        std::int32_t number = 0;
        if (!xm::readNumber(text, number))
            return "an int function answers a whole number";
        std::memcpy(&value, &number, 4);
    } else if (type == "FloatProperty") {
        float number = 0;
        if (!xm::readNumber(text, number))
            return "a float function answers a number";
        std::memcpy(&value, &number, 4);
    } else {
        return "its return value is a " + type + ": only bool, int and float are answered";
    }
    return answer(function, value, size, active) ? "" : "no native pointer found, or no room left";
}

void captureEvents(std::vector<std::uintptr_t> functions)
{
    const std::lock_guard guard(g_eventLock);
    g_captured = std::move(functions);
    g_capturing = !g_captured.empty();
    if (!g_capturing)
        g_events.clear();
}

std::vector<Event> takeEvents()
{
    const std::lock_guard guard(g_eventLock);
    std::vector<Event> taken(g_events.begin(), g_events.end());
    g_events.clear();
    return taken;
}

void startTrace(std::vector<std::uintptr_t> watched)
{
    const std::lock_guard guard(g_traceLock);
    g_watched = std::move(watched);
    g_traced.clear();
    g_tracing = true;
}

std::unordered_map<std::uintptr_t, Traced> stopTrace()
{
    g_tracing = false;
    const std::lock_guard guard(g_traceLock);
    return std::move(g_traced);
}

std::string stats()
{
    return std::format("detour passes {}, on game thread {} ({}), last thread {}", g_seen.load(), g_seenOnGame.load(),
                       g_gameThread, g_lastThread.load());
}

} // namespace calls

namespace calls {

std::uintptr_t findFunction(const xm::unreal::Reader& ue, std::uintptr_t structure, const std::string& name)
{
    if (const std::uintptr_t function = ue.findFunction(structure, name))
        return function;
    std::string spaced = name;
    std::ranges::replace(spaced, '_', ' ');
    return spaced != name ? ue.findFunction(structure, spaced) : 0;
}

namespace {

// The whole word as a number ("0x" allowed in base 0 and 16), else an exception: "5x", or "1.5" for an integer, is
// refused instead of read as 5 or 1.
template <class T>
T whole(std::string_view text, int base = 10)
{
    T value{};
    if constexpr (std::is_integral_v<T>) {
        const bool negative = std::is_signed_v<T> && text.starts_with('-');
        std::string_view digits = negative ? text.substr(1) : text;
        if ((base == 0 || base == 16) && (digits.starts_with("0x") || digits.starts_with("0X"))) {
            digits.remove_prefix(2);
            base = 16;
        }
        const auto [end, failed] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base == 0 ? 10 : base);
        if (failed != std::errc{} || end != digits.data() + digits.size() || digits.empty())
            throw std::invalid_argument("not a number");
        if constexpr (std::is_signed_v<T>)
            if (negative)
                value = -value;
    } else {
        const auto [end, failed] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (failed != std::errc{} || end != text.data() + text.size() || text.empty())
            throw std::invalid_argument("not a number");
    }
    return value;
}

// A float's or a double's text; a whole number in hex too, as a script gives its large ones.
double real(std::string_view text)
{
    return text.starts_with("0x") ? static_cast<double>(whole<std::uint64_t>(text, 0)) : whole<double>(text);
}

} // namespace

std::optional<std::pair<std::int32_t, std::int32_t>> keyedTextParts(const xm::unreal::Reader& ue, std::uintptr_t structure)
{
    std::int32_t space = -1, key = -1;
    for (const auto& part : structure ? ue.fields(structure) : std::vector<xm::unreal::Field>{})
        if (part.type == "StrProperty" && (part.name == "Namespace" || part.name == "Key"))
            (part.name == "Key" ? key : space) = part.offset;
    return space >= 0 && key >= 0 ? std::optional(std::pair{space, key}) : std::nullopt;
}

std::optional<std::vector<std::uint8_t>> findKeyedText(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library,
                                                       std::uintptr_t find, std::int32_t outAt, const std::string& space,
                                                       const std::string& key, bool* unasked)
{
    // shortcut: keys passed as ASCII text arguments; a key in another script is not read (none seen in a game yet).
    const auto ascii = [](const std::string& s) { return std::ranges::all_of(s, [](char c) { return c > 0x20 && c < 0x7F; }); };
    if (!library || !find || outAt < 0 || key.empty() || !ascii(space) || !ascii(key))
        return std::nullopt;
    std::vector<std::uint8_t> params;
    if (!fillParams(ue, read, find, {"text:" + space, "text:" + key}, params).empty())
        return std::nullopt;
    if (const std::string failed = call(library, find, params.data()); !failed.empty()) {
        if (unasked)
            *unasked = notTaken(failed);
        return std::nullopt;
    }
    // Only a text found: a key the game lacks leaves OutText without text data, which Conv_TextToString reads at 0.
    const auto answer = ue.returnField(find);
    const bool found = answer && answer->offset >= 0 && static_cast<std::size_t>(answer->offset) < params.size() &&
                       params[static_cast<std::size_t>(answer->offset)] != 0;
    std::uintptr_t textData = 0;
    if (static_cast<std::size_t>(outAt) + 8 <= params.size())
        std::memcpy(&textData, params.data() + outAt, 8);
    return found && textData ? std::optional(std::move(params)) : std::nullopt;
}

namespace {

// A name's index in the game's name table, 0 if it has none: a gameplay tag is its name. Looked up once (the whole
// table is read), then kept, a miss too.
std::uint32_t nameIndex(const xm::unreal::Reader& ue, const std::string& text)
{
    static std::mutex lock;
    static std::unordered_map<std::string, std::uint32_t> known;
    const std::lock_guard guard(lock);
    if (const auto found = known.find(text); found != known.end())
        return found->second;
    // An FName ignores case (the engine keeps the first spelling it met): the exact one, else one differing in case only.
    std::uint32_t index = 0, folded = 0;
    const auto same = [](const std::string& a, const std::string& b) {
        const auto lower = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
        return std::ranges::equal(a, b, [&](char x, char y) { return lower(x) == lower(y); });
    };
    ue.forEachName([&](std::uint32_t at, const std::string& name) {
        if (name == text) {
            index = at;
            return false;
        }
        if (!folded && name.size() == text.size() && same(name, text))
            folded = at;
        return true;
    });
    if (index || folded) // a name not there yet may come with a later load: asked again then
        known.emplace(text, index ? index : folded);
    return index ? index : folded;
}

} // namespace

std::string fillParams(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t function,
                       const std::vector<std::string>& args, std::vector<std::uint8_t>& buffer)
{
    const auto parameters = ue.fields(function);
    std::size_t size = 16;
    for (const auto& p : parameters) {
        // A field read wrongly would size the block absurdly (or wrap around): refuse the call instead.
        if (p.offset < 0 || p.size < 0 || static_cast<std::int64_t>(p.offset) + p.size > (1 << 20))
            return std::format("error: unreadable parameters ({} at {}, {} bytes)", p.name, p.offset, p.size);
        size = std::max(size, static_cast<std::size_t>(p.offset + p.size));
    }
    buffer.assign(size + 16, 0);

    std::size_t next = 0;
    std::vector<std::pair<int, std::u16string>> texts; // FString parameters: their offset, their characters
    std::vector<std::pair<int, std::vector<std::uint64_t>>> tagLists; // gameplay tag containers: their offset, their names
    for (const auto& p : parameters) {
        if (!(p.flags & xm::unreal::kParm) || p.flags & xm::unreal::kReturnParm || next >= args.size())
            continue;
        const std::string& arg = args[next++];
        std::uint8_t* at = buffer.data() + p.offset;
        try {
            if (arg == "-") {
                continue;
            } else if (arg.starts_with("copy:")) {
                // The parameter's bytes taken from game memory, such as an FText field or a gameplay tag.
                if (!read(whole<std::uint64_t>(std::string_view(arg).substr(5), 16), at, static_cast<std::size_t>(p.size)))
                    return "error: cannot read " + arg.substr(5);
            } else if (arg.starts_with("hex:")) {
                const std::string hex = arg.substr(4);
                if (hex.size() % 2 || hex.size() / 2 > static_cast<std::size_t>(p.size))
                    return std::format("error: parameter {} takes at most {} bytes", p.name, p.size);
                for (std::size_t i = 0; i < hex.size() / 2; ++i)
                    at[i] = static_cast<std::uint8_t>(whole<unsigned>(std::string_view(hex).substr(2 * i, 2), 16));
            } else if (arg.starts_with("text:") && p.type == "StrProperty") {
                const std::string text = xm::replaced(arg.substr(5), "%20", " "); // a word of a manifest holds no space
                if (std::ranges::any_of(text, [](char c) { return static_cast<unsigned char>(c) > 0x7F; }))
                    return std::format("error: parameter {}: text: takes ASCII only", p.name);
                texts.emplace_back(p.offset, std::u16string(text.begin(), text.end()) + u'\0');
            } else if (arg.starts_with("name:") && p.type == "NameProperty") {
                // An FName the engine knows already: a property's or a row's name. The engine keeps a trailing _<n>
                // (no leading 0) apart, as the number n + 1 after the index: "Target_1" is "Target", 2.
                std::string text = arg.substr(5);
                std::uint32_t index = nameIndex(ue, text), number = 0;
                const std::size_t under = text.rfind('_');
                if (!index && under != std::string::npos && under + 1 < text.size() && text[under + 1] != '0' &&
                    text.find_first_not_of("0123456789", under + 1) == std::string::npos) {
                    number = whole<std::uint32_t>(std::string_view(text).substr(under + 1), 10) + 1;
                    index = nameIndex(ue, text.substr(0, under));
                }
                if (!index)
                    return "error: no name " + text;
                std::memcpy(at, &index, 4);
                std::memcpy(at + 4, &number, 4);
            } else if (arg.starts_with("tags:") && p.type == "StructProperty") {
                // A gameplay tag container: its tags (FNames, 8 bytes: index, number), then its parent tags, left
                // empty, which a loose tag's add or removal does not read.
                constexpr std::int32_t kContainerSize = 32;
                if (p.size != kContainerSize)
                    return std::format("error: parameter {} is no gameplay tag container ({} bytes)", p.name, p.size);
                std::vector<std::uint64_t> names;
                for (std::size_t start = 5; start <= arg.size();) {
                    const std::size_t end = std::min(arg.find(',', start), arg.size());
                    const std::string tag = arg.substr(start, end - start);
                    const std::uint32_t index = nameIndex(ue, tag);
                    if (!index)
                        return "error: no gameplay tag " + tag;
                    names.push_back(index);
                    start = end + 1;
                }
                tagLists.emplace_back(p.offset, std::move(names));
            } else if (p.type == "FloatProperty") {
                const auto value = static_cast<float>(real(arg));
                std::memcpy(at, &value, 4);
            } else if (p.type == "DoubleProperty") {
                const double value = real(arg);
                std::memcpy(at, &value, 8);
            } else if (p.type == "BoolProperty") {
                *at = arg == "true" || arg == "1";
            } else if (p.type.ends_with("ObjectProperty") || p.type == "ClassProperty") {
                const std::uint64_t value = arg.starts_with("class:") ? ue.findClass(arg.substr(6)) : whole<std::uint64_t>(arg, 16);
                if (arg.starts_with("class:") && !value)
                    return "error: no class " + arg.substr(6);
                std::memcpy(at, &value, 8);
            } else if (p.type == "UInt64Property") { // above INT64_MAX too
                const std::uint64_t value = whole<std::uint64_t>(arg, 0);
                std::memcpy(at, &value, 8);
            } else if (integerProperty(p.type)) {
                const std::int64_t value = whole<std::int64_t>(arg, 0);
                std::memcpy(at, &value, static_cast<std::size_t>(std::clamp(p.size, 1, 8)));
            } else {
                return std::format("error: parameter {} is a {}: give hex:<bytes>, copy:<address>, {}or - to leave it zero", p.name, p.type,
                                   p.type == "StrProperty" ? "text:<ASCII>, " : p.type == "NameProperty" ? "name:<text>, " : "");
            }
        } catch (const std::exception&) {
            return std::format("error: {} is not a value for parameter {} ({})", arg, p.name, p.type);
        }
    }
    // The characters after the block, which the call reads without owning: an FString is {data, count, capacity}.
    // shortcut: a function assigning to its string parameter would free this memory through the game's allocator;
    // allocate with the game's FMemory if a manifest ever needs such a function.
    const std::size_t end = buffer.size();
    std::size_t needed = 0;
    for (const auto& [offset, text] : texts)
        needed += text.size() * sizeof(char16_t);
    for (const auto& [offset, names] : tagLists)
        needed += names.size() * 8 + 8; // 8: room to align them
    buffer.resize(end + needed + 2);
    // A TArray's header at `offset` (an FString is one too): its elements at `from`, as many as it has room for.
    const auto putHeader = [&buffer](auto offset, std::size_t from, std::size_t size) {
        const auto count = static_cast<std::int32_t>(size);
        const struct {
            std::uint64_t data;
            std::int32_t count, capacity;
        } header{reinterpret_cast<std::uintptr_t>(buffer.data() + from), count, count};
        static_assert(sizeof(header) == 16);
        std::memcpy(buffer.data() + offset, &header, sizeof(header));
    };
    std::size_t at = (end + 1) & ~std::size_t{1};
    for (const auto& [offset, text] : texts) {
        std::memcpy(buffer.data() + at, text.data(), text.size() * sizeof(char16_t));
        putHeader(offset, at, text.size());
        at += text.size() * sizeof(char16_t);
    }
    // The tag containers' arrays the same way.
    at = (at + 7) & ~std::size_t{7};
    for (const auto& [offset, names] : tagLists) {
        std::memcpy(buffer.data() + at, names.data(), names.size() * 8);
        putHeader(offset, at, names.size());
        at += names.size() * 8;
    }
    return {};
}

bool keep(const xm::unreal::Reader& ue, std::uintptr_t object)
{
    const std::uintptr_t flags = ue.flagsOf(object);
    // EInternalObjectFlags::RootSet, in one step: the collector's threads change the same flags meanwhile (in-process,
    // the address is ours to write).
    if (flags)
        InterlockedOr(reinterpret_cast<volatile LONG*>(flags), 1 << 30);
    return flags != 0;
}

bool worldSettled(const xm::unreal::Reader& ue)
{
    constexpr auto kSettled = std::chrono::seconds(5); // the same world this long: no travel under way
    static std::mutex lock; // guards both
    static std::uintptr_t world = 0;
    static std::chrono::steady_clock::time_point since;
    const std::uintptr_t now = ue.viewportWorld();
    const std::lock_guard guard(lock);
    if (now != world) {
        world = now;
        since = std::chrono::steady_clock::now();
    }
    return world && std::chrono::steady_clock::now() - since >= kSettled;
}

std::vector<std::int32_t> askSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library, std::span<const void* const> softs, bool isClass)
{
    const std::uintptr_t load = library ? ue.findFunction(ue.classOf(library), isClass ? "LoadAssetClass" : "LoadAsset") : 0;
    const std::uintptr_t world = ue.viewportWorld();
    if (!load || !world)
        return {};
    // A load's latent action says whose it is (the world's), its id (one of its own), and what to call once done: that
    // object's function of that name, given the link. Every object has ExecuteUbergraph, empty on a world: it only tells.
    const std::uintptr_t told = ue.findFunction(ue.classOf(world), "ExecuteUbergraph");
    std::uint64_t toldName = 0;
    if (!told || !read(told + kObjectName, &toldName, sizeof(toldName)))
        return {};
    g_loadDone = told;
    std::int32_t targetAt = -1, idAt = -1, linkAt = -1, functionAt = -1;
    const std::pair<std::string_view, std::int32_t&> parts[] = {
        {"CallbackTarget", targetAt}, {"UUID", idAt}, {"Linkage", linkAt}, {"ExecutionFunction", functionAt}};
    for (const auto& p : ue.fields(load))
        if (p.type == "StructProperty" && p.structure)
            for (const auto& field : ue.fields(p.structure))
                for (const auto& [name, at] : parts)
                    if (field.name == name)
                        at = p.offset + field.offset;
    if (std::ranges::any_of(parts, [](const auto& part) { return part.second < 0; }))
        return {};
    static std::atomic<std::int32_t> lastId{kFirstLoad};
    std::vector<std::int32_t> ids;
    std::vector<std::vector<std::uint8_t>> blocks(softs.size());
    std::vector<void*> params;
    for (std::size_t i = 0; i < softs.size(); ++i) {
        if (!fillParams(ue, read, load, {std::format("{:X}", world), std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(softs[i]))}, blocks[i]).empty())
            return {};
        const std::int32_t id = ++lastId;
        std::memcpy(blocks[i].data() + targetAt, &world, 8);
        std::memcpy(blocks[i].data() + idAt, &id, 4);
        std::memcpy(blocks[i].data() + linkAt, &id, 4);
        std::memcpy(blocks[i].data() + functionAt, &toldName, sizeof(toldName));
        ids.push_back(id);
        params.push_back(blocks[i].data());
    }
    return callEach(library, load, params).empty() ? ids : std::vector<std::int32_t>{};
}

std::vector<std::uintptr_t> loadedSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library,
                                       std::span<const void* const> softs, bool isClass)
{
    std::vector<std::uintptr_t> objects(softs.size(), 0);
    const std::uintptr_t resolve =
        library ? ue.findFunction(ue.classOf(library), isClass ? "Conv_SoftClassReferenceToClass" : "Conv_SoftObjectReferenceToObject") : 0;
    const auto answer = ue.returnField(resolve);
    if (!answer || answer->size != 8)
        return objects;
    const std::int32_t returnAt = answer->offset;
    std::vector<std::vector<std::string>> asked;
    for (const void* soft : softs)
        asked.push_back({std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(soft))});
    std::vector<std::vector<std::uint8_t>> blocks;
    if (callForEach(ue, read, library, resolve, asked, blocks).empty())
        for (std::size_t i = 0; i < softs.size(); ++i)
            std::memcpy(&objects[i], blocks[i].data() + returnAt, 8);
    return objects;
}

// Whether the game is paused (its world's settings say by whom): the engine then tells no load done. False if not found.
static bool paused(const xm::unreal::Reader& ue, const xm::unreal::Read& read)
{
    std::uintptr_t at = ue.viewportWorld();
    for (const char* field : {"PersistentLevel", "WorldSettings", "PauserPlayerState"}) {
        const std::int32_t offset = at ? ue.offsetOf(ue.classOf(at), field) : -1;
        std::uintptr_t next = 0;
        if (offset < 0 || !read(at + static_cast<std::uintptr_t>(offset), &next, sizeof(next)))
            return false;
        at = next;
    }
    return at != 0;
}

std::uintptr_t loadSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library, const void* soft, bool isClass)
{
    constexpr DWORD kLookEveryMs = 20;
    constexpr std::chrono::seconds kPausedPatience{1}; // one there already, the engine telling nothing while the game is paused
    const std::span<const void* const> one(&soft, 1);
    const bool already = loadedSoft(ue, read, library, one, isClass)[0] != 0;
    const std::vector<std::int32_t> ids = askSoft(ue, read, library, one, isClass);
    if (ids.empty())
        return 0;
    const auto done = [&] {
        const std::lock_guard guard(g_loadLock);
        return g_loadsDone.erase(ids[0]) != 0;
    };
    // Waited for until the engine says it done: the reference points at an object before all it needs is loaded, and a
    // creature made of one then crashed the game (2026-12-16). Not told in time, it is taken as it is only in a paused game.
    for (const auto asked = std::chrono::steady_clock::now(); !done(); Sleep(kLookEveryMs)) {
        const auto waited = std::chrono::steady_clock::now() - asked;
        if (waited >= (already ? kPausedPatience : kLoadPatience) && paused(ue, read))
            break;
        if (waited >= kLoadPatience)
            return 0;
    }
    return loadedSoft(ue, read, library, one, isClass)[0];
}

} // namespace calls
