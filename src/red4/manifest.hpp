// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest of a REDengine 4 game: what its menu holds, written as calls of the game's own functions, found through
// the engine's registry (red4/engine) and run on the game's thread.
//
//     game My Game
//     exe MyGame.exe
//     engine redengine4
//     addresses <file>       the game's address file, beside its executable (the engine's functions, by id)
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
// A call: [<receiver>.]<Function>(<argument>, ...) [if <getter call> <op> <number>]
//     ?<call>         its Bool result false does not refuse the row (a removal that may find nothing)
//     $name ?= <call> as below, run only while the name holds nothing (kept from a row's earlier run)
//     $name = <call>  the call's result kept under that name for the row's next calls: a receiver ("$w.StartReload(0)",
//                an object's handle: nothing done when it holds none) or an argument ("F($w)")
//     the condition: the call runs only when the getter's result (a number or a Bool: 1, 0) compares so with the
//                number (<, <=, >, >=, ==, !=): "GiveItemByTDBID(player, Ammo.X, 999) if GetItemQuantity(player,
//                Ammo.X) < 999" gives only what is missing, and the game says nothing while the ammo is full
//     receiver   none: a global function; `player`: the character; `weather`: the world's weather (Set(<state>,
//                <blend seconds>, <priority>), Reset(<blend seconds>)); any other: a game system's class
//                ("gameTransactionSystem"), its instance asked of the game, or a class's static function
//     set        the kit's own <object>.set(<property>, <value>): a property of the object written (its class's or a
//                parent's, a script's private one too, by its registry name: no m_), when it holds a plain value
//                (Bool, number, CName, enum)
//     swap       the kit's own <object>.swap($held, $other): the weak handle the object holds on $held, wherever it is
//                in it, made one on $other (a component that measures its distance to the camera made to measure it to
//                the body); swapped already: nothing done
//     arguments  read by their parameter's type: Bool (true, false), the integers, Float, CName and String (quoted or
//                not), TweakDBID (a record's name, "Items.money"), gameItemID (a record's name: a stackable item), an enum's value by its name or number, any
//                other type a whole number;
//                numbers separated by spaces a struct's floats in order ("{x} {y} {z} 1" a Vector4);
//                `player` the character's handle, `playerid` its EntityID, `game` the game instance, `none` zeros
//                whatever the type; `new <Class>` an object made for the call (an event), given back after it
//
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> [world] <label> [options] <call>.
//
//     button [world] <label> <call>          a button on the Player page, or the World page (several calls: separated
//                                            by "; ", one frame)
//     button [world] <label> +place <calls>  a button that moves the character to the place its last call gives (x, y
//                                            and z floats first; all 0: none now), as a saved position does: the place
//                                            it left is the last point, Fly goes on from there; needs position, teleport
//     button [world] <label> items=<group> <calls>   a button whose calls run for every record of a group of the Add items
//                                            page (its `group` lines), {key} each one's; not with +place
//     switch [world] <label> <on> / <off>    a switch on the Player page, or the World page: its on calls at each
//                                            turn on, and again after a load (the game remade what they changed);
//                                            its off calls at each turn off
//     hold [world] <label> [every=<ms>] <calls> [/ <off>]   a switch on the Player page, or the World page, whose calls run again
//                                            and again while it is on (twice a second, or every <ms>: 50 at least):
//                                            what they set is kept; its off calls (after " / ", if any) once
//                                            at its turning off
//                                            ("Infinite health": the health pool set to its most)
//     hold [world] <label> near=<metres> [every=<ms>] [each=<words>] <query> [<Class>,...] [if <Getter>] [unless <Getter>] <calls>   its calls
//                                            run for each thing found that close to the character, named as a mark line's:
//                                            $each in them; nothing kept from one run to the next, no off calls
//     hold <label> near=<metres> loot=<ground|bodies|plants|chests> [owned=<Getter>] [quest=<Getter>] <query> [<Class>,...] [if <Getter>] [unless <Getter>] <calls>
//                                            the Auto loot page: its calls, {item} and {count}, for each item the player's
//                                            choices let through of what those things hold ($each); near= the distance at
//                                            first; owned= the getter true when taking is stealing; as many lines as there
//                                            are places to take from, all of one label
//     hold pausewand <label> view=<back>,<right>,<up> <calls> / <calls> / <calls>   on the menu's own page: while on, the
//                                            view goes out of the character's eyes, that far from them in metres along
//                                            its look, closer in front of a wall; the first calls run as it goes out,
//                                            the second again and again while it is out, the third as it is back. The
//                                            freecamera line's $camera, which it moves, is kept for them
//     choice pausewand <label> +view <factors>   beside it: how far back, times the factor chosen ("1,0.7,1.5")
//     choice [world] <label> <options> <on calls> / <off calls>   a choice on the Player page, or the World page, among
//                                            factors ("1,1.5,2,3": shown ×1, ×1.5..., the first 1) or amounts added
//                                            ("+0,50,100": shown +0, +50..., the first 0). The first is the game's own:
//                                            its off calls; another runs the on calls with {factor} (the factor chosen)
//                                            and {bonus} (the factor less 1: an additive bonus, ×3 adds 2; factors 1 at least)
//                                            and {inverse} (1 / the factor: a time where smaller is faster, ×2 gives 0.5;
//                                            {inverse100}: 100 / the factor, for a percentage taken off or added), or
//                                            {amount}, at each change and again after a load, as a switch's ("?S.
//                                            RemoveModifier(playerid, $m); $m = CreateStatModifier(MaxSpeed, Multiplier,
//                                            {factor}); S.AddModifier(playerid, $m)": the kept $m taken off first)
//     choice [world] <label> +hold [every=<ms>] <options> <on calls> / <off calls>   a held choice: its on calls (the
//                                            option chosen filled in) run again and again as a hold's while an option
//                                            past the first is chosen (twice a second, or every <ms>: 50 at least;
//                                            waiting while the game is paused), its off calls once when back to the
//                                            first (a stat of the weapon in hand, kept as the player changes weapons)
//     hold and choice +hold: each=<word>,<word>   their calls for each of these words, {each} in them the word, what they
//                                            keep ($names) apart (the weapon of each hand: WeaponRight, WeaponLeft)
//     show <label> <calls>                   a value at the top of the Player page: the last call's result (a number),
//                                            read once a second ("$d = ...; $d.GetDevPoints(Attribute)")
//     title <calls>                          true (not 0) while the game shows its title screen: Pausewand's logo
//                                            shown there, the menu and its shortcuts waiting for a game
//     inmenu [+view] [from=<n>|under=<n>] <calls>   true (not 0, from= up, or below under=) while one of the game's menus
//                                            shows over play (its stash, its inventory) or a scene plays: the overlay
//                                            hidden, as in its pauses, and a view= hold's view back in the character's
//                                            eyes; +view: the view only (a weapon out, a vehicle); as many lines as
//                                            there are such questions
//     speed <calls>                          the World page's Game speed, {speed} the factor chosen (0.25 to 4)
//     position <calls>                       where the character stands: the last call's result, x, y and z floats
//                                            first ("player.GetWorldPosition()")
//     teleport <calls>                       moves the character to {x} {y} {z}; with position, the World page's
//                                            saved positions
//     fov <calls>                            the view's degrees now: the last call's result, a float
//                                            ("$camera = player.GetFPPCameraComponent(); $camera.GetFOV()")
//     setfov <calls>                         sets them to {degrees}; with fov, the Pausewand page's Field of view
//     freecamera <calls>                     the World page's Free camera: its calls keep $camera, the character's
//                                            camera component ("$camera = player.GetFPPCameraComponent()"), moved by
//                                            its local transform, put back when turned off
//     facing <calls>                         where the character faces: the last call's result, a Vector4
//                                            ("player.GetWorldForward()"); with position, what fly and summoner character
//                                            start from
//     fly <calls>                            the World page's Fly: these calls move the character to {x} {y} {z},
//                                            keeping its orientation in the same tick (read then given back: a mouse
//                                            turn is never undone)
//     summoner <calls>                       the Summon page: the garage's vehicles (the vehicle system's
//                                            GetPlayerVehicles, named from TweakDB), one summoned by these calls, its
//                                            record {key} (0x...) and its type {type} (Bike 0, Car 1)
//     summoner character <calls>             the Summon page's characters (TweakDB's named ones, filed by their
//                                            affiliation): these calls bring the record {key} (0x...) to {x} {y} {z}, a
//                                            few metres behind the character
//     summon <group> <label> <calls>         a tile of its own on the Summon page, filed under <group>: these calls run
//                                            when it is picked (a companion, a vehicle the garage does not hold)
//     bindings <file>                        the player's keys, the free camera's: their user settings file under
//                                            %LOCALAPPDATA% ("<studio>\<game>\UserSettings.json")
//     give <calls>                           gives {count} of the item {key} (its record's TweakDBID, 0x...); with
//                                            group lines, the Add items page: TweakDB's item records, named in the
//                                            game's language
//     remove [quest=<tag>,...] [graded=<group>,...] [value=<call>] [combat=<calls>] [full=<calls>] <calls>
//                                            takes {count} of the carried item {item} (its gameItemID, 0x...): with give, the
//                                            Inventory page, what the character carries. For the Auto loot page: the tags of
//                                            a quest's items, the groups whose quality counts, what $item (its
//                                            gameItemData) sells for, and true (not 0) in a fight, or while too much is
//                                            carried (no space in these calls)
//     base <name> +code <signature>          a place in the game's own code, found by its bytes (memory/manifest)
//     patch pausewand <label> <base>[+<hex>] <hex byte>...
//                                            a switch of the menu's own page: those bytes written there while on, the
//                                            game's own given back when off (what it does before any save: its first
//                                            screens)
//     group <item type> <group>              the items of a gamedataItemType ("Wea_AssaultRifle") filed under
//                                            <group> on the Add items page; an item of a type no line names is left out.
//                                            A record's name ("Items.x", with a dot) instead of a type: auto loot files
//                                            that one item so, Add items does not list it
//     gold <call>                            adds {count} money: the Player page's Gold to add
//     amount [world] <label> default=<amount> <calls>   an amount typed on the Player page, or the World page, run
//                                            with {count} at each Enter
//     describe <row text> <line>             an explanation under that row
//     section <title> <row text>...  those rows under a heading the player opens and closes, on the page they
//                                    are on (a title again adds rows; rows no section names: under "Other")
//     mark <label> icon=<icon> [+hostile|+neutral|+friend] [+treasure] <query> [<Class>,...] [if <Getter>] [unless <Getter>]   one switch of the
//                                            Overlay page: what the targeting system's search query (a TSQ_
//                                            function: TSQ_EnemyNPC, TSQ_NPC, TSQ_ALL) finds around the character,
//                                            seen or not, maybe only the entities of those classes or their children,
//                                            and not those whose Bool getter, or property, is true (IsEmpty); +hostile an
//                                            enemy (with its health bar), +neutral and +friend the others
//                                            (syntax::MarkSide), +treasure a treasure
//     worldmap <label> from=<x>,<y> size=<metres> detail=<pixels a metre> levels=<count> tile=<pixels>
//                                            the Map tab: the square of the world whose south-west corner is there,
//                                            drawn from above (see WorldMap), each level half as detailed
//     map mesh <path> part=<terrain|water|edges|roads|rails> [at=<x>,<y>] [+turned]
//                                            after it: a mesh of the game's map model, half turned round the world's
//                                            origin (+turned), then moved by at=
//     map blocks <path> least=<x>,<y>,<z> most=<x>,<y>,<z> size=<metres>
//                                            after it: a district's buildings, a texture of blocks (see WorldMap::Blocks)
//     map pins <file> journal=<file>[,<file>...]   after it: the game's points of interest, their types in the journals
//     map pin <label> types=<variant>,... icon=<icon> [+done]   after it: those of these variants (GangWatch), as one
//                                            kind; +done: they leave the map once done and count in its progress
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "memory/manifest.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::red4 {

