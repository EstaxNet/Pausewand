// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest of a Chrome Engine game (C-Engine): the engine's own library exports its functions by name, so the kit asks
// it for the level, the camera, the characters and the ground; only what lives in the game's library (gamedll_*.dll) needs a
// signature.
//
//     game My Game
//     exe MyGame.exe
//     engine chrome
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
//     base <name> [disp=<n>] [next=<n>] [+code] <signature>   an address in the game's library, as the memory kit's base
//                                       line (memory/manifest): a global read by the code matched, the function a call
//                                       there goes to (disp=1 next=5: "E8 ?? ?? ?? ??..."), or with +code the match itself
//     hold [world] <label> [off=<n>] <place> <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>   a switch keeping that value there
//                                       while on, as the memory kit's hold line
//     hold pausewand <label> [call=<function> shown=<hex>] <place> <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>   on the
//                                       menu's own page, a choice between first person, the game's own, and third person,
//                                       in a game that has one it does not offer: that value kept there while it is chosen;
//                                       one line a value, all of one label. call=, on one of them: the base's function
//                                       changing the view: (the player's object, third person or not, true: as the player
//                                       asks); shown=: in the player's object, the byte where the game keeps what was asked
//                                       (with a position line)
//     patch [world|pausewand] <label> <base>[+<hex>] <hex byte>...   a switch writing those bytes into the game's code
//                                       while on, as the memory kit's patch line, without its flags
//     choice [world] <label> factors=<1,1.5,2...> [+bonus] <place>   a choice multiplying the float there, as the memory kit's
//                                       choice line. Hold lines of one label make one switch, patch lines too (never
//                                       a hold and a patch), choice lines one choice
//     choice [world] <label> factors=... rows=<hex>:<name>,<name>... <place> float@<hex>...   the same over an engine's list
//                                       at the place (rows of that many bytes, their name first): those floats of the rows
//                                       whose name starts with one of those (with a position line)
//     position <place>                  where the player's object lies ("Player 0": the one the global Player points at):
//                                       the World page's saved positions (with a teleport line), the Overlay, the summons
//     teleport <function>               the base's function moving the player's object: (object, its placement, true, no
//                                       entity, no callback, a reason)
//     summoner <function>               the base's function asking the game for a character: (the requests kept, its name,
//                                       a placement, 0)
//     summon <Group> <label> [picture=<name>] <character>[;<preset>;<value>...]   a tile of the Summon page: the character of
//                                       that name, with the presets given ("Guard;Scenario;General"); picture=: its picture,
//                                       named as the catalog's icons= and atlas= have them
//     mark <label> icon=<icon> class=<class>[/<hex>[:byte]][,<class>...] [health=<hex>[.<hex>...]/<hex>]
//          [rare=<hex>:<n>] [+hostile] [+treasure] [+shown] <text>[,<text>...] [unless <field>=<number>]   a switch of the Overlay page: the objects of those classes around
//                                       whose presets hold one of the texts (*: all), but those whose field is that number (a chest
//                                       emptied). class=, after a '/': how far from the script of one of that class lies the
//                                       engine's list of what it still holds, or with :byte a byte not 0 once nothing is left:
//                                       emptied, it is left out; by its byte, it stays so once seen emptied, until seen
//                                       filled from near or another load. health=: a character's health, the last offset of a path
//                                       from its script (30.8.10: +10 of what lies at +8 of...), and its most's after the '/'. +hostile: enemies
//                                       (health bars, the threat alert); an object is marked by the first line switched on
//                                       that takes it; +treasure: what the treasure detector looks for; +shown: only those the engine draws (it keeps
//                                       one picked up, no longer drawn); rare=: only those whose item (its number, that far from
//                                       their script) has this colour of rarity or a rarer one, by the catalog's colour=
//     kill <mark label> call=<hex>      the Player page's Kill nearby enemies: the characters of that +hostile mark line,
//                                       with a health=, within 40 m, by the game's function at that offset in the virtual
//                                       functions of what their health lies in
//     title <place>                     where the game keeps the session played: its title screen while that is null (the logo)
//     overlayhide <place> [+byte]       the Overlay page draws nothing while the number there is not 0 (the game's menus
//                                       open), four bytes, or that byte alone with +byte (a bool); as many lines as
//                                       there are such numbers
//     position hour=<function> day=<hex>/<hex> <place>   the button lines' hour: the base's function setting it, and where the
//                                       game's clock object lies; day=, the clock's day in it, then the day its last change
//                                       was made, put back to the first after a change (else the game counts a night gone by)
//     button [world] <label> [pick=time|weather] hour=<0-24>|weather=<name>   a button setting the time of day, or the weather
//                                       (foggy, clear, overcast, cloudy, rainy, stormy, or natural: the game's own again);
//                                       with pick=, one option of that choice row
//     button [world] <label> call=<hex> <place>   a button calling the function at that offset in the virtual functions of the
//                                       object at the place, with nothing else (the game's menus: its own function opens one)
//     button [world] <label> call=<function> with=<n> [ask=<function>] <place>   a button calling the base's function with the
//                                       object at the place and that number; both functions say yes or no: ask= is asked
//                                       first, with the same, whether it may be done now (the game saved)
//     button [world] <label> call=<function> all=<class> [done=<hex>] [open=<hex>] <place>   a button calling the base's
//                                       function on each component of that class in the engine's pool, which starts at
//                                       the place, but those whose byte at done= is set already, or whose byte at open=
//                                       is not (every place of the map made known, but those the game keeps closed)
//     button [world] <label> forget=<hex> learnt=<hex>,<hex> skills=<hex>,<hex> node=<hex>,<hex> bought=<hex> kind=<hex>
//                                       kinds=<n>,... <place>   a button forgetting the skills bought with points, by the
//                                       function at that offset in the virtual functions of what keeps those learnt; from the
//                                       object at the place, the pointer to it then its tree, the pointer to the manager then
//                                       its list of skills; before a node, a skill's number and how it was learnt (0: bought);
//                                       in a skill, the byte set when points buy it, and its kind, one of kinds=
//     amount <label> default=<n> call=<hex> [with=<n>] at=<hex> <place> [+gain]   an amount typed on the Player page: the
//                                       object at the place asked to add it by the function at that offset in its virtual
//                                       functions, called with it, `with` (0) and an empty text; at=, the int in it that
//                                       holds what there is; +gain, the function only adds: a negative amount is refused
//     catalog <place> list=<hex> id=<hex> title=<hex> detail=<hex> rank=<hex>
//          [icon=<hex>[,<class>:[>]<hex>]... icons=<pack>:<texture> [atlas=<pak>:<file>]]
//          [number=<hex> [colour=<hex>] [bundle=<class>:<hex>]]   every item the game describes: in the object
//                                       at the place, its list of them (two pointers each, the second the description, then
//                                       how many); in a description, its id, the text keys of its name and its detail, the
//                                       byte of its rank, its picture's name (elsewhere in those of a class named; `>`: there,
//                                       the id of another item, whose picture it shows: a blueprint's): {name} of a texture
//                                       of that resource pack, else a part of one (atlas=: the .atlas file listing them);
//                                       the engine's number of the item, its colour of rarity (a byte's upper half), and in
//                                       those of that class, the list of the items they hold
//     carried <place> sections=<hex>[><hex>],... list=<hex> item=<hex> count=<hex> [taken=<hex>[><hex>...]]
//                                       the Inventory page: the object at the place holds the pointers to its sections (>: one in a section); in a section, its
//                                       list of items; in an item, its description and how many (with give's remove=);
//                                       taken=, from that object, the list of the numbers of what was ever collected (>: in
//                                       what the pointer before leads to), for the map's +done
//     group <Group> <class>[,<class>...] [ids=<id>[,<id>...]]   the Add items page's items of those classes (ids=: these
//                                       alone), under that group; one tile a name, its best rank
//     exclude <text>[,<text>...]        the items whose id holds one of the texts left out
//     show <label> <byte|int|float> <place>   a value at the top of the Player page, as the memory kit's
//     give <function> holder=<hex> [remove=<function>]   gives an item: the base's function, called with the object the
//                                       player's object holds there, the player's object, the item's id and how many;
//                                       remove=: the one taking some away (the player's object, the id, how many)
//     freecamera <place> forward=<n>:<hex> back=<n>:<hex> left=<n>:<hex> right=<n>:<hex> up=<n>:<hex> down=<n>:<hex>
//          [fast=<n>:<hex>]             the World page's Free camera, moved by the player's own keys: the place of the game's
//                                       list of them (keyboard codes), each key's number in it, and its code while the
//                                       player has not changed it (nothing in the list)
//     worldmap <label> level=<name> tiles=<pack>:<texture with {x} and {y}> grid=<columns>x<rows>
//          area=<left>,<top>,<right>,<bottom> detail=<pixels a metre> water=<height> levels=<n> tile=<pixels>   the Map tab,
//                                       for that level: its relief drawn from above, in squares of a resource pack beside
//                                       the executable ({x} and {y}: 0 for the lowest x and z), a byte of height a pixel;
//                                       the x and z of the map's edges (half a turn: left and top the higher); the height
//                                       of the water
//     map pins <pak>:<file>             after it: the level's list of places (its .location_mgr file)
//     map marker <base> at=<hex>[,<hex>]... shown=<hex>   the marker the player sets on the game's map: its place (three
//                                       floats) through the base's hops, and how far after it lies the byte saying it is set
//     map pin <label> types=<n>[,<n>...] icon=<icon> [up=<metres>] [+done]   those of these kinds, by the engine's numbers; how
//                                       much higher the character arrives (on the roof of a wreck, not in it); +done: they
//                                       leave the map once their item is collected (the carried line's taken=)
//     describe <row text> <line> | section <title> <row text>...
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/manifest_syntax.hpp"
#include "memory/manifest.hpp"

