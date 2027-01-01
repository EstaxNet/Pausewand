// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 3: values the game's objects hold, read through its own reflection. Each object knows its class, each class
// its properties by name, offset and kind (native, or kept by the scripts in a block of their own); a name is an index
// in the engine's name pool. Read only, and never a fault: one, even caught, froze a REDengine 3 game (its own handler sees
// it first, 2026-12-06), so every read goes through ReadProcessMemory on the game's own process, which fails instead.
#pragma once

#include "red3/manifest.hpp"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xm::red3::objects {

// Finds the global holding the game's object (`rootClass` its C++ class, "CR4Game") and the name pool; "" when found,
// else what is missing. Seconds of reading the executable: called from a worker, again until it succeeds.
std::string install(std::string_view rootClass);

// A show line's value: terms joined by " + ", each a path of property names from the game's object, handles followed
// ("player.levelManager.level", the int there). The last name may end in ":<hex>": the int at that offset in the array
// the property holds ("points:8"). A path ending in "#<item>": the quantity of that item in the inventory the path names,
// its items laid out as `items` says. Nothing when a step is missing (no game loaded, a name unknown).
std::optional<long long> value(std::string_view expression, const ItemLayout& items);

// What the inventory component at that path holds: each item's name ("Crowns") and its quantity, its stacks added.
struct Carried {
    std::string name;
    long long count = 0;
};
std::optional<std::vector<Carried>> carried(std::string_view inventory, const ItemLayout& items);

// Where the character stands: `position` a path whose last property holds a pointer to its x, y, z (an engine
// transform, "player.transform"), `world` the path of the world object (a resource: its file's name, without its
// extension). Nothing while either is missing.
struct Place {
    std::string world;
    float x = 0, y = 0, z = 0;
};
std::optional<Place> place(std::string_view position, std::string_view world);

// Calls the game's object's native script method `method`, whose one parameter is a bool ("EnableFreeCamera"), with
// `on`, on the game's thread at the engine's next tick. False, `why` saying why, when it is not found or no tick took it.
bool callNative(std::string_view method, bool on, std::string& why);
// The same, for a native method whose one parameter is a name ("RemoveScale" of "Slowed").
bool callNativeNamed(std::string_view method, std::string_view name, std::string& why);

// The engine's free camera, CGame's (its getter "GetFreeCameraPosition" names the member holding it): where it is and
// where it looks, angles in degrees (yaw 0 looking along +y, growing to the left). Read and written in place, any thread.
struct View {
    float x = 0, y = 0, z = 0, roll = 0, pitch = 0, yaw = 0;
};
std::optional<View> freeCamera(std::string_view getter);

// A bool property at that path from the game's object ("isDialogOrCutscenePlaying"); nothing if it cannot be read.
std::optional<bool> flag(std::string_view path);
// The `size` bytes (1 for a bool, 4 for an int or a float) of the property at that path, little-endian; nothing if
// they cannot be read.
std::optional<std::uint32_t> value(std::string_view path, std::uint8_t size);
// Writes them, on the game's thread at its next tick; false if it cannot be (not found, or no tick took it).
bool setValue(std::string_view path, std::uint32_t value, std::uint8_t size);
// In each object the array of handles at `array` holds (those whose bool property `when` is true, when it names one),
// the float property `field` set to the float property `from`'s value, on the game's thread. How many objects matched
// and how many the array holds, or nothing (no array: no character yet).
std::optional<std::pair<int, int>> copyEach(std::string_view array, std::string_view when, std::string_view field, std::string_view from);

// Calls these script methods on each object (Spot::object), on the game's thread at its next tick: found by name in its class
// and those it derives from, their arguments read from text as the console reads its own, one not given at zero. An object gone
// meanwhile is passed over. False when none was called (the engine's call not found, no tick): to ask again. `why` says what
// failed, true or not (a method not there, for one of the objects: the others are called), "" when nothing did.
bool callEach(const std::vector<std::uintptr_t>& objects, const std::vector<ScriptCall>& calls, std::string& why);

// An item auto loot found, as the game tells it: its weight and its quality only once asked (LootCalls), before the take.
struct LootItem {
    std::string name, category;
    std::vector<std::string> tags;
    std::optional<float> weight; // of one
    std::optional<int> quality;
    int count = 0;
};
struct Looted {
    int items = 0;     // lots moved
    bool full = false; // stopped: the character carries too much
};
// Who decides what is taken: whether an item is (asked twice: on what is read in place, then with its weight and quality);
// told, before each thing, the weight the character may still take (none: no limit, or not known), and each item moved.
struct Looter {
    std::function<bool(const LootItem&)> takes;
    std::function<void(std::optional<float> room)> spare;
    std::function<void(const LootItem&)> took;
};
// The things' items the looter takes moved to the inventory at `bag`, then the line's methods on each thing something was
// taken from; all on the game's thread at its next tick. `stopFull`: nothing once the character carries too much, and the
// room told. Nothing when it could not be done, `why` saying it; `why` too for the first of the calls that failed.
std::optional<Looted> loot(const std::vector<std::uintptr_t>& things, const CallEach& line, const LootCalls& calls, std::string_view bag,
                           const ItemLayout& items, bool stopFull, const Looter& looter, std::string& why);
