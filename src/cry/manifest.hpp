// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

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
//     title <Lua>                       true while the game shows its title screen (no game started, none loading):
//                                       Pausewand's logo shown there, the menu and its shortcuts waiting for a game
//     holddrawing playing               nothing of the menu drawn (it does not open either) until the playing line is
//                                       true: for a game where a first drawing before then leaves it unseen
//     playing <Lua>                     true once the save's loading is over and the world runs: the overlay waits for
//                                       it (without it, ready is enough); a number instead of true: another one gives a
//                                       pick=weather choice again (the game's clock by slices: it draws its own)
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> [world] <label> [options] <Lua>.
//
//     hold [pausewand] <label> <Lua>    a switch "Infinite <label>" (a quoted label: its whole text); the Lua runs four
//                                       times a second while it is on; with pausewand, on the menu's own page
//     hold <label> near=<metres> loot=<ground|bodies|plants|chests> [+owned] [+quest] [types=<group>,...] [grades=<name>,...]
//          [combat=<Lua>] [full=<Lua>] <Lua> / <Lua>
//                                       a line of the Auto loot page instead (Loot): what lies there, then the taking
//     button [world] <label> [pick=time|weather|season] <Lua>   a button, on the Player page or the World page; with
//                                       pick=, one option of that choice row instead (the time of day, the weather):
//                                       done once the choice stays on it a moment (modules/common/action_choice)
//     show <label> <Lua>                a value shown (and pinnable), read once a second
//     paramswitch <label> <key>=<value>...   a switch giving the engine's RPG parameters (its rpg_param table's keys)
//                                       these values while on, their own back when off
//     parammultiplier <label> <factors> <key>|/<key>...   a choice (factors "1,2,3,5,10", the first 1) multiplying
//                                       the engine's RPG parameters (a "/" key divided) by the one chosen: the game's
//                                       own values times it; 1 gives them back; 0 (not with a "/" key) sets them to 0
//     choice <label> factors=<factors> +lua <Lua>   the same choice, for what no parameter tells: the Lua runs with
//                                       {factor} four times a second, as a hold line's, while the factor is not 1
//     levels <most> <page title>        a page of its own for the level lines, their sliders from 0 to <most>
//     level <label> <Lua>               a slider on that page: the Lua runs with {level} nil to read, a number to set
//                                       it, and answers the level after, "<level>" or "<level>\t<title>" (the row's
//                                       text, in the player's language), nil for one the character lacks (no row)
//     gold <Lua>                        adds {count} money: the Player page's money buttons
//     base <name> +code <signature>     a place in the game's own code, found by its bytes (memory/manifest)
//     patch pausewand <label> <base>[+<hex>] <hex byte>...
//                                       a switch of the menu's own page: those bytes written there while on, the game's
//                                       own given back when off (what it does before any save: its first screens)
//     describe <row text> <line>        an explanation under that row
//     section <title> <row text>...  those rows under a heading the player opens and closes, on the page they
//                                    are on (a title again adds rows; rows no section names: under "Other")
//
// World page (each optional; position and teleport together):
//     speed <Lua>                       sets the game's speed to {speed} (0.25 to 4): the Game speed choice
//     position <Lua>                    where the character stands: "x y z map", map a word
//     teleport <Lua>                    moves the character to {x} {y} {z}: saved positions, the last point
//     switch [world] <label> <Lua>      a switch, on the Player page (the hero's own: invisibility...) or this one (a
//                                       quoted label: its whole text); the Lua runs with {on} true or false when it
//                                       changes, and again after each load while it is on
//     switch [world] <label> +console <on command> / <off command>   a switch running one of the game's console
//                                       commands, cheat-protected ones too (the engine's dev mode on while it runs):
//                                       the first when switched on (again after each load), the second when off
//     switch [world] <label> +object <class> <hex>=<n>   a switch holding a number (64 bits) at that offset of the one
//                                       object of that class (its RTTI name, "C_Table@module@game") the engine's library
//                                       keeps: a table's count of rows at 0, the table empty; its own given back when off
//     switch [world] <label> +flag <class> <ask>/<set> <Lua>   a switch raising a flag the game's Lua can only ask about:
//                                       the Lua asks (it ends in the function at `ask`, hexadecimal, in that class's
//                                       virtual table), the one at `set` is then called for the same flag and owner
//     button world <label> +place <Lua>  a button moving the character to the place its Lua returns, "x y z map" as the
//                                       position line does (nothing: none now), as to a saved position
//     button world <label> +console <console command>   a button running one of the game's console commands,
//                                       cheat-protected ones too (the engine's dev mode on while it runs)
//
// The Summon page:
//     summon <group> <title> [picture=<dds>] <class> <soul>     a creature (group and title: a word, or quoted),
//                                       made where the player looks as the engine's spawners make theirs (its own AI);
//                                       its picture, a DDS in the pictures line's pak
//
// The Pausewand page's Field of view (both or neither):
//     fov <Lua>                         the view's degrees, as the game has them now
//     setfov <Lua>                      sets them to {degrees}
//
// The Overlay page (marks need the camera line):
//     camera <Lua>                      the view: "x y z  fx fy fz  ux uy uz  fov", its place, the direction it looks,
//                                       its up, and its vertical field of view in radians
//     overlayhide [object=<class>+<hex>] <Lua>   true while nothing may be drawn over the game (its photo mode, its
//                                       pauses); with object=, also while the number (64 bits) at that offset of the
//                                       engine's one object of that class is not 0 (a film playing, which no Lua tells)
//     freecamera [keys=<pak>:<file> saved=<file>] <Lua> / <Lua>   the World page's Free camera (needs the camera
//                                       line, its start): the first Lua puts the view at {x} {y} {z} looking along
//                                       {dx} {dy} {dz}, about 60 times a second while it is on; the second gives the game
//                                       its own camera back. keys: the game's default bindings (its superactions file in
//                                       a pak, relative to the executable); saved: the player's own, a profile file under
//                                       Saved Games holding them in its keybinds_settings attribute. Without them, keys
//                                       by position
//     fly <Lua> / <Lua>                 the World page's Fly (needs the position, teleport and camera lines): the first
//                                       Lua when it takes off (collisions off), the second when it lands; meanwhile the
//                                       character is put by the teleport line where the movement keys take it, along
//                                       the view (the freecamera line's keys, jump up, crouch down, sprint faster)
//     mark <label> icon=<icon> <Lua>    one switch: the points around the player within {range} metres (and worth
//                                       {minimum} or more, when named: the page's Minimum value), one per line,
//                                       "x y z", then by tabs its title, its flags (s: theft, l: locked, h: an enemy,
//                                       in red and for the threat alert, t: a treasure, for the detector) and the
//                                       thing's own id (with it, the session summary counts a point gone while near;
//                                       tostring(e.__this): the mark also follows it at each frame),
//                                       then an enemy's bars, 0 to 1: its health, and what is left before it staggers;
//                                       icon: chest, gem, sword, swords, leaf, bag, scales, or another word for a ring
//
// Inventory (all four, or none):
//     carried <Lua>                     what the player carries: one item per line, fields split by tabs:
//                                       key, title, group, quantity, description, icon
//     catalog <Lua>                     every item that can be added, same fields (quantity ignored)
//     give <Lua>                        adds {count} of the item {key}
//     remove <Lua>                      removes {count} of the carried item {key}
//     worldmap <label> level=<name> tiles=<pak>:<file with {n}> grid=<columns>x<rows> [first=<n>] tile=<pixels>
//              affine=<a>,<b>,<c>,<d>,<e>,<f> [places=<pak>:<file>,...] [labels=<pak>:<file>] [texts=<pak>:<file>,...]
//                                       a layer of the Map tab (see WorldMap)
//     map things <label> icon=<icon> [+done] <Lua>
//                                       after the worldmap lines: what the game lists in the level it runs (MapThings)
//     map pins types=<pak>:<file> names=<key prefix>
//                                       after the worldmap lines: the level files' other places, by the game's own types (MapPins)
//     map states <module>+<offset> list=<o>,<o> item=<o> place=<o>,<o> state=<o>
//                                       after it: whether the player knows each, read in memory (MapPins::States; hex)
//     map pin <label> types=<key>,... icon=<icon>
//                                       after it: those whose type's label key is <prefix><key>, on every layer, as one kind
//     pictures <pak> <prefix> <suffix>  the items' pictures: <icon> is the file <prefix><icon><suffix> of that pak of the game's
//                                       folder (a zip of DDS files, BC7 or uncompressed)
//
// A line starting with a space or a tab continues the line before it (a newline between them), so that Lua longer
// than a line stays readable. A label with spaces is quoted.

