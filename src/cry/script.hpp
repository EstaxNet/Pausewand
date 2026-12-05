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

// Whether the engine's dev-mode flag was found at install (what run's devMode needs).
bool devModeFound();

// The text of the chunk run() hands to Lua: `chunk` inside a function, its result turned to text. Apart for the tests.
std::string wrap(std::string_view chunk);

} // namespace xm::cry