#include <cmath>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::chrome {

// The engine's weathers, each at its number, and the number that leaves it to the game.
inline constexpr std::string_view kWeathers[] = {"foggy", "clear", "overcast", "cloudy", "rainy", "stormy"};
inline constexpr int kNaturalWeather = -1;

inline constexpr float kHours = 24; // of a day: past the last hour a button can set

struct Summon {
    std::string group, label;
    std::string picture;   // its name among the catalog's; "": none
    std::string character; // as the game's spawner takes it: its name, then its presets
};

// Where a character's health lies: a pointer followed at each hop, then its two floats in what is there.
struct HealthPath {
    std::vector<std::size_t> hops;
    std::size_t health = 0, most = 0;
};

// A class of a mark line, and how one with nothing left in it is told.
struct MarkClass {
    std::string name;         // the game's
    std::size_t contents = 0; // from its script: the engine's list of what it still holds (0: not asked)...
    bool emptyByte = false;   // ...or a byte, not 0 once nothing is left

    bool operator==(const MarkClass&) const = default;
};

struct MarkLine : syntax::MarkSide {
    std::string label, icon;
    bool treasure = false;
    bool shown = false;                           // only those the engine draws
    std::vector<std::string> presets;             // an object's presets hold one of them
    std::vector<MarkClass> classes;
    std::optional<HealthPath> health;
    std::string unlessField;                      // "" none: an object whose field is unlessValue is left out
    int unlessValue = 0;
    std::size_t item = 0;                         // from its script: its item's number (0: not asked)...
    int leastColour = 0;                          // ...whose colour of rarity is this one or more