#include "core/manifest_syntax.hpp"
#include "memory/manifest.hpp"

#include <array>
#include <map>
#include <optional>
#include <span>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace xm::cry {

// A number (64 bits) of the engine's one object of a class: the class by its RTTI name, the number's place in it (bytes).
struct ObjectNumber {
    std::string name;
    std::uint32_t offset = 0;
};

// A hold line's loot=: the Auto loot page takes what the first Lua lists of what lies within {range} metres (LootRow, one
// per line), the player's choices letting it through: the second runs with {items}, their ids quoted and split by commas,
// and returns how many it took.
struct Loot {
    std::size_t source = 0;  // xm::loot::kSources' index
    float within = 0;        // near=: the distance at first, in metres
    bool owned = false, quest = false; // the list tells what is someone's (+owned), what is a quest's (+quest)
    std::vector<std::string> types, grades; // the catalog's groups, '_' for a space; the qualities' names, the lowest first
    std::string combat, full; // Lua without spaces, true in a fight, true while too much is carried; "" not told
    std::string load, limit;  // the same: the weight carried and the most without being overloaded, numbers; "" not told
    std::string take;
};

// One item a loot= line's Lua lists: "<id>\t<key>\t<flags>\t<quality>\t<how many are carried>\t<how many lie there>": its key in the catalog (or one of types=, for what
// the catalog lacks: money), flags s for a theft and q for a quest's, its quality from 1 (nothing: none);
// the last two may be left out.
struct LootRow {
    std::string id, key;
    bool theft = false, quest = false;
    std::optional<int> quality;
    int carried = 0, count = 1;
};
std::vector<LootRow> lootRows(std::string_view text);