// Whether one of these flags is true of the object.
bool anyFlag(std::uintptr_t object, const std::vector<CallEach::Flag>& flags);

// The bool a native getter of the game's object reads ("IsFreeCameraEnabled"), read in place; nothing if not found.
std::optional<bool> nativeFlag(std::string_view getter);
// The class of the object a chain of native getters from the game's object reaches ("GetGuiManager().GetRootMenu()":
// each getter's member read in the object before): "CR4CommonMainMenu"; "" when a step holds nothing, nothing when a
// getter is not found.
std::optional<std::string> classThrough(std::string_view chain, std::string* why = nullptr);
// The names in the sets that one of the game's systems (its native getter `system`, "GetCommonMapManager") looks up in
// its native `methods` ("IsEntityMapPinKnown"), all together. Nothing when one is not found (then `why`), or no system now.
std::optional<std::unordered_set<std::string>> systemNames(std::string_view system, const std::vector<std::string>& methods, std::string& why);
// The pins the player placed on the map of the area they are in: the game's system (as systemNames'), its native getters of
// how many there are ("GetPinCount") and of the area ("GetAreaName"). Nothing as systemNames.
struct PlacedPin {
    float x = 0, y = 0;
};
std::optional<std::vector<PlacedPin>> placedPins(std::string_view system, const std::string& count, const std::string& area, std::string& why);
bool placeFreeCamera(std::string_view getter, const View& view);

// The game's camera, as it shows the world now: where it is and looks (View's angles), its field of view in degrees;
// read through the world object's camera director (the camera line's layout). Nothing while it cannot be read.
struct GameCamera {
    View view;
    float fov = 0;
};
std::optional<GameCamera> gameCamera(const CameraLayout& layout);

// The things an array property holds (handles: "player.hostileEnemies"), each where it stands and its object's address
// (the same thing from one read to the next). Nothing when the array cannot be read.
struct Spot {
    float x = 0, y = 0, z = 0;
    std::uintptr_t object = 0;
    std::uintptr_t placeAt = 0; // where its x, y, z are kept, to be read again (placeKept)
};
// The x, y, z kept there now; none when they are no numbers. A plain memory read, on any thread.
std::optional<std::array<float, 3>> placeKept(std::uintptr_t placeAt);
std::optional<std::vector<Spot>> spots(std::string_view array);
// The same for the one thing whose place `position` names (the position line's path, "player.transform").
std::optional<Spot> spot(std::string_view position);
// Where a thing faces, in degrees as View's yaw, from where its place is kept. A plain memory read, on any thread.
std::optional<float> headingKept(std::uintptr_t placeAt);

// Where a bone of that thing (Spot::object) is, each time it is asked, on the game's thread alone, quick enough for each
// picture; none once the thing is gone, or without such a bone. Empty, `why` saying it, when the thing cannot tell.
std::function<std::optional<std::array<float, 3>>()> boneOf(std::uintptr_t object, const std::string& bone, std::string& why);
// What the character wears of the items of these categories in the inventory at that path, drawn or not, on the game's thread
// at its next tick. `done`: those already so, left alone; given back with the ones done now. False, `why` saying it, when not.
using Worn = std::pair<std::uint32_t, std::uintptr_t>; // an item's number and its entity: another item's may take its address
bool showWorn(std::string_view inventory, const std::vector<std::string>& categories, const ItemLayout& items, bool shown,
              std::vector<Worn>& done, std::string& why);

// An actor's health as a part of its most, 0 to 1 (the health line's layout); none if it cannot be read.
std::optional<float> health(std::uintptr_t actor, const HealthLayout& layout);
// The same of its posture (HealthLayout::posture); none without one, or when its postureIf is not 1.
std::optional<float> posture(std::uintptr_t actor, const HealthLayout& layout);

// The gameplay entities of these classes the game object's storage holds (the storage line's layout) within
// `around.range` metres of `around`'s place, that meet the condition (empty: all), each where it stands.
struct StoredCondition {
    std::string path;    // a bool property ("isEmpty"), an object's ("owner": there is one), or with `holds` an inventory's path
    bool holds = false;  // the inventory holds something, one of `names` when given
    bool negate = false; // an "unless" line's: the entity is kept when the condition does not hold
    std::shared_ptr<const std::unordered_set<std::string>> names; // the items wanted; null: any
    std::vector<int> values = {}; // what the property (an enumeration's) may hold instead of true; none: a bool or an object
};
struct Near {
    float x = 0, y = 0, z = 0, range = 0;
};
std::optional<std::vector<Spot>> stored(const StorageLayout& storage, const std::vector<std::string>& classes,
                                        const StoredCondition& condition, const ItemLayout& items, const Near& around);

} // namespace xm::red3::objects
