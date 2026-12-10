#include "unreal/calls.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <utility>
#include <atomic>
#include <chrono>
#include <cmath>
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

// addAfter's one function: its parameters' offsets and the delta, set before the function that makes them seen. The
// rest is written by the thread making the calls (the game's), read by any.
std::int32_t g_addSeconds = 0, g_addIn = 0, g_addOut = 0;
const float* g_addDelta = nullptr;
std::atomic<std::uintptr_t> g_addFunction{0};
std::atomic<std::uint64_t> g_addCalls{0};
std::atomic<float> g_addLast{0}, g_addLastIn{0}, g_addLastSeconds{0}, g_addRate{0};
std::atomic<bool> g_adding{true};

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
        // Behind it, when it looks like a pointer into user space.
        std::uintptr_t inner[kTraceWords] = {};
        if (words[i] < 0x10000 || words[i] > 0x7FFFFFFFFFFF || (words[i] & 7) || !readWords(reinterpret_cast<const void*>(words[i]), inner))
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
            word = word ? *reinterpret_cast<const std::uintptr_t*>(word + static_cast<std::uintptr_t>(at.inner)) : 0;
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
        if (!pending->each)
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
    t_running = true;
    if (!pending->gone)
        pending->exception = runGuarded(pending);
    t_running = false;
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
    g_original(object, function, params);
    if (params && reinterpret_cast<std::uintptr_t>(function) == g_addFunction.load(std::memory_order_acquire)) {
        const float in = *reinterpret_cast<const float*>(static_cast<std::uint8_t*>(params) + g_addIn);
        float& out = *reinterpret_cast<float*>(static_cast<std::uint8_t*>(params) + g_addOut);
        const float seconds = *reinterpret_cast<const float*>(static_cast<std::uint8_t*>(params) + g_addSeconds);
        g_addCalls.fetch_add(1, std::memory_order_relaxed);
        g_addLastIn.store(in, std::memory_order_relaxed);
        g_addLastSeconds.store(seconds, std::memory_order_relaxed);
        if (g_adding.load(std::memory_order_relaxed)) {
            const float rate = g_addRate.load(std::memory_order_relaxed);
            const float part = rate > 0 ? std::clamp(rate * seconds, 0.0f, 1.0f) : 1.0f;
            out += part * std::atomic_ref(*const_cast<float*>(g_addDelta)).load(std::memory_order_relaxed);
        }
        g_addLast.store(out, std::memory_order_relaxed);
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

// Suspends every other thread; false (all resumed) if one is executing the bytes about to be replaced.
bool suspendOthers(std::uintptr_t begin, std::size_t size, HANDLE* threads, int& count, int capacity)
{
    count = 0;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof(entry)};
    bool safe = true;
    for (BOOL more = Thread32First(snapshot, &entry); more && count < capacity; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId())
            continue;
        const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);
        if (!thread)
            continue;
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
            CloseHandle(thread);
            continue;
        }
        threads[count++] = thread;
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(thread, &context) && context.Rip >= begin && context.Rip < begin + size)
            safe = false;
    }
    CloseHandle(snapshot);
    return safe;
}

void resumeAll(HANDLE* threads, int count)
{
    for (int i = 0; i < count; ++i) {
        ResumeThread(threads[i]);
        CloseHandle(threads[i]);
    }
}

// Memory within reach of a 5-byte relative jump from `from` (±2 GB), or null.
std::uint8_t* allocateNear(std::uintptr_t from, std::size_t size)
{
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const std::uintptr_t step = system.dwAllocationGranularity, reach = 0x7FF00000;
    const std::uintptr_t start = from & ~(step - 1);
    for (std::uintptr_t distance = step; distance < reach; distance += step)
        for (const std::uintptr_t at : {start + distance, start > distance ? start - distance : 0})
            if (at)
                if (void* memory = VirtualAlloc(reinterpret_cast<void*>(at), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                    return static_cast<std::uint8_t*>(memory);
    return nullptr;
}

// Where no memory is free within 2 GB (an open-world game reserves the space around its 380 MB executable): padding between
// the game's own functions, a run of int3 (0xCC) nothing runs, within reach. The relay takes the middle of a run of 32,
// away from the code on either side. 0 if none.
std::uint8_t* findCave(std::uintptr_t from, std::size_t size)
{
    constexpr std::size_t kRun = 32;
    constexpr std::uintptr_t kReach = 0x7FF00000;
    const std::uintptr_t low = from > kReach ? from - kReach : 0, high = from + kReach;
    MEMORY_BASIC_INFORMATION info{};
    std::vector<std::uint8_t> bytes;
    for (std::uintptr_t at = low; at < high && VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info));
         at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
        const DWORD protect = info.Protect & 0xFF;
        if (info.State != MEM_COMMIT || info.Type != MEM_IMAGE || protect != PAGE_EXECUTE_READ)
            continue; // code only: a writable section's run of 0xCC may be data
        const auto base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        bytes.resize(info.RegionSize);
        SIZE_T done = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), info.BaseAddress, bytes.data(), bytes.size(), &done))
            continue;
        std::size_t run = 0;
        for (std::size_t i = 0; i < done; ++i) {
            run = bytes[i] == 0xCC ? run + 1 : 0;
            const std::uintptr_t start = base + i + 1 - run + (kRun - size) / 2;
            if (run == kRun && start + size <= high && start >= low)
                return reinterpret_cast<std::uint8_t*>(start);
        }
    }
    return nullptr;
}

