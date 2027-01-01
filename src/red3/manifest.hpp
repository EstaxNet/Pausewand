// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest of a REDengine 3 game: what its menu holds, written as the game's own console commands (its scripts' exec
// functions, red3/console), "addmoney(1000)".
//
//     game My Game
//     exe MyGame.exe
//     engine redengine3
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> [world] <label> [options] <command>.
//
//     button [world] <label> <command>  a button on the Player page, or the World page (several commands: separated by
//                                       "; ", one frame)
//     switch [world] <label> [state=<path>&<hex bits>] [+again] <command>
//                                       a switch on the Player page, or the World page; the command runs at each change: a game's own
//                                       on/off command ("god()"), one given {on} as true or false ("ShowAllFT({on})"),
//                                       or a command for on and one for off, split at the last " / " ("addfact('x') /
//                                       removefact('x')"), each maybe several separated by "; "; the last two given the
//                                       menu's state at start, off too, given again (on or off) after the engine
//                                       stalled (a load), and after a game's own on/off command of their page. A command
//                                       without {on} holding " / " is read as on / off: a division needs {on}; "; "
//                                       always separates two commands, even in quotes
//     freecamera <method> <place getter> <state getter>   the World page's Free camera: the engine's own, turned
//                                       on and off by the game's object's native method (its one parameter a bool,
//                                       "EnableFreeCamera"), moved by the module from the keyboard and mouse through the
//                                       object the place getter reads ("GetFreeCameraPosition"); the state getter's flag
//                                       ("IsFreeCameraEnabled") tells when the game turned it off itself; with root
//
// The Overlay page (marks need the camera line):
//     camera <world> <getter> <place> <angles> <fov>   the game's camera: the world object's path ("activeWorld"),
//                                       its getter of the camera director ("GetCameraDirector"), and the director's
//                                       offsets of its place, angles and field of view, in hexadecimal
//     mark <label> icon=<icon> [+hostile|+neutral|+friend] [+treasure] <array>   one switch: the things an array property holds
//                                       ("player.hostileEnemies"), marked where they stand; +hostile an enemy (red, the
//                                       threat alert), +neutral and +friend the others (syntax::MarkSide), +treasure
//                                       the detector's; icon as the CryEngine module's (chest...)
//     mark <label> icon=<icon> [flags] <Class>[,<Class>...] [if|unless <condition>]   the stored entities of those classes
//                                       (with storage), maybe only those meeting it: a bool property ("isEmpty"), an
//                                       enumeration's among some values ("groupKind=1,3"), or an inventory's path
//                                       then "#*" (it holds something: "inv#*", with items)
//     storage <member> <elements> <count> <size>   the game object's storage of gameplay entities (hexadecimal)
//     health <manager> <stats> <kind> <size> <current> <most> <kind at> [posture=<kind>@<property>]   the enemies' health bars over their markers
//                                       (the +hostile lines' things): their manager's path, its array of stats and the property
//                                       naming the health's kind; the stats' size and offsets, in hexadecimal;
//                                       posture= another stat's kind, a thinner bar under it,
//                                       for those whose int property of that name is 1 only (people, not beasts)
//     hold <label> <path> <0|1|int:<n>|float:<x>> [<path> <value>]...   a switch on the Player page keeping a bool
//                                       property (one byte written), or an int or float one (four), at that value
//                                       while on; several pairs: each property, one switch
//                                       (written again a few times a second: a load remakes it); the game's own given
//                                       back when off ("player.isGameplayVisible 0"; with root)
//     holdeach <label> <array> [if <bool property>] <field>=<field>   a switch on the Player page keeping, in each object
//                                       of an array, a float property at another of its own (with root)
//     holdeach <label> [near=<metres>] <array, or classes [if|unless <condition>]> <Method>([arguments])[; ...]
//                                       the same, calling script methods on each thing newly there (a mark line's things)
//     choice <label> factors=<factors> <path>...   a choice on the Player page (factors "1,2,3,5,10", the first 1)
//                                       multiplying float properties by the one chosen: the game's own values times
//                                       it, given again after a load; 1 gives them back (with root)
//     title <condition>...              the game's title screen: every condition true (a native getter of the game's
//                                       object "IsActive()", a bool property's path, or a chain of native getters and
//                                       the class there "GetGuiManager().GetRootMenu()=CR4CommonMainMenu*", "*" a
//                                       name's beginning; "!" before one to negate);
//                                       Pausewand's logo is shown there, the menu and its shortcuts wait for a game
//     overlayhide <flag>               nothing drawn while it is true (several lines: any): a native getter of the game's
//                                       object, "GetPhotomodeEnabled()", or a bool property's path, "isDialogOrCutscenePlaying"
//     bindings <path>                   the player's own keys, the file under their Documents folder ("My Game/
//                                       input.settings"): the free camera moves with them (else keys by position)
//     gold <command>                    adds {count} money: the Player page's Gold to add ("addmoney({count})")
//     speed <command>                   sets the game's speed to {speed}: the World page's Game speed ("slow({speed})"),
//                                       then maybe " / <Method>(<name>)": the native method run instead for the game's
//                                       own speed, taking that name's scale off (one left at 1 can hide the game's own)
//     summoner <command>                brings {count} of the creature {alias}: the Summon page ("spawn('{alias}',{count})")
//     summon <group> <name key> [picture=<texture>] <alias>     a creature the Summon page offers, its name in the
//                                       game's texts (with texts), its picture in the texture cache (with pictures:
//                                       "textures\journal\...")
//     amount <label> default=<amount> <command>   an amount typed on the Player page, run with {count} at each Enter
//     choice [world] <label> factors=<factors> base=<number> [+divide] <command>   a choice on the Player page, or the World
//                                       page, among factors ("1,0.5,0.333", the first 1, each above 0) running the command
//                                       with {value}: the base (the game's own, above 0) times the factor chosen, or divided
//                                       by it with +divide ("TM({value})"); given when chosen and again after the engine
//                                       stalled (a load), ×1 given back once another was given, never before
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
//     base <name> +code <signature>     a place in the game's own code, found by its bytes (memory/manifest)
//     patch pausewand <label> <base>[+<hex>] <hex byte>...
//                                       a switch of the menu's own page: those bytes written there while on, the game's
//                                       own given back when off (what it does before any save: its first screens)
//     describe <row text> <line>        an explanation under that row
//     section <title> <row text>...  those rows under a heading the player opens and closes, on the page they
//                                    are on (a title again adds rows; rows no section names: under "Other")
//
// The Add items page (itembundle, itemfiles, texts and give together), read from the game's own files at start:
//     itembundle <path>                 a bundle holding item definitions, from the executable's folder (several)
//     itemfiles <part>                  the definitions' files: the bundles' XML files whose name holds it (several:
//                                       an item defined again keeps the definition of the first line that has it)
//     texts <path>                      the texts file, {language} replaced by the menu's language (or its textlanguage)
//     textlanguage <menu> <file>        the texts file's name for a menu language ("ja jp")
//     group <category> <Group>          the page's group of a category of items; others go to Miscellaneous
//     worldmap <label> world=<name> size=<metres> levels=<lowest>-<highest> tile=<pixels> <cache> <prefix>
//         [pins=<bundle>:<file> travel=<kind>,... names=<key prefix>]
//                                       a layer of the Map tab (see WorldMap), the cache and bundle from the
//                                       executable's folder; the pins its places, gone to by the teleport line
//     map pins system=<getter> known=<method>,... done=<method>,... [placed=<count getter>,<area getter>]
//                                       after the worldmap lines: where the game keeps its pins' state (see MapPins);
//                                       placed: the pins the player placed, on the overlay ("Map marker")
//     map pin <label> types=<kind>,... icon=<icon> [+done]
//                                       after it: the pins of those kinds, on every layer, as one kind of place;
//                                       +done: they end once done, then leave the map and count in its progress
//     pictures <cache> <part>           the items' pictures: the texture cache (from the executable's folder) holding
//                                       them, each under its item's icon path after <part> ("gui_new\")
//     exclude <tag>                     the items with this tag are not offered (quest items...)
//     give <command>                    adds {count} of the item {key} ("additem('{key}',{count})")
//     remove <command>                  takes away the item {key} on the Inventory page (with inventory): {count} at
//                                       once, or one each time when it has no {count} ("removeitem('{key}')", run as
//                                       many times, in the same frame; several commands separated by "; "); never more than is carried
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/manifest_syntax.hpp"
#include "memory/manifest.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::red3 {