// What a mark, or a hold with near=, names around the character.
struct Things {
    std::string query;                // a TSQ_ function giving the targeting system's search query
    std::vector<std::string> classes; // only entities of these classes (or their children); none: all
    std::string only, unless;         // Bool getters without arguments, or properties: only the entities true to `only`
                                      // ("IsBoss"), those true to `unless` left out ("IsEmpty")
};

// A mark line: one switch of the Overlay page.
struct MarkLine : Things, syntax::MarkSide {
    std::string label, icon;
    bool treasure = false;
    bool pins = false; // instead of a query: the map pin lines' points not done yet (their +done kinds)
};

struct Line {
    std::string label;
    std::string call;
    std::string amount; // an amount line's default
    std::string off;    // a switch's off calls (its call: the on ones), a hold's at its turning off
    int every = 0;      // a hold's or a held choice's period in milliseconds (0: the module's own)
    int order = 0;      // its line in the manifest: a page's holds and switches shown in the manifest's order
    std::string group;  // a summon line's group on the Summon page
    std::vector<float> options; // a choice's: its factors (the first 1) or, with `amounts`, its amounts (the first 0)
    bool amounts = false;
    bool place = false; // a button with +place: its last call gives where the character goes
    std::string items;  // a button's items=: a group of the Add items page, its calls run for each of its records ({key})
    std::string pick;   // a button's pick= (syntax::knownPick): one option of that choice row rather than a row
    bool held = false;  // a choice with +hold: its on calls run again and again, as a hold's, while not on its first option
    std::optional<std::size_t> source; // a hold's loot= (loot::kSources): a line of the Auto loot page, not a switch
    std::string owned;  // with loot=: the Bool getter true when taking from the thing is stealing; "" never
    std::string quest;  // with loot=: the Bool getter true when the thing holds a quest's item; "" never
    std::optional<std::array<float, 3>> view; // a hold's view=: where the view goes, in metres back, right and up; its call: as it goes
    std::string again;  // with view=: its calls run again and again while the view is out (its off ones: as it is back)
    float within = 0;   // a hold's near=, in metres: its calls run for each of `things` within it, kEachThing the thing; 0 none
    Things things;
};

