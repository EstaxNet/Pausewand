#pragma once

// The manifest of a REDengine 3 game: what its menu holds, written as the game's own console commands (its scripts' exec
// functions, red3/console), "addmoney(1000)".
//
//     game My Game
//     exe MyGame.exe
//     engine redengine3
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
//     call <label> <command>            a button on the Player page
//     worldcall <label> <command>       a button on the World page
//     toggle <label> <command>          a switch on the Player page; the command runs at each change: a game's own
//                                       on/off command ("god()"), or one given {on} as true or false ("ShowAllFT({on})")
//     worldtoggle <label> <command>     a toggle line's switch, on the World page
//     gold <command>                    adds {count} money: the Player page's Gold to add ("addmoney({count})")
//     amount <label> <default> <command>   an amount typed on the Player page, run with {count} at each Enter
//     describe <row text> <line>        an explanation under that row
//
// A label with spaces is quoted. Lines starting with # are comments.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::red3 {

struct Line {
    std::string label;
    std::string command;
    std::string amount; // an amount line's default
};

struct Manifest {
    std::string game, exe, engine, supportVersion, theme, translations, build, requiredMenu, gold;
    std::vector<Line> calls, worldCalls, toggles, worldToggles, amounts;
    std::map<std::string, std::string> descriptions;
};

std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The command with each {name} replaced by its value.
std::string fill(std::string command, const std::map<std::string, std::string>& values);

} // namespace xm::red3
