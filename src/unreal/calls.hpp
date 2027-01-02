// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Calls of game functions through Unreal's UObject::ProcessEvent, on the game thread.
// ProcessEvent is detoured once: on the game thread (the process's main thread), each pass runs the call
// queued by the pipe, then the game's own. Creator tool: the detour stays until the game exits.
// Also what is done in-process to the game's objects outside a call: keeping one from garbage collection.

#include "core/detour.hpp"
#include "unreal/reader.hpp"
#include "unreal/location.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace calls {

// A UFunction of the class or its parents. Blueprint functions may have spaces in their names ("Add Item To Player"),
// which words cannot carry: when the exact name is absent, underscores are read as spaces. 0 if absent.
std::uintptr_t findFunction(const xm::unreal::Reader& ue, std::uintptr_t structure, const std::string& name);

// The parameter block of a UFunction, filled from words in parameter order: numbers, true/false, objects as hex
// addresses or class:Name, structures as hex:<bytes> or copy:<address> (bytes read from the game), strings as
// text:<ASCII>, names as name:<text> (one the engine knows), - for zero. The block must not be resized before the call:
// strings point into it.
// Parameters not given stay zero. "" on success, or an error.
std::string fillParams(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t function,
                       const std::vector<std::string>& args, std::vector<std::uint8_t>& buffer);

// A text kept as a localization key: a structure whose FStrings Namespace and Key say where the engine's text tables
// keep it. Their offsets in it (namespace, key), or none for another structure.
std::optional<std::pair<std::int32_t, std::int32_t>> keyedTextParts(const xm::unreal::Reader& ue, std::uintptr_t structure);

// The text the engine's tables keep under that namespace and key: `find`, KismetTextLibrary.FindTextInLocalizationTable,
// called on its default object `library`; its parameter block, the text found at `outAt` (in this process, for
// Conv_TextToString). None when a key is not in ASCII, not found, or found without text data (read at 0 by the engine);
// `unasked`, if given, then says whether the game did not take the call (notTaken): the text may exist.
std::optional<std::vector<std::uint8_t>> findKeyedText(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library,
                                                       std::uintptr_t find, std::int32_t outAt, const std::string& space,
                                                       const std::string& key, bool* unasked = nullptr);

// An array a call gave back in its parameter block at `offset` (a TArray: its data pointer, then its count); none if
// it does not fit in the block.
struct Array {
    std::uintptr_t data = 0;
    std::int32_t count = 0;
};
inline std::optional<Array> arrayIn(const std::vector<std::uint8_t>& params, std::int32_t offset)
{
    if (offset < 0 || static_cast<std::size_t>(offset) + 12 > params.size())
        return std::nullopt;
    Array array;
    std::memcpy(&array.data, params.data() + offset, 8);
    std::memcpy(&array.count, params.data() + offset + 8, 4);
    return array;
}

// Detours ProcessEvent, slot `slot` of the virtual table of the engine's first object (82 on Unreal 5.5, 76 on 5.6).
// `ue` is kept (copied) to check, on the game thread right before each call, that its object is still alive.
// Returns an error message starting with "error", or a report when the detour is in place.
std::string install(const xm::unreal::Reader& ue, int slot);
// Where a call that does not come back is said (the module's log): once its game thread took it, every 5 s it runs.
void setWarn(std::function<void(const std::string&)> warn);
// Whether an install error may pass on a later try (a timing matter); any other will not change, and is not retried.
bool retryable(const std::string& error);
// ProcessEvent(object, function, params) on the game thread. Waits up to 3 s. "" on success, or an error.
std::string call(std::uintptr_t object, std::uintptr_t function, void* params);
// The same at once, for code of ours the game runs on its own thread (a function followed); false on any other, for an object
// gone, or when the call faults.
bool callHere(std::uintptr_t object, std::uintptr_t function, void* params);
// Whether that error of a call says the game took none of it (its thread held for a while, a travel): to be asked again
// when it gives something back.
bool notTaken(const std::string& error);
// `work(context)` on the game thread, as a call: the game's own native code, that no reflection names. `object`: what it is
// about, checked alive right before. Waits as call does; "" on success, or an error (an exception in it is caught).
std::string callNative(std::uintptr_t object, void (*work)(void* context), void* context);
// The same function called once per parameter block, all in one pass of the game thread: a call waits for the game
// thread (a few ms each), many calls in a row would wait that long each. An exception stops the rest.
std::string callEach(std::uintptr_t object, std::uintptr_t function, std::span<void* const> params);
// The same, each block filled from a list of words (fillParams'); `blocks`: each call's parameters after it.
std::string callForEach(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t object, std::uintptr_t function,
                        const std::vector<std::vector<std::string>>& argLists, std::vector<std::vector<std::uint8_t>>& blocks);
// Writes `size` bytes of code at `at` (a function's first bytes), every other thread suspended, once none of them is
// running those bytes; Busy if a thread kept running them, Refused if it cannot (not executable code, or kept read-only).
xm::detour::Patched patchCode(std::uintptr_t at, const std::uint8_t* bytes, std::size_t size);
// Counters of the detour, to check that it runs and on which thread.
std::string stats();