inline constexpr std::string_view kEachThing = "$each"; // in a hold's calls with near=: the thing they run for
inline constexpr std::string_view kEachItem = "$item";  // in the remove line's value= calls: the item, held by $each

// A choice's on calls for its option of that value, its {factor}, {bonus}, {inverse} and {inverse100}, or {amount}, filled
// in.
std::string choiceCalls(const Line& choice, float value);
// A choice's option as the menu shows it: "×1.5", "+50".
std::string choiceName(const Line& choice, float value);

// The Map tab's one layer: the city drawn from above from the model of the game's own map screen (red4/city_map), a
// square of the world cut in tiles, each level half as detailed as the one before.
struct WorldMap {
    enum class Part { Terrain, Water, Edges, Roads, Rails }; // in the order drawn, the rails over the buildings
    struct Model {
        std::string path;
        Part part = Part::Terrain;
        bool turned = false; // half a turn round the world's origin, as the game places it
        float x = 0, y = 0;  // moved by that much after
    };
    // A district's buildings: a texture of blocks, their places between `least` and `most`, their sides parts of `size`.
    struct Blocks {
        std::string path;
        std::array<float, 3> least{}, most{};
        float size = 0;
    };
    std::string label;
    double x = 0, y = 0, size = 0; // the square's south-west corner and side, in metres
    int levels = 0, tile = 0;      // how many levels, a tile's side in pixels
    double detail = 0;             // the first level's pixels a metre
    std::vector<Model> models;
    std::vector<Blocks> blocks;
};