struct Line {
    std::string label;
    bool whole = false; // the label was quoted: the row's whole text
    std::string lua;
    bool onPlayerPage = false; // a switch line without world: on the Player page
    bool pausewand = false;    // a hold line on the menu's own page
    bool place = false; // a button +place: its Lua returns where the character goes, as the position line does
    std::string pick; // a button's pick= (time, weather, season): one option of that action choice rather than a row
    bool console = false;      // a switch +console: `lua` and `off` are console commands, run with the dev mode on
    std::string off;           // a switch +console's command when switched off
    // A switch +object: that number of the engine's, held at `value` while on.
    struct Object : ObjectNumber {
        std::uint64_t value = 0;
    };
    std::optional<Object> object;
    // A switch +flag: `lua` asks for a flag, through the function at `ask` in the virtual table of that class (bytes);
    // the one at `set` raises or lowers it.
    struct Flag {
        std::string name;
        std::uint32_t ask = 0, set = 0;
    };
    std::optional<Flag> flag;
    std::optional<Loot> loot; // a hold's loot=: a line of the Auto loot page, not a switch
    // A hold's view= and head=: while on, the game's view goes out of the character's eyes, where the Lua says, asked at
    // each game update with the place of the game's own view, {x} {y} {z}: "back right up ahead" in metres
    // (modules/common/third_person.hpp), or nothing for the game's own.
    struct View {
        std::string built;            // the base line of the function that builds a camera, its one argument
        ObjectNumber camera;          // the class of the game's views, and where they hold their camera
        std::string headShown;        // the base line of the function showing the character's head: character, hidden, a byte
        std::uint32_t headHidden = 0; // in the character, what that function was last given: hidden, then the byte
        // eyes=: the game's own view while the number (32 bits) at this place, from a base line, is not 0: what the Lua
        // cannot tell (the minigames running).
        std::optional<memory::Place> eyes;
        std::optional<std::uint32_t> aiming; // aim=: and while this byte of the character is not 0, he aims
    };
    std::optional<View> view;
};

struct Mark : syntax::MarkSide { // +hostile is said point by point instead (its flag h)
    std::string label;
    bool whole = false;
    std::string icon, lua;
    std::vector<std::string> pins; // instead of a Lua: the map pin lines (their labels) whose places not discovered yet are marked
};