// Writes code bytes where the page may be read-only (a cave in the game's code).
bool writeCode(std::uint8_t* at, const void* data, std::size_t size)
{
    DWORD protection = 0;
    if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &protection))
        return false;
    std::memcpy(at, data, size);
    VirtualProtect(at, size, protection, &protection);
    FlushInstructionCache(GetCurrentProcess(), at, size);
    return true;
}

constexpr std::uint8_t kJumpAbsolute[6] = {0xFF, 0x25, 0, 0, 0, 0};             // jmp [rip+0], address follows
constexpr std::uint8_t kCallAbsolute[8] = {0xFF, 0x15, 2, 0, 0, 0, 0xEB, 8}; // call [rip+2]; jmp over the address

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

// Writes into `trampoline` the whole instructions covering the first `patchSize` bytes of the function at `target`
// (its bytes in `code`), then a jump back; `length` receives how many bytes they take. A relative call or jmp (E8/E9
// rel32, as in Unreal 5.5's ProcessEvent thunk) is rewritten absolute; any other instruction that depends on its
// address is refused. "" on success, else what failed.
std::string buildTrampoline(const std::uint8_t* code, std::size_t size, std::uintptr_t target, std::size_t patchSize,
                            std::uint8_t* trampoline, std::size_t& length)
{
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    std::size_t written = 0;
    bool endsWithJump = false;
    length = 0;
    while (length < patchSize) {
        ZydisDecodedInstruction instruction{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, code + length, size - length, &instruction)))
            return std::format("error: cannot decode 0x{:X}", target + length);
        const std::uint8_t opcode = code[length];
        if (instruction.attributes & ZYDIS_ATTRIB_IS_RELATIVE) {
            if ((opcode != 0xE8 && opcode != 0xE9) || instruction.length != 5)
                return std::format("error: relative instruction at 0x{:X} in the first bytes, not handled", target + length);
            std::int32_t relative = 0;
            std::memcpy(&relative, code + length + 1, 4);
            const std::uintptr_t destination = target + length + 5 + relative;
            if (opcode == 0xE8) {
                std::memcpy(trampoline + written, kCallAbsolute, 8);
                std::memcpy(trampoline + written + 8, &destination, 8);
                written += 16;
            } else {
                std::memcpy(trampoline + written, kJumpAbsolute, 6);
                std::memcpy(trampoline + written + 6, &destination, 8);
                written += 14;
                endsWithJump = true;
            }
        } else {
            std::memcpy(trampoline + written, code + length, instruction.length);
            written += instruction.length;
        }
        length += instruction.length;
        if (endsWithJump && length < patchSize)
            return "error: function too short to detour";
    }
    if (!endsWithJump) {
        const std::uintptr_t back = target + length;
        std::memcpy(trampoline + written, kJumpAbsolute, 6);
        std::memcpy(trampoline + written + 6, &back, 8);
    }
    return {};
}

// Writes `patch` over the first `length` bytes at `target`, all other threads suspended, once none of them is running
// those bytes. False if one kept running them.
bool writePatch(std::uintptr_t target, const std::uint8_t* patch, std::size_t length)
{
    HANDLE threads[1024];
    int count = 0;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (suspendOthers(target, length, threads, count, 1024)) {
            DWORD protection = 0;
            VirtualProtect(reinterpret_cast<void*>(target), length, PAGE_EXECUTE_READWRITE, &protection);
            std::memcpy(reinterpret_cast<void*>(target), patch, length);
            VirtualProtect(reinterpret_cast<void*>(target), length, protection, &protection);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), length);
            resumeAll(threads, count);
            return true;
        }
        resumeAll(threads, count);
        Sleep(1);
    }
    return false;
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

} // namespace

