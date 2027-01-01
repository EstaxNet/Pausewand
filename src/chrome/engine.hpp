// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "chrome/manifest.hpp"

// A Chrome Engine game (C-Engine) asked through the functions its engine's library exports by name, each called on the
// game's own thread at its next tick; a fault in the game's code is caught and said, never the game's end. Places are the
// game's: metres, y up.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::chrome {

using Vec3 = std::array<float, 3>;

// The engine's functions found and its tick detoured, once: "" when done, else what failed; none while the game has not
// loaded its libraries yet.
std::optional<std::string> install();

// The first match of a signature in the code of the game's library; 0 without one.
std::uintptr_t findInGame(const std::string& signature);

// What the manifest tells of the game's library: where the player's object is now (0: none), and the functions moving it
// and asking for a character (0: not there). Set once; until then, what is asked below finds no character.
struct GameParts {
    std::function<std::uintptr_t()> player;
    std::uintptr_t teleport = 0, summoner = 0, setHour = 0, give = 0, remove = 0;
    std::function<std::uintptr_t()> clock;   // the game's clock object
    std::size_t clockDay = 0, clockChangedDay = 0; // offsets in it (chrome/manifest, Clock)
    const Catalog* catalog = nullptr;              // the manifest's, null for none; alive as long as the game
    std::function<std::uintptr_t()> items;         // with it: the object that lists the items
};
void setGameParts(GameParts parts);

// The engine's lists and texts keep something else in a pointer's 16 high bits: the address is the rest.
inline constexpr std::uintptr_t kAddressBits = (std::uintptr_t{1} << 48) - 1;

// Whether the game ticks and has its character in a level that is not loading.
bool ready();
// How many times the game stopped ticking for two seconds or more: a load that ready() may not have seen.
unsigned stalls();

// Where the character stands, and in which level. This and what follows: false, `why` saying it, when the game refused.
struct Here {
    std::string level;
    Vec3 at{};
};
bool readHere(Here& here, std::string& why);

// The view: its place, where it looks and its up (unit vectors), its field of view from top to bottom in degrees; and where
// the character stands.
struct Camera {
    Vec3 place{}, ahead{}, up{};
    float fov = 0;
    Vec3 player{};
    bool stopped = false; // the level's time stands still: one of the game's own menus is open
};
bool readCamera(Camera& camera, std::string& why);

// The pointer kept at a place, without what the engine notes in its highest bits; none for a null one.
std::optional<std::uintptr_t> readPointer(std::uintptr_t place);

// Where each row of the engine's list at a place lies, of those (`size` bytes each, its name first) whose name starts with
// one of `names`; none while the list does not read.
std::vector<std::uintptr_t> rowsNamed(std::uintptr_t place, std::uint32_t size, const std::vector<std::string>& names);

struct Item {
    std::string id, type, title, detail; // its id, its description's class
    int rank = 0;
    std::string icon;  // its picture's name, "" for none
    int count = 0;     // of a carried one
};
// Every item the game describes, in its language ("" the name of one it does not name).
bool readItems(std::vector<Item>& items, std::string& why);
// What the player carries, one entry a stack; `holder` gives the object of the carried line.
bool readCarried(const Carried& carried, const std::function<std::uintptr_t()>& holder, std::vector<Item>& items, std::string& why);
// Of each of these items, whether it was ever collected (one holding several: all of them), in their order.
bool readTaken(const Carried& carried, const std::function<std::uintptr_t()>& holder, const std::vector<std::string>& ids, std::vector<bool>& taken, std::string& why);
// `count` of the item taken from the player, by the game's own function; false when it refused.
bool removeItem(const std::string& id, int count, std::string& why);
// `count` of the item given to the player, as the game gives one.
bool giveItem(const std::string& id, int count, std::size_t holder, std::string& why);
// The object's own function at that offset in its virtual functions, called with nothing else (a button line's call=).
bool callOf(const std::function<std::uintptr_t()>& object, std::size_t offset, std::string& why);
// The game's function at `function` given the object and `with`, once the one at `ask` (0: none), given the same, says yes.
bool callWith(std::uintptr_t function, std::uintptr_t ask, const std::function<std::uintptr_t()>& object, std::uint32_t with, std::string& why);
// The game's function at `function` changing the view: third person or not, as the player asks.
bool askView(std::uintptr_t function, bool third, std::string& why);
// The game's function at `function` called on each component of the class in the engine's pool at `pool`, but those
// done= and open= leave out. False too when the pool holds none of that class.
bool callOnAll(std::uintptr_t function, const std::function<std::uintptr_t()>& pool, const Each& each, std::string& why);
// The skills bought with points forgotten through the game's own function. False too when there is none.
bool forgetBought(const Forget& line, const std::function<std::uintptr_t()>& object, std::string& why);
// `amount` added through the object's own function (an amount line): `added` is what was, what there is kept from 0 up.
bool addAmount(const Amount& line, const std::function<std::uintptr_t()>& object, int amount, int& added, std::string& why);

// The character moved there by the game's own teleport.
bool teleport(const Vec3& to, std::string& why);

// What a mark line shows within `range` metres of the player, the dead left out: each one's presets as the game says them
// ("Character;Guard;Tier;Tier_2") and its health's share, -1 unknown (no health= on the line, one that cannot be hurt).
struct Found {
    std::uintptr_t id = 0;
    Vec3 at{};
    std::string presets;
    float health = -1;
    std::uintptr_t placeAt = 0; // where the engine keeps its place, to be read again (placeKept)
};
bool readAround(const MarkLine& mark, float range, std::vector<Found>& found, std::string& why);
// The place kept there now (Found::placeAt): plain memory reads, on any thread; none when unread.
std::optional<Vec3> placeKept(std::uintptr_t placeAt);

// The characters of that mark line alive within `range` metres killed, `kill` the offset of the game's function in the
// functions of what their health lies in: how many in `killed`.
bool killAround(const MarkLine& mark, std::size_t kill, float range, int& killed, std::string& why);

// `count` of a character asked for a few metres in front of the player (of a free camera), side by side, on the ground found there.
bool summon(const std::string& character, int count, float spacing, std::string& why);

// The game's clock set to that hour (0 to 24) of the day it is; the weather held at the engine's number, or left to the
// game (kNaturalWeather, chrome/manifest).
bool setHour(float hour, std::string& why);
bool setWeather(int weather, std::string& why);

// What the game's own calls to its engine are changed by, from now on, as it makes them at each frame. The speed of the
// level is what it asks times this.
void setSpeed(float speed);
// Its view: degrees added to its field of view, and with `free`, the view put there instead (its axes unit vectors).
struct ViewChange {
    float degrees = 0;
    bool free = false;
    Vec3 place{}, ahead{}, right{}, up{};
};
void changeView(const ViewChange& change);

} // namespace xm::chrome
