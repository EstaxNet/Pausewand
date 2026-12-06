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
//     freecamera <method> <place getter> <state getter>   the World page's Free camera: the engine's own, turned
//                                       on and off by the game's object's native method (its one parameter a bool,
//                                       "EnableFreeCamera"), moved by the module from the keyboard and mouse through the
//                                       object the place getter reads ("GetFreeCameraPosition"); the state getter's flag
//                                       ("IsFreeCameraEnabled") tells when the game turned it off itself; with root
//     bindings <path>                   the player's own keys, the file under their Documents folder ("My Game/
//                                       input.settings"): the free camera moves with them (else keys by position)
//     gold <command>                    adds {count} money: the Player page's Gold to add ("addmoney({count})")
//     speed <command>                   sets the game's speed to {speed}: the World page's Game speed ("slow({speed})")
//     summon <command>                  brings {count} of the creature {alias}: the Summon page ("spawn('{alias}',{count})")
//     creature <group> <name key> <alias>   a creature the Summon page offers, its name in the game's texts (with texts)
//     amount <label> <default> <command>   an amount typed on the Player page, run with {count} at each Enter
//
// Values read from the game's objects (red3/objects), shown at the top of the Player page:
//     root <C++ class>                  the game's object, where each path starts ("CR4Game")
//     show <label> <path>[ + <path>]    a value: property names from it ("player.levelManager.level"), the last one
//                                       maybe "<name>:<hex>" (the int at that offset in its array), or the path of an
//                                       inventory then "#<item>" (that item's quantity in it)
//     items <array> <size> <name> <quantity>   an inventory's items (hexadecimal): the (pointer, count) array's offset
//                                       in the component, an item's size, its name's and quantity's offsets in it
//     inventory <path>                  the Inventory page: what the inventory component there holds (with items),
//                                       named from the Add items catalog, more of each given by the give line
//     position <path>                   where the character stands: a property holding a pointer to its x, y, z floats
//     world <path>                      the world object, a resource: its file's name tells the map of a position
//     teleport <command>                moves the character to {x} {y} {z} ("tptopos({x},{y},{z})"); the three lines
//                                       together give the World page's saved positions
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

// A creature the Summon page offers: its group there, the key of its name in the game's texts, its resource alias.
struct Creature {
    std::string group, nameKey, alias;
};

// An inventory's items, in the component's C++ part (no property names them): offsets, in bytes.
struct ItemLayout {
    unsigned array = 0, size = 0, name = 0, quantity = 0;
};

struct Manifest {
    std::string game, exe, engine, supportVersion, theme, translations, build, requiredMenu, gold, speed, summon, root, position, world, teleport, inventory, freeCamera, freeCameraGetter, freeCameraState, bindings;
    std::vector<Creature> creatures;
    std::vector<std::string> itemBundles, itemFiles, hiddenTags;
    std::string texts, give;
    std::map<std::string, std::string> textLanguages, groups;
    std::vector<Line> calls, worldCalls, toggles, worldToggles, amounts, shows;
    ItemLayout items;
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
