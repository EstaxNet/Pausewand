#pragma once

// The manifest of a CryEngine game: what its menu holds, written as Lua the game's own script system runs (cry/script).
//
//     game My Game
//     exe MyGame.exe
//     engine cryengine
//     script GameDll.dll                the DLL holding the engine (its script system); its build is the game's
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild of the script DLL> | requires <menu version>
//
//     define <Lua>                      run before each line below, once per Lua state: the helpers they share
//     ready <Lua>                       true once a save is loaded (the lines below run only then)
//     hold <label> <Lua>                a switch "Infinite <label>" (a quoted label: its whole text); the Lua runs four
//                                       times a second while it is on
//     call <label> <Lua>                a button
//     show <label> <Lua>                a value shown (and pinnable), read once a second
//     gold <Lua>                        adds {count} money: the Player page's money buttons
//     describe <row text> <line>        an explanation under that row
//
// Inventory (all four, or none):
//     carried <Lua>                     what the player carries: one item per line, fields split by tabs:
//                                       key, title, group, quantity, description, icon
//     catalog <Lua>                     every item that can be added, same fields (quantity ignored)
//     give <Lua>                        adds {count} of the item {key}
//     remove <Lua>                      removes {count} of the carried item {key}
//     icons <pak> <prefix> <suffix>     pictures: <icon> is the file <prefix><icon><suffix> of that pak of the game's
//                                       folder (a zip of DDS files, BC7 or uncompressed)
//
// A line starting with a space or a tab continues the line before it (a newline between them), so that Lua longer
// than a line stays readable. A label with spaces is quoted.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::cry {

struct Line {
    std::string label;
    bool whole = false; // the label was quoted: the row's whole text
    std::string lua;
};

struct Icons {
    std::string pak, prefix, suffix;
};

struct Manifest {
    std::string game, exe, engine, script;
    std::string supportVersion, requiredMenu, theme, translations, build;
    std::string define, ready;
    std::vector<Line> holds, calls, shows;
    std::string gold;
    std::string carried, catalog, give, remove;
    std::optional<Icons> icons;
    std::map<std::string, std::string> descriptions; // row text -> its explanation

    bool inventory() const { return !carried.empty(); }
};

// nullopt with `error` ("line 4: ...") when the text is not a CryEngine manifest this menu can use.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// `lua` with each {name} replaced by its value (a key, a count).
std::string fill(std::string lua, const std::map<std::string, std::string>& values);

} // namespace xm::cry