// The map's places (map pins, map pin): the game's points of interest, their places in one file, each tied by its
// journal entry's hash to its type (the entry's variant: GangWatchVariant) in the journals.
struct MapPins {
    std::string file;
    std::vector<std::string> journals;
    std::vector<syntax::PinKind> kinds; // their types: variants without "Variant"
};

// The remove line's options, for the Auto loot page.
struct LootRules {
    std::vector<std::string> quest, graded; // the tags of a quest's items; the groups whose quality counts
    std::string value;                       // calls: what kEachItem sells for; "" not told
    std::string combat, full;                // calls: true in a fight, true while too much is carried; "" not told
    std::string limit;                       // calls: the most weight carried without that; "" not told
};

struct Manifest : syntax::ManifestHeader {
    std::optional<WorldMap> worldMap; // the worldmap line and its map mesh and map blocks lines
    std::optional<MapPins> mapPins;   // the map pins line and its map pin lines
    std::string title;  // the title line's calls
    // The inmenu lines: nothing is drawn over the game, and its view is its own, while the calls' last value is `from` or
    // more, or below `under`; any but 0 without them.
    struct InMenu {
        std::string calls;
        std::optional<double> from, under;
        bool viewOnly = false; // +view: the overlay stays
        bool holds(double value) const { return from ? value >= *from : under ? value < *under : value != 0; }
    };
    std::vector<InMenu> inMenus;
    std::string addresses, gold, speed, position, teleport,
        fov, setFov, give, remove, freeCamera, bindings, fly, facing, summon, summonCharacter;
    LootRules loot;
    std::vector<Line> calls, worldCalls, amounts, worldAmounts;
    std::vector<Line> toggles, worldToggles;
    std::vector<Line> choices, worldChoices; // call: the on calls, {factor}, {bonus} or {amount} in them
    std::vector<Line> holds, worldHolds; // call: the calls run while on
    std::optional<Line> view, viewFactors; // the hold with view= and the choice with +view: the menu's own page's
    std::vector<Line> shows;             // call: the calls whose last result is shown
    std::vector<Line> summonRows;        // the Summon page's own tiles (summon lines)
    std::vector<MarkLine> marks;         // the Overlay page's switches
    memory::StartPatches startPatches;   // base and patch lines: the menu's own page's switches
    std::map<std::string, std::string> groups; // an item type (gamedataItemType: Wea_AssaultRifle) -> its Add items group; a record ("Items.x") -> auto loot's
};