// A native method of the game's object, given one name; none without a method.
struct NativeCall {
    std::string method, name;
};

struct Line {
    std::string label;
    std::string command;
    std::string amount; // an amount line's default
    std::string pick;   // a button's pick= (syntax::knownPick): one option of that choice row rather than a row
    std::string state;  // a switch's state= path: where the game holds what its own on/off command flips
    unsigned mask = 0;  // and the bits of it that are on; 0 without
    bool again = false; // a switch's +again: its on command given again every few seconds, the game may undo it
};

// A creature the Summon page offers: its group there, the key of its name in the game's texts, its resource alias.
struct Creature {
    std::string group, nameKey, alias;
    std::string picture; // in the texture cache, as the pictures line indexes it; "" without
};

// The game's camera, through the world object's camera director: the world's path, the getter whose member is the
// director, and where the director keeps its place (x, y, z), its angles (roll, pitch, yaw) and its field of view.
struct CameraLayout {
    std::string world, getter;
    unsigned place = 0, angles = 0, fov = 0;
};

// The game object's storage of gameplay entities: its member, then in the storage the elements' pointer, their count
// and an element's size (each starting with its entity).
struct StorageLayout {
    unsigned member = 0, elements = 0, count = 0, size = 0;
};

// An actor's health, for the enemies' bars on the Overlay page: its manager's property (a handle), the manager's array
// of stats and its property naming the stat that is the actor's health; each stat's size, and the offsets of its
// current value, its most (floats) and its kind (an int).
struct HealthLayout {
    std::string manager, stats, kind;
    unsigned size = 0, current = 0, most = 0, kindAt = 0;
    std::int32_t posture = -1;   // the kind of the stat drawn under the health (what is left before they give way); -1 none
    std::string postureIf;       // the int property at 1 on those it is drawn for
};

