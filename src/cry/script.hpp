// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// CryEngine's Lua, reached from a module: a chunk of Lua runs inside the game's own script system, on the game's main
// thread, and its result comes back as text. A CryEngine game keeps its rules in Lua (its characters, their inventory,
// their stats), so its own script functions are the way in, as reflection is for Unreal.
//
// How: the script system's class is found by its RTTI name (CScriptSystem), and its Update, which the engine calls once
// per frame on the main thread, is replaced in its virtual table by ours, which runs the queued chunks after the game's
// own Update. The game's code is untouched. The Lua 5.1 functions used (lua_load, lua_pcall, lua_tolstring,
// lua_settop) are found through Lua's own base library table: what loadstring, pcall and next call.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace xm::cry {

// Finds the script system in `module` (a DLL's name, "GameDll.dll"), or in each module of the process for "" or
// nullptr, and hooks its Update. "" when ready (also when already installed), else why not.
std::string install(const char* module);

// Whether install succeeded and the game has run its script update at least once since.
bool ready();

// Runs `chunk` (Lua source: "return player.soul:GetState('health')") at the game's next script update; `out` gets
// what it returns, turned to text by Lua's tostring ("" for nil). false with `out` the error: a Lua error, no script
// system, or no update within `timeoutMs` (a loading screen; the chunk is then dropped, never run late). From any
// thread but the game's main one, which it would wait for. With `devMode`, the engine's dev mode is on while the chunk
// runs, and only then: the game's cheat-protected console commands ([VF_CHEAT]) work in it.
bool run(std::string_view chunk, std::string& out, int timeoutMs = 3000, bool devMode = false);

// How many times the game's main thread stayed away from its script update for over 1.5 s (our own chunks not counted):
// maybe a load, one within a region included, maybe a long hitch. Any thread.
unsigned stalls();

// run(), for a chunk that only holds for the world it was asked in: never run once stalls() is no longer `asked`.
bool runBefore(unsigned asked, std::string_view chunk, std::string& out);

// Runs `work` (native code: the engine's own functions) on the game's main thread at its next script update, as run()
// does a chunk. false when it did not run within `timeoutMs` (it is then dropped), nothing is hooked, or it faulted (an
// access violation inside is caught: the game goes on).
bool runNative(std::function<void()> work, int timeoutMs = 3000);

// Spawning as the engine's own spawners do (an engine whose characters have souls): the entity gets its soul and its
// AI runs, unlike one the script system's SpawnEntity makes. `entityClass` is the class (entityClassOf an entity of it),
// `soul` the soul's GUID ("f9418bb6-2f37-48f9-bae9-5a382aaa3533"), `name` the entity's. "" once spawned, else why not.
// From any thread but the main one: it runs there, at the next script update.
std::string spawnLikeSpawners(std::uintptr_t entityClass, std::string_view soul, float x, float y, float z, const std::string& name);

// The class of an entity, from its native IEntity* (what a Lua entity's __this holds); 0 if not found. Read where the
// entity cannot go meanwhile (the main thread, or an entity that stays).
std::uintptr_t entityClassOf(std::uintptr_t entity);

// The value the engine uses for one of its RPG parameters (a key of its rpg_param table: "BaseCarryLimit"), where
// its code reads it: changed there, it takes effect at once, as a table mod's does at start. nullptr when not found
// (the name unknown to the code, or no structure, or several candidates). The first call for a name searches the code
// (a moment). Not to be kept: the game may make the structure again (a save loaded), each call gives where it is now.
float* rpgParam(std::string_view name);

// A number (64 bits) at `offset` of the one object of class `name` the engine's library keeps in its own memory (a table's
// count of rows), by its RTTI name without its marks ("C_Table@module@game"): held at `value`, or its own given back
// with none. "" once done, else why not. From any thread but the main one: the object is searched on the caller's (a
// moment), the number written on the main one, at the next script update.
std::string holdObject(const std::string& name, std::size_t offset, std::optional<std::uint64_t> value);

// The virtual table of class `name`, by its RTTI name without its marks: what an object of it starts with. 0 when none, or
// before install.
std::uintptr_t classTable(const std::string& name);

// Whether the number (64 bits) at `offset` of the engine's one object of class `name`, which its library keeps a pointer
// to (a player of films), is not 0: what the object holds just now. None while there is no such object, or several. From
// one thread only: where the pointer lies is kept, searched again every few seconds while no object is there.
std::optional<bool> objectHolds(const std::string& name, std::size_t offset);

// A flag the game's Lua can only ask about, raised or lowered. `chunk` asks: it ends in the virtual function at `ask`
// (bytes in the table of class `name`, its RTTI name without its marks), bool(owner, flag); the one at `set`,
// void(bool, owner, flag), is then called on the same object, for the same owner and flag. "" once the flag reads so,
// else why not. From any thread but the main one, as holdObject.
std::string setFlag(const std::string& name, std::size_t ask, std::size_t set, std::string_view chunk, bool on);

// Whether the engine's spawn request was found at install (what spawnLikeSpawners needs).
bool spawnFound();

// Whether the engine's dev-mode flag was found at install (what run's devMode needs).
bool devModeFound();

// The text of the chunk run() hands to Lua: `chunk` inside a function, its result turned to text. Apart for the tests.
std::string wrap(std::string_view chunk);

} // namespace xm::cry
