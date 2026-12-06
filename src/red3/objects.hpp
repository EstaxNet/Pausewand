// REDengine 3: values the game's objects hold, read through its own reflection. Each object knows its class, each class
// its properties by name, offset and kind (native, or kept by the scripts in a block of their own); a name is an index
// in the engine's name pool. Read only, and never a fault: one, even caught, froze a REDengine 3 game (its own handler sees
// it first, 2026-12-06), so every read goes through ReadProcessMemory on the game's own process, which fails instead.
#pragma once

#include "red3/manifest.hpp"

#include <optional>
#include <string>
#include <string_view>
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

} // namespace xm::red3::objects