    bool names(std::string_view objectPresets) const; // one of `presets` in them, or "*": any object of the classes
};

// A base's function that says yes or no, given the object at a button's place and a number.
struct Order {
    std::string function;
    std::uint32_t with = 0;
    std::string ask; // the base's function that says first, given the same, whether it may be done now; "" none asked
};

// A base's function called on each component of a class in the engine's pool, which starts at a button's place.
struct Each {
    std::string function, type;
    std::size_t done = 0, open = 0; // a byte of each: left out when done's is set already, or open's is not (0: not read)
};

// The skills bought with points forgotten, those the story gave kept; the game counts the points left by itself.
struct Forget {
    struct Held {
        std::size_t holder = 0, in = 0; // from the object at the button's place: the pointer to what holds it; then where in that
    };
    std::size_t call = 0;                   // of what holds the skills learnt: its virtual function forgetting one (its number, every level)
    Held learnt;                            // the tree of the skills learnt
    Held skills;                            // the list of every skill, by number
    std::size_t number = 0, how = 0;        // before a node of the tree: the skill's number, how it was learnt (0: bought)
    std::size_t bought = 0, kind = 0;       // in a skill: the byte set when points buy it, its kind
    std::vector<int> kinds;                 // the kinds forgotten
};

struct Button {
    bool world = false; // on the World page
    std::string label;
    std::string pick;                // pick= (syntax::knownPick): one option of that choice row rather than a row
    std::optional<float> hour;       // else the weather
    int weather = kNaturalWeather;   // the engine's number (kWeathers)
    std::size_t call = 0;            // or else the object at `place` asked to do it: the offset of its virtual function
    std::optional<Order> order;      // or else
    std::optional<Each> each;        // or else
    std::optional<Forget> forget;    // or else
    memory::Place place;             // of a call or forget
};