bool retryable(const std::string& error)
{
    return error == kBusy;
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
    constexpr std::size_t kPatch = 5;
    std::uint8_t* relay = allocateNear(target, 16);
    const bool inCave = !relay;
    if (inCave)
        relay = findCave(target, 16);
    if (!relay)
        return "error: no memory within 2 GB of ProcessEvent, and no padding in the game's code to use";
    // Given back on failure: freed, or the cave filled again with int3.
    const auto release = [&] {
        if (!inCave) {
            VirtualFree(relay, 0, MEM_RELEASE);
            return;
        }
        std::uint8_t padding[14];
        std::memset(padding, 0xCC, sizeof(padding));
        writeCode(relay, padding, sizeof(padding));
    };
    auto* trampoline = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline) {
        release();
        return "error: VirtualAlloc";
    }
    std::size_t length = 0;
    if (std::string failed = buildTrampoline(code, sizeof(code), target, kPatch, trampoline, length); !failed.empty()) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        release();
        return failed;
    }

    const auto to = reinterpret_cast<std::uintptr_t>(&detour);
    std::uint8_t jump[14];
    std::memcpy(jump, kJumpAbsolute, 6);
    std::memcpy(jump + 6, &to, 8);
    if (!writeCode(relay, jump, sizeof(jump))) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        release();
        return "error: cannot write the relay";
    }
    std::uint8_t patch[64];
    std::memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE9;
    const auto toRelay = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(relay) - static_cast<std::intptr_t>(target + 5));
    std::memcpy(patch + 1, &toRelay, 4);

    g_gameThread = mainThread();
    g_original = reinterpret_cast<ProcessEvent>(trampoline);
    if (writePatch(target, patch, length))
        return std::format("ok, ProcessEvent 0x{:X} detoured ({} bytes moved), game thread {}", target, length, g_gameThread);
    g_original = nullptr;
    VirtualFree(trampoline, 0, MEM_RELEASE);
    release();
    return kBusy;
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
static void warnStillRunning(std::uintptr_t function, int ms)
{
    if (!g_warn)
        return;
    const xm::unreal::Reader* reader = g_reader.load();
    g_warn(std::format("a call of {} asked {} s ago has not come back from the game thread",
                       reader ? reader->nameOf(function) : std::format("0x{:X}", function), ms / 1000));
}

void setWarn(std::function<void(const std::string&)> warn)
{
    g_warn = std::move(warn);
}

std::string call(std::uintptr_t object, std::uintptr_t function, void* params)
{
    return callEach(object, function, std::span<void* const>(&params, 1));
}