// A switch keeping a property of the game's objects at a value while on (written again at each pass: a load remakes
// the objects), the game's own given back when off: a bool's byte, or an int's or a float's four bytes.
struct HeldFlag {
    std::string label, path;
    std::uint32_t value = 0; // the bytes written, little-endian (a float's bits)
    std::uint8_t size = 1;   // 1 (a bool) or 4
    bool sameSwitch = false; // a further pair of the line before's: held by its switch
};

// A switch keeping, in each object an array of handles holds (player.effectManager.effects), a float property at
// another of its float properties (timeLeft at duration: an effect that never runs out), while on; only the objects
// whose bool property `when` is true when it names one. Nothing given back when off: the objects go on from there.
struct HeldEach {
    std::string label, array, when, field, from;
};

// A choice on the Player page multiplying float properties by the factor chosen: the game's own values times it, given
// again after a load; the first factor, 1, gives them back.
struct MultiplierLine {
    std::string label;
    std::vector<float> factors;
    std::vector<std::string> paths;
};

// A choice of factors running a command with {value}, the base times the factor chosen (divided by it with +divide);
// the first factor, 1, gives the game's own value, the base.
struct FactorLine {
    std::string label, command;
    float base = 0;
    std::vector<float> factors;
    bool divide = false, world = false;
};

inline constexpr std::string_view kAbilityPath = "ability:"; // a path's beginning: what an ability's definition gives
inline constexpr std::string_view kComponent = "component("; // a path's last name: "component(<class>):<hex>"