// A Player page switch that gives the engine's RPG parameters (its rpg_param table's keys) values of its own while on,
// as a table mod gives them at start, and their own back when off.
struct ParamSwitch {
    std::string label;
    bool whole = false;
    std::vector<std::pair<std::string, float>> values; // key, value
};

// A Player page choice multiplying the engine's RPG parameters by the factor chosen (the game's own values times it, or
// divided by it: a distance between two awards), the first factor, 1, giving them back.
struct ParamMultiplier {
    std::string label;
    bool pausewand = false; // on the menu's own page
    std::vector<float> factors;
    std::vector<std::pair<std::string, bool>> keys; // key, divided
    std::string lua; // +lua: no key, this run with {factor} four times a second while the factor is not 1
};

// A Player page switch keeping native timed effects from running out (a potion's): from a static pointer in a
// module (<module>+<offset> -> the manager), a std::unordered_map's node list (the head at list=, each node's object at
// item=), the objects whose owner (two offsets: owner=<object field>,<owner's id field>) holds the id the `whose` Lua
// gives (its last hexadecimal number) and whose kind (kind=<object field>,<int field>=<value>) is that value have their
// elapsed time (elapsed=, a double) kept at 0 while their duration (duration=, a double) is above it. Nothing given
// back when off: the effects run on from there.
//     timerhold <label> <module>+<offset> list=<o> item=<o> owner=<o>,<o> kind=<o>,<o>=<n> elapsed=<o> duration=<o> whose <Lua>
struct TimerHold {
    std::string label;
    bool whole = false;
    std::string module;
    std::uint32_t offset = 0, list = 0, item = 0, ownerAt = 0, ownerId = 0, kindAt = 0, kindField = 0, elapsed = 0, duration = 0;
    std::int32_t kind = 0;
    std::string whose; // Lua giving the owner's id
};

// A Player page switch drawing a crosshair at the screen's centre while its Lua returns true (a bow drawn), asked a few
// times a second: crosshair <label> <Lua>. Needs mark lines (the Overlay page draws it).
struct Crosshair {
    std::string label;
    bool whole = false;
    std::string lua;
};

// A creature the Summon page makes, as the engine's own spawners do: its group ("Beasts"), its title, its entity class
// ("Wolf", "NPC"), its soul's GUID, and its picture (a DDS's path in the pictures line's pak; "" for none).
struct Summon {
    std::string group, title, entityClass, soul, picture;
};

struct Icons {
    std::string pak, prefix, suffix;
};

// A layer of the Map tab: the game's map, tiles in a pak (relative to the executable's folder), {n} the tile's number
// (first, 0 unless first=, plus the row from the top times columns, plus the column), each `tile` pixels square; for the level the position line names
// (`level`); a place lands at the first level's pixel (a x + b y + c, d x + e y + f) from the bottom left. The fast
// travel points of the level's files (places=<pak>:<file>[,<file>...], their POI objects; a file ending in * stands for
// every one starting so) on it, named through a labels table and the game's texts (texts=, files listed the same way;
// {language}: the language's name, French...).
struct WorldMap {
    std::string label, level;
    std::string pak, tiles;
    int columns = 1, rows = 1, tile = 0, first = 0;
    std::array<double, 6> affine{};
    std::string placesPak, placesFile;
    std::string labelsPak, labelsFile;
    std::string textsPak, textsFile;
};

// The level files' other POI objects (map pins, map pin), on every layer: each one's type found in a table of the game
// (its rows' poi_type_id and label: the text key of its name), shown when a line names that key after the prefix.
struct MapPins {
    // Where the game keeps the places it runs and whether the player knows each (map states), for the build it was found
    // on: the pointer at `module` + `offset`, then at `manager` in it, then at `list` in that one: a circular list, each
    // node its next one first, then at `item` the place's object; in it at `shape` a pointer to its coordinates (three
    // floats, at `place`), and at `state` a whole number: 0 unknown, 1 shown on the map, 2 discovered.
    struct States {
        std::string module;
        std::uint32_t offset = 0, manager = 0, list = 0, item = 0, shape = 0, place = 0, state = 0;
    };
    std::string typesPak, typesFile, names; // the table; its label keys' prefix ("ui_mapkey_")
    std::vector<syntax::PinKind> kinds;     // their types: label keys without the prefix, in any case
    std::optional<States> states;
};

