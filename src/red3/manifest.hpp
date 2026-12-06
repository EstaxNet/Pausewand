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
//                                       on/off command ("god()"), one given {on} as true or false ("ShowAllFT({on})"),
//                                       or a command for on and one for off, split at the last " / " ("addfact('x') /
//                                       removefact('x')"), each maybe several separated by "; "; the last two given the
//                                       menu's state at start, off too, given again (on or off) after the engine
//                                       stalled (a load), and after a game's own on/off command of their page. A command
//                                       without {on} holding " / " is read as on / off: a division needs {on}; "; "
//                                       always separates two commands, even in quotes
//     worldtoggle <label> <command>     a toggle line's switch, on the World page
//     gold <command>                    adds {count} money: the Player page's Gold to add ("addmoney({count})")
//     amount <label> <default> <command>   an amount typed on the Player page, run with {count} at each Enter
//     describe <row text> <line>        an explanation under that row
//
// The Add items page (itembundle, itemfiles, texts and give together), read from the game's own files at start:
//     itembundle <path>                 a bundle holding item definitions, from the executable's folder (several)
//     itemfiles <part>                  the definitions' files: the bundles' XML files whose name holds it (several:
//                                       an item defined again keeps the definition of the first line that has it)
//     texts <path>                      the texts file, {language} replaced by the menu's language (or its textlanguage)
//     textlanguage <menu> <file>        the texts file's name for a menu language ("ja jp")
//     group <category> <Group>          the page's group of a category of items; others go to Miscellaneous
//     hide <tag>                        the items with this tag are not offered (quest items...)
//     give <command>                    adds {count} of the item {key} ("additem('{key}',{count})")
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
    std::vector<std::string> itemBundles, itemFiles, hiddenTags;
    std::string texts, give;
    std::map<std::string, std::string> textLanguages, groups;
    std::vector<Line> calls, worldCalls, toggles, worldToggles, amounts;
    std::map<std::string, std::string> descriptions;

    bool catalog() const { return !itemBundles.empty() && !itemFiles.empty() && !texts.empty() && !give.empty(); }
};

std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The command with each {name} replaced by its value.
std::string fill(std::string command, const std::map<std::string, std::string>& values);

// A toggle line's command for that state: its part before " / " for on and after it for off, or {on} given true or
// false; a game's own on/off command as it is.
std::string toggleCommand(const std::string& command, bool on);
// A command's parts separated by "; ", run one after the other ("removefact('x'); addfact('x')").
std::vector<std::string> commands(const std::string& text);
// Whether a toggle line sets the state it is given (a {on}, or an on and an off command), rather than flipping it.
bool setsState(const std::string& command);

} // namespace xm::red3