// The game's own value of a multiplied property (a choice's `path`): the first one seen (`own`), or what the game has
// written since (`now` not the `written` of the menu's) where no save holds the property. Elsewhere a load may give back
// a multiplied value: taken for the game's own, it would add up.
std::uint32_t ownValue(std::string_view path, std::optional<std::uint32_t> own, std::optional<std::uint32_t> written, std::uint32_t now);

// One switch of the Overlay page: its label, icon, whether its things are enemies (+hostile: red, the threat alert) or
// treasures (+treasure: the detector), and what it marks: an array's
// things (a path, "player.hostileEnemies"), or the stored entities of classes (comma-separated), maybe only those
// meeting a condition ("if inv#*", "if inv#tag:relic", "unless isEmpty").
struct MarkLine : syntax::MarkSide {
    std::string label, icon, array;
    bool treasure = false;
    std::vector<std::string> classes;
    std::string condition;  // a bool property, one of a few `values`, or with `holds` an inventory's path; empty: all of them
    std::vector<int> values; // "=<n>,<n>": those the property may hold (an enumeration's); none: true
    bool holds = false;     // "#*" or "#tag:<tag>": the inventory holds something, or an item having `tag`
    std::string tag;
    bool unless = false;
};

// A script method called on an object: its name and its arguments' texts, as the console takes them ("Shield(MyKind, 5)").
struct ScriptCall {
    std::string method;
    std::vector<std::string> arguments;
};

// A switch calling script methods, one after the other, on each of the things it names (as a mark line's: an array's, or
// the stored entities of classes) within `within` metres of the character, once each time one is newly there.
// With loot=, a line of the Auto loot page instead: what the player's choices let through is moved from the inventory at
// `from` of each thing to the character's (LootCalls), then the methods are called on the things something was taken from.
struct CallEach {
    // A property of a thing read as true or not: a bool, or with "#" a text or an array holding something; "!" negates.
    // One the thing lacks says nothing.
    struct Flag {
        std::string property;
        bool negate = false, counted = false;
    };
    MarkLine things; // its label the switch's; lines with the same one share it
    float within = 0; // 0: any distance (an array's things only)
    std::vector<ScriptCall> calls;
    std::optional<std::size_t> source; // loot=, one of loot::kSources
    std::string from;                  // the things' inventory, a property
    std::vector<Flag> owned, skipped;  // any of them true: it belongs to someone; it is left alone
};

// How auto loot goes through the game's scripts (the inventory line's options). Methods of an inventory, given an item.
struct LootCalls {
    ScriptCall take;             // moves an item: {to} the character's inventory, {item}, {count}
    std::string weight, quality; // a lot's weight (a float), an item's quality (an int, 1 the lowest)
    std::vector<std::string> grades, graded; // the qualities' names, the lowest first; the groups the quality limit is for
    std::vector<std::string> left, quest;    // the tags of the items always left; of a quest's
    std::string combat;                      // the flag saying the character fights
    struct Asked {                           // an object's path and its method; both empty: not told
        std::string of;
        ScriptCall call;
    };
    Asked full;        // whether the character carries too much, a bool
    Asked load, limit; // the weight carried and the most without being overloaded, floats: together, with full
    std::string unlimited; // the label of the switch that lifts that limit; "": none does
};

// An inventory's items, in the component's C++ part (no property names them): offsets, in bytes. The last three for auto
// loot: the item's own number, its category (a name) and its tags (an array of names); 0 without them.
struct ItemLayout {
    unsigned array = 0, size = 0, name = 0, quantity = 0, id = 0, category = 0, tags = 0;
};