std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// One call of a game's function, as written: its receiver ("" for a global function), the function's name, the
// arguments' texts (a quoted one without its quotes).
// An argument making an object for its call ("new OpenStash"): this prefix, then the class's name.
inline constexpr std::string_view kNewObject = "new ";

struct Call {
    std::string receiver, function;
    std::vector<std::string> arguments;
};

// A call's parts; none, with `error`, when it is not <receiver>.<Function>(<arguments>) or <Function>(<arguments>).
std::optional<Call> parseCall(std::string_view text, std::string& error);

// A call's condition: the getter's result compared with a number.
struct Condition {
    Call getter;
    std::string op; // <, <=, >, >=, ==, !=
    double value = 0;

    bool holds(double result) const;
};
struct Guarded {
    std::string name;        // "$w = <call>": its result kept as "$w"; "" when not kept
    bool once = false;       // "$w ?= <call>": run only while "$w" holds nothing
    bool ignoreFalse = false; // "?<call>": its Bool result false does not refuse the row
    Call call;
    std::optional<Condition> condition;
};
// A call maybe kept ("$w = <call>") and maybe followed by " if <getter> <op> <number>"; none, with `error`, when a part
// is wrong.
std::optional<Guarded> parseGuarded(std::string_view text, std::string& error);
// The calls of a row, separated by "; " (outside quotes) or on continuation lines.
std::vector<std::string> calls(const std::string& text);

// A name's hash as the engine keys it (CName: FNV-1a, 64 bits).
std::uint64_t nameHash(std::string_view name);
// A TweakDB record's id from its name ("Items.money"): its CRC-32, its length above.
std::uint64_t tweakDbId(std::string_view name);

} // namespace xm::red4
