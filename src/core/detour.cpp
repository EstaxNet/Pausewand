// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/detour.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

namespace xm::detour {

// Suspends every other thread; false if one is executing the bytes about to be replaced, or if they could not be listed.
// Those suspended are in `threads` either way: resumeAll.
bool suspendOthers(std::uintptr_t begin, std::size_t size, Thread* threads, int& count, int capacity)
{
    count = 0;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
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

void resumeAll(Thread* threads, int count)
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
// those bytes. Busy: one kept running them, a later try may pass; Refused: Windows keeps them read-only, none will.
Patched writePatch(std::uintptr_t target, const std::uint8_t* patch, std::size_t length)
{
    static std::mutex writing; // one thread at a time: two would suspend each other, and the game with them, for good
    const std::lock_guard lock(writing);
    HANDLE threads[1024];
    int count = 0;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (suspendOthers(target, length, threads, count, 1024)) {
            const bool written = writeCode(reinterpret_cast<std::uint8_t*>(target), patch, length);
            resumeAll(threads, count);
            return written ? Patched::Written : Patched::Refused;
        }
        resumeAll(threads, count);
        Sleep(1);
    }
    return Patched::Busy;
}

namespace {

// The relay `callBefore` and `answerFor` run in place of the function's start: every register an argument may come in saved
// (rcx, rdx, r8, r9, xmm0 to xmm5, and rax, r10, r11 that a stub may carry), ours called with the stack aligned and its
// shadow space, all put back, then the function's moved instructions (the trampoline). Little-endian x64 machine code.
constexpr std::uint8_t kSave[] = {
    0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, // push rax, rcx, rdx, r8, r9, r10, r11
    0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,                       // sub rsp, 0x80 (shadow space and six xmm)
    0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20,                             // movdqu [rsp+0x20], xmm0
    0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30,                             // movdqu [rsp+0x30], xmm1
    0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40,                             // movdqu [rsp+0x40], xmm2
    0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50,                             // movdqu [rsp+0x50], xmm3
    0xF3, 0x0F, 0x7F, 0x64, 0x24, 0x60,                             // movdqu [rsp+0x60], xmm4
    0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x70,                             // movdqu [rsp+0x70], xmm5
    0x48, 0xB8,                                                     // mov rax, <ours> (8 bytes follow)
};
constexpr std::uint8_t kCall[] = {0xFF, 0xD0};                      // call rax
constexpr std::uint8_t kRestore[] = {
    0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20,                             // movdqu xmm0, [rsp+0x20]
    0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30,                             // movdqu xmm1, [rsp+0x30]
    0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40,                             // movdqu xmm2, [rsp+0x40]
    0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50,                             // movdqu xmm3, [rsp+0x50]
    0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x60,                             // movdqu xmm4, [rsp+0x60]
    0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x70,                             // movdqu xmm5, [rsp+0x70]
    0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00,                       // add rsp, 0x80
    0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, // pop r11, r10, r9, r8, rdx, rcx, rax
};
// answerFor's, between the call and the rest: an answer of true returns 1 at once, the seven registers and the room
// dropped (0xB8).
constexpr std::uint8_t kAnswered[] = {
    0x84, 0xC0,                               // test al, al
    0x74, 0x0D,                               // jz +13 (past the ret)
    0x48, 0x81, 0xC4, 0xB8, 0x00, 0x00, 0x00, // add rsp, 0xB8
    0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax, 1
    0xC3,                                     // ret
};
static_assert(7 * 8 + 0x80 == 0xB8);
// Entered by a call, rsp is 8 past a 16-byte boundary; seven pushes (56) make it 0 again, and 0x80 keeps it so.
static_assert((8 + 7 * 8 + 0x80) % 16 == 0);

constexpr std::size_t kCodeRead = kPatchMost; // the function's first bytes read to move whole instructions
constexpr std::size_t kStubMemory = 512;   // the stub, then the trampoline
constexpr std::size_t kTrampolineAt = 256; // where the trampoline starts in it

// The function at `target` detoured through a stub of ours that `writeStub` writes (given the stub's memory and the
// trampoline running the function's moved first bytes): its start a jump to a relay near it, which jumps to the stub.
// "" on success, else what failed.
std::string detourThrough(std::uintptr_t target, const std::function<void(std::uint8_t* stub, std::uintptr_t trampoline)>& writeStub)
{
    std::uint8_t code[kCodeRead] = {};
    SIZE_T done = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(target), code, sizeof(code), &done) || done != sizeof(code))
        return std::format("error: cannot read the code at 0x{:X}", target);
    const Relay relay = relayNear(target);
    if (!relay.at)
        return "error: no memory within 2 GB of the function, and no padding in the game's code to use";
    auto* stub = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kStubMemory, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stub) {
        releaseRelay(relay);
        return "error: VirtualAlloc";
    }
    // On failure: the stub freed, the relay given back, what failed said.
    const auto giveBack = [&](std::string failed) {
        VirtualFree(stub, 0, MEM_RELEASE);
        releaseRelay(relay);
        return failed;
    };
    std::uint8_t* trampoline = stub + kTrampolineAt;
    std::size_t length = 0;
    if (std::string failed = buildTrampoline(code, sizeof(code), target, kRelativeJump, trampoline, length); !failed.empty())
        return giveBack(failed);
    writeStub(stub, reinterpret_cast<std::uintptr_t>(trampoline));
    FlushInstructionCache(GetCurrentProcess(), stub, kStubMemory);
    if (!aimRelay(relay, reinterpret_cast<std::uintptr_t>(stub)))
        return giveBack("error: cannot write the relay");
    std::uint8_t patch[kPatchMost];
    patchToRelay(target, relay, patch);
    const Patched patched = writePatch(target, patch, length);
    if (patched == Patched::Written)
        return "";
    return giveBack(patched == Patched::Busy ? "error: a thread kept running the function's first bytes"
                                             : "error: the function's first bytes cannot be written");
}