struct Clock {
    std::string setHour;                // the base of the function setting the hour
    memory::Place place;                // the game's clock object
    std::size_t day = 0, changedDay = 0; // offsets in it: its day, the day of its last change
};

// The free camera's keys, in the order of kCameraKeys.
inline constexpr std::string_view kCameraKeys[] = {"forward", "back", "left", "right", "up", "down", "fast"};
struct FreeCamera {
    struct Key {
        std::size_t at = 0; // its number in the game's list
        unsigned scan = 0;  // its code while the list has none there; 0: no such key on the line (fast)
    };
    memory::Place list;
    Key keys[std::size(kCameraKeys)];
};

struct Amount {
    std::string label, amount; // the amount shown until another is typed
    std::size_t call = 0, at = 0;
    int with = 0;
    bool gain = false; // the function only adds
    memory::Place place;
};

// Every option of the carried line, in the game's objects.
struct Carried {
    memory::Place place; // the object holding the sections
    std::vector<std::vector<std::size_t>> sections; // each: the pointer to it, then to one in it
    std::size_t list = 0, item = 0, count = 0;
    std::vector<std::size_t> taken; // from that object, a pointer each but the last: the numbers of the items ever collected; none: not said
};

struct Catalog {
    memory::Place place;                             // the object that lists them
    std::size_t list = 0;                            // in it
    std::size_t id = 0, title = 0, detail = 0, rank = 0; // in a description
    // Where a description keeps its picture's name, by class; or, `ofItem`, the id of the item whose picture it shows.
    struct Icon {
        std::string type; // "" for every other class: the first one
        std::size_t at = 0;
        bool ofItem = false;
    };
    std::vector<Icon> icons; // empty: no pictures
    std::size_t number = 0, colour = 0;                  // in it: the engine's number of the item, the byte of its colour (0: not said)
    const Icon* iconOf(std::string_view type) const;     // null without pictures
    std::string bundleClass;                             // the descriptions of several items in one...
    std::size_t bundle = 0;                              // ...and in them, the list of those
    std::string pack, textures;                          // the resource pack of the pictures, their textures' name with {name}
    std::string atlasPak, atlas;                         // the list of those kept in larger textures: a file of a .pak; "": none
};

struct Group {
    std::string label;
    std::vector<std::string> classes; // of the descriptions
    std::vector<std::string> ids;     // of these items alone; empty: all those of the classes

