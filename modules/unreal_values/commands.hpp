// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest's commands (show, call and other lines that name a function of the game's): the object a line names, its
// arguments' words, the call, and its result as text. The holder's thread only, but start.

#include "unreal/holder.hpp"
#include "unreal/manifest.hpp"
#include "unreal/reader.hpp"

#include <cstdint>
#include <string>

namespace commands {

void start(xm::unreal::Holder& holder); // before anything else here

// The object of a path from the character the player controls ("AvatarActor/ExperienceAttributeSet": its fields,
// then the object of that class it owns), kept while the character is the same; or, for a class name alone, the first
// live object of that class, else its default object (static functions). Looked for again with each new character: a
// load frees the old objects (one may still look alive), and a live one may appear after the default was taken.
std::uintptr_t objectOf(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn);
// Looked for again at the next ask, before another character comes.
void forgetObject(const std::string& className);

// The live object of a class: none while there is only its default one (a level still streaming), whose fields tell
// nothing of the game and lead to template parts, whose calls do nothing. Looked for again a while later only (each look
// walks the object table; some ask every second).
std::uintptr_t liveObjectOf(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn);

// An object field of the character, or a chain of them ("{AvatarActor}" in a call's arguments), as the hex address
// fillParams reads; "{pawn}" is the character itself. The word as it is otherwise.
std::string argumentOf(const xm::unreal::Reader& ue, const std::string& word, std::uintptr_t pawn);

// Calls a command's function; its return value as text in `result`. "" on success, else what failed. Arguments after
// "then" name a function called next on the object the first one returned, with its own arguments (a turn-based RPG's
// experience: a functor made, then Activate). `pawn` is the character the player controls.
std::string run(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::string* result, std::uintptr_t pawn);

} // namespace commands