// Bytes written one after the other into a stub.
struct StubWriter {
    std::uint8_t* at;
    void put(const void* bytes, std::size_t size)
    {
        std::memcpy(at, bytes, size);
        at += size;
    }
    void address(std::uintptr_t value) { put(&value, sizeof(value)); }
};

// callAfter's stub around the call: the function's first argument kept, the function called with every register as it
// came but rax (it returns here), its result kept (rax, all of xmm0), `after` called with that argument, the result
// given back.
constexpr std::uint8_t kAfterEnter[] = {
    0x51,                   // push rcx (the first argument; rsp aligned to 16 from here)
    0x48, 0x83, 0xEC, 0x40, // sub rsp, 0x40 (shadow space, the result's room)
    0x48, 0xB8,             // mov rax, <trampoline> (8 bytes follow)
};
constexpr std::uint8_t kAfterCalled[] = {
    0xFF, 0xD0,                         // call rax
    0x48, 0x89, 0x44, 0x24, 0x20,       // mov [rsp+0x20], rax
    0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x30, // movdqu [rsp+0x30], xmm0 (a vector returned too)
    0x48, 0x8B, 0x4C, 0x24, 0x40,       // mov rcx, [rsp+0x40] (the first argument)
    0x48, 0xB8,                         // mov rax, <after> (8 bytes follow)
};
constexpr std::uint8_t kAfterLeave[] = {
    0xFF, 0xD0,                         // call rax
    0x48, 0x8B, 0x44, 0x24, 0x20,       // mov rax, [rsp+0x20]
    0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x30, // movdqu xmm0, [rsp+0x30]
    0x48, 0x83, 0xC4, 0x40,             // add rsp, 0x40
    0x59,                               // pop rcx
    0xC3,                               // ret
};
// Entered by a jump from the function's start (rsp 8 past a 16-byte boundary): the push and 0x40 align it.
static_assert((8 + 8 + 0x40) % 16 == 0);

// The unwind data of callAfter's frame (the game's function runs under it: an exception or a stack walk crossing it
// must find where the caller's frame is). Version 1, its prologue (push rcx; sub rsp, 0x40) 5 bytes, two codes, the
// last instruction's first: at 5, UWOP_ALLOC_SMALL of (7 + 1) * 8 bytes; at 1, UWOP_PUSH_NONVOL of rcx (register 1).
constexpr std::uint8_t kAfterUnwind[] = {0x01, 0x05, 0x02, 0x00, 0x05, 0x72, 0x01, 0x10};
constexpr std::size_t kAfterUnwindAt = 192; // in the stub's memory, after its code, before the trampoline: the table, then the data

// callAfter's frame described to Windows' unwinder (its table and data in the stub's memory, after `length` bytes of
// code); the table, null when it could not be added.
PRUNTIME_FUNCTION describeFrame(std::uint8_t* stub, std::size_t length)
{
    static_assert(kAfterUnwindAt % alignof(RUNTIME_FUNCTION) == 0 && kAfterUnwindAt + sizeof(RUNTIME_FUNCTION) + sizeof(kAfterUnwind) <= kTrampolineAt);
    if (length > kAfterUnwindAt)
        return nullptr;
    auto* table = reinterpret_cast<PRUNTIME_FUNCTION>(stub + kAfterUnwindAt);
    const auto unwindAt = static_cast<DWORD>(kAfterUnwindAt + sizeof(RUNTIME_FUNCTION));
    std::memcpy(stub + unwindAt, kAfterUnwind, sizeof(kAfterUnwind));
    *table = {0, static_cast<DWORD>(length), unwindAt};
    return RtlAddFunctionTable(table, 1, reinterpret_cast<DWORD64>(stub)) ? table : nullptr;
}


} // namespace