// A layer of the Map tab: a world's map (the world line's name) in the texture cache, its tiles <prefix>level<L>\tile<x>x<y>.jpg
// for each level L from `lowest` to `highest` (2^L tiles each way, y up, `tile` pixels square), covering the world's
// square of `size` metres centred on its origin. With pins, the places of a map pins resource (`pinsFile` in the bundle
// `pinsBundle`) whose kind is one of `travel`, named by the text of `names` + the pin's entity name.
struct WorldMap {
    std::string label, world, cache, prefix;
    std::string pinsBundle, pinsFile, names;
    std::vector<std::string> travel;
    double size = 0;
    int lowest = 0, highest = 0, tile = 0;
};

// The map's pins beyond the travel ones (map pins, map pin): the kinds shown, and where their state is. The game object's
// native getter `system` gives its map manager; the manager's native methods asking whether a pin is known or done look
// its name up in a set of the manager's, read in place (objects::systemNames).
struct MapPins {
    using Kind = syntax::PinKind;
    std::string system;
    std::vector<std::string> known, done; // a pin known when in one of the sets, the same for done
    std::vector<std::string> placed;      // the getters of the player's own pins, their count and the area's; none: not on the overlay
    std::vector<Kind> kinds;
};

// hold pausewand <label> eyes=<bone>,<ahead>,<up> [hide=<category>,...] [still=<bool> turn=<Method>(...)] [unless=<flag>,...]:
// the world seen from the character's eyes while on, in a game seen from behind them.
struct EyesLine {
    std::string label;
    std::string bone;                // the head's, in the character's skeleton
    float ahead = 0, up = 0;         // cm from it to the eyes, along the look and across it
    std::vector<std::string> hidden; // the categories of the items worn that the character does not see ("head", "hair")
    std::string still;               // a bool property's path, true while the character stands still...
    std::optional<ScriptCall> turn;  // ...then the script method that makes them face {yaw}, in degrees; none: nothing does
    std::vector<std::string> filmed; // the game's view while one of these flags is true (a flag as the overlayhide line's)
};

struct Manifest : syntax::ManifestHeader {
    std::optional<EyesLine> eyes; // at most one
    std::vector<WorldMap> worldMaps; // worldmap lines: the Map tab's layers
    std::optional<MapPins> mapPins;  // the map pins line and its map pin lines
    std::string gold, speed, summon, root, position, world, teleport, inventory, freeCamera, freeCameraGetter, freeCameraState, bindings;
    NativeCall speedOwn; // the speed line's, for the game's own speed
    std::vector<Creature> creatures;
    std::vector<std::string> itemBundles, itemFiles, hiddenTags;
    std::string texts, give, remove;
    std::string iconCache, iconPart; // the pictures line: the texture cache, the part of its names an icon path follows
    std::map<std::string, std::string> textLanguages, groups;
    std::vector<Line> calls, worldCalls, toggles, worldToggles, amounts, shows;
    ItemLayout items;
    CameraLayout camera;
    StorageLayout storage;
    HealthLayout health;
    std::vector<std::string> overlayHides;
    std::vector<std::string> titleConditions; // the title line's: each "Getter()" or a path, "!" to negate
    std::vector<HeldFlag> heldFlags;
    std::vector<HeldEach> heldEaches;
    std::vector<CallEach> callEaches;
    std::optional<LootCalls> loot;
    std::vector<MultiplierLine> multipliers;
    std::vector<FactorLine> factorLines;
    std::vector<MarkLine> marks;
    memory::StartPatches startPatches; // base and patch lines: the menu's own page's switches

    bool catalog() const { return !itemBundles.empty() && !itemFiles.empty() && !texts.empty() && !give.empty(); }
};

std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// A switch line's command for that state: its part before " / " for on and after it for off, or {on} given true or
// false; a game's own on/off command as it is.
std::string toggleCommand(const std::string& command, bool on);
// A factor line's command for that factor: {value} the base times it, or divided by it.
std::string factorCommand(const FactorLine& line, float factor);
// A command's parts separated by "; ", run one after the other ("removefact('x'); addfact('x')").
std::vector<std::string> commands(const std::string& text);
// Whether a switch line sets the state it is given (a {on}, or an on and an off command), rather than flipping it.
bool setsState(const std::string& command);

} // namespace xm::red3