// While `*active`, the game's own calls of `function` whose parameters hold `*value` (nonzero) at `at` (a word, or one
// behind a pointer, read under a guard) never reach the game: dropped in the detour, at the cost of one comparison per
// call. Returns the slot's counter of calls dropped, or null if all kMaxBlocks slots are taken. `active` and `value`
// must live as long as the game.
inline constexpr int kMaxBlocks = 64;

// A native function without parameters answering `value` (its return value's bytes, `size` of them) while *active is
// true, the game's own code otherwise: the native pointer of its reflection (UFunction::Func) is swapped for one of
// ours, so the blueprints and ProcessEvent calls asking it get our answer; native code calling it directly does not.
// Never undone: off, ours calls the game's. False if all kMaxAnswers are taken, or no native pointer is found.
inline constexpr int kMaxAnswers = 16;
bool answer(std::uintptr_t function, std::uint64_t value, int size, const bool* active);
// The same from an answer line's text ("false", "true", "12", "0.5"), checked against the function's reflection: no
// parameter, a bool, int or float return value. "" if done, else why not.
std::string answer(const xm::unreal::Reader& ue, std::uintptr_t function, const std::string& text, const bool* active);
const std::atomic<std::uint64_t>* block(std::uintptr_t function, xm::unreal::Location at, const bool* active,
                                        const std::atomic<std::uintptr_t>* value);

// After each call of `function` on `object` (0: none yet) through the detour, `*delta` (read then, written by anyone) is
// added to the float at `out` of its parameters: an out parameter the call just wrote (a camera modifier's NewFOV). The
// same function called on another object is left alone: a game's own modifiers make the same call in the same frame.
// While adding (setAdding), on from the start. `then` is called after each of those calls with the object they
// were made on (another made at its address since, maybe), on the game's thread. One function only: the latest given
// replaces it. `object` and `delta` must live as long as the game.
void addAfter(std::uintptr_t function, const std::atomic<std::uintptr_t>& object, std::int32_t out, const float* delta,
              void (*then)(std::uintptr_t object));
void setAdding(bool on);
// Those calls seen so far (none in a game whose code never makes them), and the float the function's last call gave back,
// whatever its object: a game's own modifier called after ours changes it again.
std::uint64_t addedCalls();
float addedLast();

// For creator tools: while tracing, every call through the detour is counted per function, and
// separately when one of `watched` (the player's character, controller, AI stub...) is in its parameters: in one of the
// first kTraceWords pointer-sized words (bit i of `direct`), or in one of the first kTraceWords words of what one of
// them points to (bit i * kTraceWords + j of `behind`: word j behind word i). Stopping returns the counts.
inline constexpr int kTraceWords = 8;
struct Traced {
    std::uint64_t calls = 0, watched = 0;
    std::uint32_t direct = 0;
    std::uint64_t behind = 0;
};
void startTrace(std::vector<std::uintptr_t> watched);
std::unordered_map<std::uintptr_t, Traced> stopTrace();

// For creator tools: the game's calls of chosen functions, captured as they pass through the detour (the object, and
// the first kEventBytes bytes of the parameters), kept until taken; past kMaxEvents the oldest go. An empty list stops.
inline constexpr std::size_t kEventBytes = 256, kMaxEvents = 4096;
struct Event {
    std::uintptr_t object = 0, function = 0;
    std::uint64_t tick = 0; // GetTickCount64 when it passed
    std::array<std::uint8_t, kEventBytes> params{};
};
void captureEvents(std::vector<std::uintptr_t> functions);
std::vector<Event> takeEvents();

// Keeps an object from garbage collection for the rest of the session (the RootSet internal flag). False if it has no
// entry in the object table.
bool keep(const xm::unreal::Reader& ue, std::uintptr_t object);

// Whether the world the game shows (Reader::viewportWorld) has stayed the same for a few seconds. A load is asked only
// then: one asked while the game tears a world down (a travel, back to the title screen) may never come. Any thread.
bool worldSettled(const xm::unreal::Reader& ue);

// The asset (a class with `isClass`) of the soft reference at `soft`, loaded in the background by the engine, the caller's
// thread waiting for it, never the game's: 0 if it has not come whole in kLoadPatience (or no such asset). `library`:
// KismetSystemLibrary's default object. Never LoadAsset_Blocking: queued calls run inside whatever the game is doing, and
// run while it was making an object, under a lock its loading thread wanted, it froze the game for good (2026-12-16).
inline constexpr std::chrono::seconds kLoadPatience{10};
std::uintptr_t loadSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library, const void* soft, bool isClass);
// The same loads only asked, nothing waited for: many asked together come together. All in one pass of the game. Their ids
// (loadSoft's), none when they could not be asked.
std::vector<std::int32_t> askSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library, std::span<const void* const> softs, bool isClass);
// What each reference points at now, without loading it, 0 if nothing: all in one pass of the game. Maybe before all it
// needs is loaded: enough for a texture, not for a class to make an object of (loadSoft).
std::vector<std::uintptr_t> loadedSoft(const xm::unreal::Reader& ue, const xm::unreal::Read& read, std::uintptr_t library,
                                       std::span<const void* const> softs, bool isClass);

} // namespace calls