Relay relayNear(std::uintptr_t target)
{
    if (std::uint8_t* allocated = allocateNear(target, kRelaySize)) // "near" is a macro of windows.h
        return {allocated, false};
    return {findCave(target, kRelaySize), true};
}

void releaseRelay(const Relay& relay)
{
    if (!relay.at)
        return;
    if (!relay.inCave) {
        VirtualFree(relay.at, 0, MEM_RELEASE);
        return;
    }
    std::uint8_t padding[kRelaySize];
    std::memset(padding, 0xCC, sizeof(padding));
    writeCode(relay.at, padding, sizeof(padding));
}

bool aimRelay(const Relay& relay, std::uintptr_t to)
{
    std::uint8_t jump[sizeof(kJumpAbsolute) + sizeof(to)];
    std::memcpy(jump, kJumpAbsolute, sizeof(kJumpAbsolute));
    std::memcpy(jump + sizeof(kJumpAbsolute), &to, sizeof(to));
    return writeCode(relay.at, jump, sizeof(jump));
}

void patchToRelay(std::uintptr_t target, const Relay& relay, std::uint8_t (&patch)[kPatchMost])
{
    constexpr std::uint8_t kNop = 0x90, kJumpRelative = 0xE9;
    std::memset(patch, kNop, sizeof(patch)); // after the jump, up to the moved instructions' end
    patch[0] = kJumpRelative;
    const auto toRelay =
        static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(relay.at) - static_cast<std::intptr_t>(target + kRelativeJump));
    std::memcpy(patch + 1, &toRelay, sizeof(toRelay));
}

// The stub: save, call `ours`, what is done of its answer (`answered`, maybe nothing), restore, then the trampoline.
static std::string relayThrough(std::uintptr_t target, std::uintptr_t ours, std::span<const std::uint8_t> answered)
{
    return detourThrough(target, [&](std::uint8_t* stub, std::uintptr_t trampoline) {
        StubWriter writer{stub};
        writer.put(kSave, sizeof(kSave));
        writer.address(ours);
        writer.put(kCall, sizeof(kCall));
        if (!answered.empty())
            writer.put(answered.data(), answered.size());
        writer.put(kRestore, sizeof(kRestore));
        writer.put(kJumpAbsolute, sizeof(kJumpAbsolute));
        writer.address(trampoline);
    });
}

std::string callBefore(std::uintptr_t target, void (*before)())
{
    return relayThrough(target, reinterpret_cast<std::uintptr_t>(before), {});
}

std::string answerFor(std::uintptr_t target, bool (*answer)())
{
    return relayThrough(target, reinterpret_cast<std::uintptr_t>(answer), kAnswered);
}

std::string callAfter(std::uintptr_t target, void (*after)(void* firstArgument))
{
    PRUNTIME_FUNCTION table = nullptr;
    std::string failed = detourThrough(target, [&](std::uint8_t* stub, std::uintptr_t trampoline) {
        StubWriter writer{stub};
        writer.put(kAfterEnter, sizeof(kAfterEnter));
        writer.address(trampoline);
        writer.put(kAfterCalled, sizeof(kAfterCalled));
        writer.address(reinterpret_cast<std::uintptr_t>(after));
        writer.put(kAfterLeave, sizeof(kAfterLeave));
        table = describeFrame(stub, static_cast<std::size_t>(writer.at - stub)); // before the function can run through it
    });
    if (!failed.empty() && table)
        RtlDeleteFunctionTable(table); // the stub freed: its frame no longer described
    return failed;
}

std::string replaceWith(std::uintptr_t target, const void* ours, std::atomic<void*>& original)
{
    std::string failed = detourThrough(target, [&](std::uint8_t* stub, std::uintptr_t trampoline) {
        original = reinterpret_cast<void*>(trampoline);
        StubWriter writer{stub};
        writer.put(kJumpAbsolute, sizeof(kJumpAbsolute));
        writer.address(reinterpret_cast<std::uintptr_t>(ours));
    });
    if (!failed.empty())
        original = nullptr; // freed with its stub
    return failed;
}

} // namespace xm::detour
