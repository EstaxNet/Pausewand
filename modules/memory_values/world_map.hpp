#pragma once

// The memory_values module's Map pages (worldmap lines): the game's own map drawn from its tiles in the archives, the
// pieces of the map the player has (their event flags) showing as in the game, the character and the sites of grace
// over it.

#include <functional>
#include <optional>
#include <string>

struct PwHost;
struct PwPage;

namespace worldmap {

// A place on a map: its map (the area int's first byte, two hex digits) and x, y, z from the map's corner.
struct Where {
    std::string map;
    double x = 0, y = 0, z = 0;
};

// What the pages need of the module: where the character stands (read on the map's own thread), moving it to a place
// of the same map (false and why if not), and running a job on the module's worker.
struct Character {
    std::function<std::optional<Where>()> here;
    std::function<bool(const Where&, std::string& why)> go;
    std::function<void(std::function<void()>)> onWorker;
};

// A drawing page under `parent` (the menu's root: a tab of its own) for each worldmap line: the map, the character and
// the +table marks' places on it; a place clicked is picked, clicked again the character goes there.
void add(const PwHost* host, PwPage* parent, Character character);

} // namespace worldmap