// Things of the level the game itself lists for the Map tab (map things): the Lua giving one per line, "x y z", then by
// tabs its title (empty for the line's label) and "done" once it is over (a chest emptied).
struct MapThings {
    std::string label, icon, lua;
    bool ends = false; // +done: they say it, leave the map then and count in the kind's progress
};

struct Manifest : syntax::ManifestHeader {
    std::string script;
    std::string define, ready, playing, title;
    std::string holdDrawing; // "playing": the menu draws nothing until the playing line is true
    std::vector<Line> holds, calls, shows, switches, worldCalls, commands, levels;
    int levelMost = 0;
    std::string levelPage;
    std::string gold;
    std::string currency; // `currency <word>`: the money's name, "" for gold
    std::string speed, position, teleport;
    std::string fov, setFov;
    std::string camera, overlayHide;
    std::optional<ObjectNumber> overlayHideObject; // overlayhide's object=: hidden while it is not 0
    std::string freeCamera; // `freecamera <place> / <back>`: the Lua that puts the view somewhere, then the one giving it back
    std::string freeCameraKeys, freeCameraSaved; // its keys= ("<pak>:<file>") and saved= options, "" without
    std::string fly; // `fly <take off> / <land>`
    std::vector<Mark> marks;
    std::vector<Summon> summons;
    std::vector<ParamSwitch> paramSwitches;
    std::vector<TimerHold> timerHolds;
    std::vector<Crosshair> crosshairs;
    std::vector<ParamMultiplier> paramMultipliers;
    std::string carried, catalog, give, remove;
    std::optional<Icons> icons;
    std::vector<WorldMap> worldMaps; // worldmap lines: the Map tab's layers
    std::optional<MapPins> mapPins;  // the map pins line and its map pin lines
    std::vector<MapThings> mapThings; // map things lines
    memory::StartPatches startPatches; // base and patch lines: the menu's own page's switches

    bool inventory() const { return !carried.empty(); }
};

// A level line's answer: its level and the title it gave ("" when none); nullopt for nil or anything else.
std::optional<std::pair<int, std::string>> parseLevel(std::string_view text);

// nullopt with `error` ("line 4: ...") when the text is not a CryEngine manifest this menu can use.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// A mark line's answer, one row of it: "x y z", title, flags, id, bars, split by tabs; empty for those missing.
inline constexpr std::size_t kMarkFields = 5;
std::array<std::string, kMarkFields> markFields(std::string_view row);

// The last hexadecimal number of a text ("userdata: 05000000000005FE", what tostring gives for a native object), 0 when none.
std::uint64_t lastHex(std::string_view text);

// Among an entity's first members, the first float of its place, `place` as the game just said it: the last column of its
// world matrix (three rows of four), wherever this game's version keeps it.
inline constexpr std::size_t kMatrixRow = 4; // floats
std::optional<std::size_t> placeAmong(std::span<const float> members, const std::array<double, 3>& place);

// Where a position line says the character stands: "x y z map" (the map a word); nullopt for anything else.
struct Place {
    double x = 0, y = 0, z = 0;
    std::string map;
};
std::optional<Place> parsePlace(std::string_view text);

// The view as a camera line says it; nullopt for anything else.
struct View {
    double place[3], ahead[3], up[3], fov;
};
std::optional<View> parseView(std::string_view text);

// The keyboard keys bound to each superaction (CryEngine's names: "e", "space", "lshift"), from the game's defaults (its
// superactions file) and the player's own (a keybinds_settings value, XML entities already decoded: what it names
// replaces the defaults of that superaction).
std::map<std::string, std::vector<std::string>> keybinds(std::string_view defaults, std::string_view own);

// The player's own bindings in a profile file's text: its keybinds_settings attribute, its XML entities decoded (what
// keybinds takes as `own`); "" without one.
std::string profileKeybinds(std::string_view profile);

// A CryEngine key name's place on the keyboard: its scan code (the same key on QWERTY and AZERTY), 0 for one not known.
unsigned keyScanCode(std::string_view name);

} // namespace xm::cry
