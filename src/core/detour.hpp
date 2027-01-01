// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Detours of a game's own functions: the start of a function made a jump elsewhere, the instructions it covered moved
// into a trampoline that jumps back. Shared by the kits (Unreal's ProcessEvent, a memory manifest's tick).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace xm::detour {

inline constexpr std::uint8_t kJumpAbsolute[6] = {0xFF, 0x25, 0, 0, 0, 0};             // jmp [rip+0], address follows
inline constexpr std::uint8_t kCallAbsolute[8] = {0xFF, 0x15, 2, 0, 0, 0, 0xEB, 8}; // call [rip+2]; jmp over the address

// Suspends every other thread; false if one is executing the bytes about to be replaced, or if they could not be listed.
// The caller resumes them either way (resumeAll).
using Thread = void*; // a HANDLE (windows.h left out of this header: its min and max macros)
bool suspendOthers(std::uintptr_t begin, std::size_t size, Thread* threads, int& count, int capacity);
void resumeAll(Thread* threads, int count);

// Memory within reach of a 5-byte relative jump from `from` (±2 GB), or null.
std::uint8_t* allocateNear(std::uintptr_t from, std::size_t size);
// Where no memory is free within 2 GB: padding between the game's own functions, a run of int3 nothing runs, within
// reach. Null if none.
std::uint8_t* findCave(std::uintptr_t from, std::size_t size);
// Writes code bytes where the page may be read-only (a cave in the game's code).
bool writeCode(std::uint8_t* at, const void* data, std::size_t size);

// A function's start made a 5-byte relative jump to a relay within ±2 GB, which jumps on to the detour: a thread inside
// a call the first bytes make returns right after it, which a 14-byte absolute jump there would have overwritten.
inline constexpr std::size_t kRelativeJump = 5;
inline constexpr std::size_t kRelaySize = 16;  // the relay: an absolute jump (14 bytes)
inline constexpr std::size_t kPatchMost = 64;  // the bytes a patch may cover (whole instructions moved)

struct Relay {
    std::uint8_t* at = nullptr; // null: no memory within reach, and no padding in the game's code
    bool inCave = false;        // padding between the game's functions, not memory of ours
};
// A relay within reach of `target`: memory allocated near it, else a cave.
Relay relayNear(std::uintptr_t target);
// Given back on failure: freed, or the cave filled again with int3.
void releaseRelay(const Relay& relay);
// The relay made an absolute jump to `to`; false when it cannot be written.
bool aimRelay(const Relay& relay, std::uintptr_t to);
// The bytes for the function's first `length` bytes (length <= kPatchMost): a jump to the relay, then nop.
void patchToRelay(std::uintptr_t target, const Relay& relay, std::uint8_t (&patch)[kPatchMost]);

// Writes into `trampoline` the whole instructions covering the first `patchSize` bytes of the function at `target`
// (its bytes in `code`), then a jump back; `length` receives how many bytes they take. A relative call or jmp (E8/E9
// rel32) is rewritten absolute; any other instruction that depends on its address is refused. "" on success, else
// what failed.
std::string buildTrampoline(const std::uint8_t* code, std::size_t size, std::uintptr_t target, std::size_t patchSize,
                            std::uint8_t* trampoline, std::size_t& length);
// Writes `patch` over the first `length` bytes at `target`, all other threads suspended, once none of them is running
// those bytes. Busy: one kept running them, a later try may pass; Refused: Windows keeps them read-only, none will.
enum class Patched { Written, Busy, Refused };
Patched writePatch(std::uintptr_t target, const std::uint8_t* patch, std::size_t length);

// Makes the game's function at `target` call `before()` first, on the thread that calls it, then run as it was: its
// arguments (integer and floating) untouched. For the process's life. "" on success, else what failed.
std::string callBefore(std::uintptr_t target, void (*before)());

// Makes the game's function at `target` ask `answer()` first, on the thread that calls it: true, the function is not run
// and returns 1 (true); false, it runs as it was, its arguments untouched. For the process's life. "" on success, else
// what failed.
std::string answerFor(std::uintptr_t target, bool (*answer)());

// Makes the game's function at `target` call `after(its first argument)` once it has run, on the thread that calls it;
// what it returns (rax, all of xmm0) given back. Only for a function of at most four arguments, all in registers (it is called
// from a frame of ours: arguments on the stack would be lost). For the process's life. "" on success, else what failed.
std::string callAfter(std::uintptr_t target, void (*after)(void* firstArgument));

// Makes `ours`, a function of the same type, run in place of the game's function at `target`, with all its arguments;
// `original` receives what runs the game's as it was, set before `ours` can be called. For the process's life. "" on
// success, else what failed (`original` then null).
std::string replaceWith(std::uintptr_t target, const void* ours, std::atomic<void*>& original);

} // namespace xm::detour