std::string callEach(std::uintptr_t object, std::uintptr_t function, std::span<void* const> params)
{
    if (params.empty()) // nothing to call (every row of a table skipped): a call without parameters would crash
        return {};
    if (!g_original)
        return "error: ProcessEvent not detoured";
    Pending pending{reinterpret_cast<void*>(object), reinterpret_cast<void*>(function), params[0]};
    if (params.size() > 1)
        pending.each = params.data(), pending.count = params.size();
    enqueue(pending);
    if (!waitDone(pending, kTakeWaitMs)) {
        if (takeBack(pending))
            return "error: the game thread did not run the call within 3 s (game paused or loading?)";
        // Running: waited out, said in the log while it does not come back (the game stuck in it).
        for (int waited = kTakeWaitMs + kStillRunningMs; !waitDone(pending, kStillRunningMs); waited += kStillRunningMs)
            warnStillRunning(function, waited);
    }
    if (pending.gone)
        return std::format("error: object 0x{:X} is gone (unloaded or collected): not called", object);
    return pending.exception ? std::format("error: exception 0x{:08X} in the call", pending.exception) : "";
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
float addedLastIn() { return g_addLastIn.load(std::memory_order_relaxed); }
float addedLastSeconds() { return g_addLastSeconds.load(std::memory_order_relaxed); }
void setAdding(bool on) { g_adding.store(on, std::memory_order_relaxed); }
void setFollow(float rate) { g_addRate.store(rate, std::memory_order_relaxed); }

void addAfter(std::uintptr_t function, std::int32_t seconds, std::int32_t in, std::int32_t out, const float* delta)
{
    g_addFunction.store(0, std::memory_order_release); // the detour stops using the old ones before they change
    g_addSeconds = seconds;
    g_addIn = in;
    g_addOut = out;
    g_addDelta = delta;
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

bool patchCode(std::uintptr_t at, const std::uint8_t* bytes, std::size_t size)
{
    return at && executable(at) && writePatch(at, bytes, size);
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
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec != std::errc{})
            return "an int function answers a whole number";
        std::memcpy(&value, &number, 4);
    } else if (type == "FloatProperty") {
        float number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec != std::errc{})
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
                                                       const std::string& key)
{
    // shortcut: keys passed as ASCII text arguments; a key in another script is not read (none seen in a game yet).
    const auto ascii = [](const std::string& s) { return std::ranges::all_of(s, [](char c) { return c > 0x20 && c < 0x7F; }); };
    if (!library || !find || outAt < 0 || key.empty() || !ascii(space) || !ascii(key))
        return std::nullopt;
    std::vector<std::uint8_t> params;
    if (!fillParams(ue, read, find, {"text:" + space, "text:" + key}, params).empty() || !call(library, find, params.data()).empty())
        return std::nullopt;
    // Only a text found: a key the game lacks leaves OutText without text data, which Conv_TextToString reads at 0.
    bool found = false;
    for (const auto& p : ue.fields(find))
        if ((p.flags & xm::unreal::kReturnParm) && p.offset >= 0 && static_cast<std::size_t>(p.offset) < params.size())
            found = params[static_cast<std::size_t>(p.offset)] != 0;
    std::uintptr_t textData = 0;
    if (static_cast<std::size_t>(outAt) + 8 <= params.size())
        std::memcpy(&textData, params.data() + outAt, 8);
    return found && textData ? std::optional(std::move(params)) : std::nullopt;
}

namespace {

// A name's index in the game's name table, 0 if it has none: a gameplay tag is its name. Looked up once (the whole
// table is read), then kept.
std::uint32_t nameIndex(const xm::unreal::Reader& ue, const std::string& text)
{
    static std::mutex lock;
    static std::unordered_map<std::string, std::uint32_t> known;
    const std::lock_guard guard(lock);
    if (const auto found = known.find(text); found != known.end())
        return found->second;
    std::uint32_t index = 0;
    ue.forEachName([&](std::uint32_t at, const std::string& name) {
        if (name != text)
            return true;
        index = at;
        return false;
    });
    if (index)
        known.emplace(text, index);
    return index;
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
                std::u16string text;
                for (const char c : std::string_view(arg).substr(5)) {
                    if (static_cast<unsigned char>(c) > 0x7F)
                        return std::format("error: parameter {}: text: takes ASCII only", p.name);
                    text += static_cast<char16_t>(c);
                }
                texts.emplace_back(p.offset, text + u'\0');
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
                const float value = whole<float>(arg);
                std::memcpy(at, &value, 4);
            } else if (p.type == "DoubleProperty") {
                const double value = whole<double>(arg);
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
                                   p.type == "StrProperty" ? "text:<ASCII>, " : "");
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
    std::size_t at = (end + 1) & ~std::size_t{1};
    for (const auto& [offset, text] : texts) {
        std::memcpy(buffer.data() + at, text.data(), text.size() * sizeof(char16_t));
        const std::int32_t count = static_cast<std::int32_t>(text.size());
        const struct {
            std::uint64_t data;
            std::int32_t count, capacity;
        } header{reinterpret_cast<std::uintptr_t>(buffer.data() + at), count, count};
        static_assert(sizeof(header) == 16);
        std::memcpy(buffer.data() + offset, &header, sizeof(header));
        at += text.size() * sizeof(char16_t);
    }
    // The tag containers' arrays the same way, a TArray being {data, count, capacity} too.
    at = (at + 7) & ~std::size_t{7};
    for (const auto& [offset, names] : tagLists) {
        std::memcpy(buffer.data() + at, names.data(), names.size() * 8);
        const std::int32_t count = static_cast<std::int32_t>(names.size());
        const struct {
            std::uint64_t data;
            std::int32_t count, capacity;
        } header{reinterpret_cast<std::uintptr_t>(buffer.data() + at), count, count};
        std::memcpy(buffer.data() + offset, &header, sizeof(header));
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

} // namespace calls