    bool takes(std::string_view type, std::string_view id) const;
};

struct Give {
    std::string function;   // a base
    std::size_t holder = 0; // in the player's object
    std::string remove;     // the base of the function taking some away; "" for none
};

struct Kill {
    std::string mark;     // a mark line's label
    std::size_t call = 0; // the function's offset in the health's holder's virtual functions
};

// The Map tab.
struct WorldMap {
    std::string label, level;
    std::string pack, tiles; // the resource pack beside the executable, its textures' name with {x} and {y}
    int columns = 0, rows = 0;
    double left = 0, top = 0, right = 0, bottom = 0; // the x and z of the map's edges
    double detail = 0;                               // the relief's pixels a metre
    int water = 0;                                   // the relief's height of the water
    int levels = 0, tile = 0;                        // how many levels, a tile's side in pixels

    bool turned() const { return right < left; } // half a turn: x to the left, z up
    double width() const { return std::abs(right - left); } // metres
    double height() const { return std::abs(bottom - top); }
    int pixelsAcross() const { return static_cast<int>(std::lround(width() * detail)); }
    int pixelsDown() const { return static_cast<int>(std::lround(height() * detail)); }
    double tileMetres(int at) const { return std::ldexp(tile / detail, at); } // a level's: a tile's side
};

struct MapPins {
    std::string pak, file;
    std::vector<syntax::PinKind> kinds;
    std::vector<std::vector<int>> types; // by kind: the engine's numbers
    std::vector<double> up;              // by kind: how much higher the character arrives, metres
};

struct MapMarker {
    memory::Place at;        // three floats
    std::uint32_t shown = 0; // from there: the byte saying it is set
};

// The hold pausewand lines: the game's own third person.
struct ViewRow {
    std::string label;
    std::string function;             // a base: what changes the view
    std::uint32_t asked = 0;          // in the player's object: the byte saying the view asked for, 1 the third person
    std::vector<memory::Hold> values; // kept while it is chosen: the game reads them as the view changes
};

struct Manifest : syntax::ManifestHeader {
    std::vector<memory::Base> bases;
    std::optional<ViewRow> view;
    std::vector<memory::Hold> holds;
    std::vector<memory::CodePatch> patches;
    std::vector<memory::Multiplier> choices;
    std::optional<memory::Place> title; // where the game keeps the session played: null at its title screen
    std::optional<memory::Place> position; // the player's object
    struct OverlayHide {
        memory::Place place;
        bool byte = false; // one byte there (a bool), not four
    };
    std::vector<OverlayHide> overlayHides; // one of them not 0: nothing drawn over the game
    std::optional<MapMarker> mapMarker;
    std::string teleport, summoner;         // bases, "" without
    std::optional<Clock> clock;             // the position hour= line's
    std::optional<FreeCamera> freeCamera;
    std::vector<Button> buttons;
    std::vector<memory::Show> shows;
    std::vector<Amount> amounts;
    std::optional<Catalog> catalog; // with give and groups, or none of the three
    std::vector<Group> groups;
    std::vector<std::string> excluded;
    std::optional<Give> give;
    std::vector<Summon> summons;
    std::vector<MarkLine> marks;
    std::optional<Carried> carried; // with a give line that removes
    std::optional<Kill> kill;
    std::optional<WorldMap> worldMap;
    std::optional<MapPins> mapPins; // with worldMap
};

// The manifest, or none with `error` ("line 4: ..."): an unknown line, a row missing its parts, a base no line gives, a
// line without those it needs.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The character's name in its presets as the game says them ("Character;Guard;Tier;Tier_2"): what ties one met in the world
// to its summon line's tile; "" when none is said.
std::string_view characterName(std::string_view presets);

// A text of the game without its marks: "%COLOR(red)", "%COLOR_END", "%IMG(key)".
std::string withoutMarks(std::string_view text);

} // namespace xm::chrome
