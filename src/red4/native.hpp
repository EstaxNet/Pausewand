// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The engine's native side: addresses out of the game's address file, reads and calls whose faults are caught (the game
// goes on), and the engine's call stack.

#include <cstddef>
#include <cstdint>
#include <string>

namespace xm::red4 {

// The entry holding `key` in the address file's text: its section and offset made an address of the running game; 0 when it
// is missing or written otherwise.
std::uintptr_t entryAddress(const std::string& text, const std::string& key);
// The key of the function or data of that id (layout.hpp), or of that symbol.
std::string idKey(std::uint32_t id);
std::string symbolKey(const std::string& symbol);
// The running state's tick, the symbol the game's thread is reached by (game_thread.hpp).
inline constexpr const char* kTickSymbol = "red::GameAppRunningState::OnTick";

// 8 and 4 bytes of the game, 0 where they cannot be read.
std::uint64_t word(std::uintptr_t at);
std::uint32_t half(std::uintptr_t at);

// A function without arguments, and the virtual one at `slot` (bytes) of an object's table; 0 when it faulted.
std::uintptr_t callPointer(std::uintptr_t function);
std::uintptr_t callVirtual(std::uintptr_t object, std::size_t slot, std::uint64_t argument);

// The game instance, through the engine's object, whose pointer is at `engineAt`; 0 before it is made.
std::uintptr_t gameInstance(std::uintptr_t engineAt);

// The engine's String made at `string` from a text by its constructor; false when it faulted.
bool makeString(std::uintptr_t constructor, void* string, const char* text);

// The engine's call stack (RED4ext's CStack, 0x58 bytes).
struct StackType {
    std::uintptr_t type = 0;
    void* value = nullptr;
};
struct Stack {
    std::uintptr_t vtable = 0;     // 00
    std::uint64_t unk08 = 0;       // 08
    std::uint64_t unk10 = 0;       // 10
    std::uintptr_t context18 = 0;  // 18 the object called on
    std::uintptr_t context20 = 0;  // 20 again
    std::uintptr_t scriptable = 0; // 28 IScriptable's class
    StackType* args = nullptr;     // 30
    std::uint32_t argsCount = 0;   // 38
    StackType* result = nullptr;   // 40
    std::uint8_t pad48[0x10] = {}; // 48
};
static_assert(sizeof(Stack) == 0x58);

// A function run as RED4ext's CBaseFunction::Execute does, by its native flag: executeNative(function, stack), or
// executeScripted(function, stack, null). False when it faulted, `ok` false when it returned false.
bool execute(std::uintptr_t executeNative, std::uintptr_t executeScripted, std::uintptr_t function, Stack* stack, bool& ok);

} // namespace xm::red4
