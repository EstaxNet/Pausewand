// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Manifest: what discovery found in a game, by name rather than by address, so that it holds across launches.
//
//     # comment
//     game The Lantern Keeper
//     exe LanternKeeper.exe
//     engine unreal5
//     hold <label> <owner> <field> <kind> [hold]
//
// owner: "Class", an object owned by the player's pawn (Unreal: its Outer is the pawn), or
//        "Field/.../Class", following object fields from the pawn first (e.g. AvatarActor/VitalityAttributeSet).
// kind: float, int32, or gas (an FGameplayAttributeData: base value at +8, current value at +12).
// hold: what "infinite" keeps the value at: a field of the owner (MaxHealth) or a number (=0, for lost hit points).
//
//     processevent <slot>
//     hold <label> +effect <owner> <gameplay effect class>
//
// +effect: "infinite" keeps removing that active gameplay effect from the owner, an AbilitySystemComponent
//         (in a turn-based RPG, GE_StepCost_C carries the movement spent). Goes through the game's own function, called
//         with ProcessEvent, whose slot in the UObject virtual table depends on the engine version.
//
// Inventory. Three models: items are objects carried by the player (a turn-based RPG), entries handled by an id that
// the game makes from a definition (an open-world RPG), or copies of DataTable rows (an Unreal 4 RPG, a Blueprint
// inventory). Lines of the object model, the turn-based RPG's values shown:
//
//     inventory AvatarActor/BagComponent HeldItems   the player's items: owner, array field
//     itemdefinition ItemInfoComponent ItemArchetype                  an item's definition: owned object, field
//     itemcount QuantityAttributeSet StackCount                           its quantity: owned attribute set, field
//     create ItemFactoryComponent SpawnItem {tag} - 0 true true {count} 0 false 0
//     give AddToBag {item} false false true false true false false false false false
//     remove DropFromBag {item} - true true
//     consume SpendStack {item} {count}                                  optional: removes part of a stack
//
// Lines of the handle model, the open-world RPG's values shown:
//
//     inventory ItemStoreComponent                                         the owner only
//     items ListItems 16 0 8                                         owner function returning an array: entry
//                                                                          size, definition pointer and int32 quantity offsets
//     handle ItemFunctionLibrary MakeItemHandle {owner} {definition} 0    makes {handle} from a definition
//     give GiveItem {handle} {count} false
//     remove TakeItem {handle} {count}
//     locked ItemRulesSubsystem IsKeyItem {handle}                       optional: true for an item never removed
//
// Lines of the rows model, the Unreal 4 RPG's values shown:
//
//     inventory BP_Backpack_C                                       the owner only
//     catalog S_ItemRow ID Name                                           every row of every DataTable of that row structure:
//                                                                          its id (FString or FName) and title (FText, in the row
//                                                                          or on the default object of the row's definition class)
//     rows Class Quantity                                                  the row's definition class and int32 quantity fields
//     slots Pocket1 Pocket2 Pocket3 Pocket4                owner array fields holding the carried rows
//     give Put_Item_In_Backpack {row} {field:Hero_Gear}
//     remove Take_Item_Amount {entry} {count}
//
// A field of a structure made in the editor carries a generated suffix ("Quantity_76_AD4B..."): it is named by its start.
// Function and field names with spaces are written with underscores.
//
// All models:
//
//     catalog ItemArchetype ItemTag Title [Description]                  every definition: class, tag (FName), title (FText),
//                                                                          and optionally its description (FText)
//     exclude Equipment.Quest.                                             one word: tag prefix, title or category kept out (repeatable)
//     gold CompanyComponent AddCoins {count}                            optional: adds money
//
// create, handle, locked and gold: a function of the first live object of that class, or of its default object for a
// function library (create returns the new item, handle the id, locked a bool); give, remove, consume, items: functions
// of the inventory owner. Arguments are words in parameter order: numbers, true/false, - for zero,
// {object:Class} (the first live object of that class, for a show or button line), and {tag} (the definition's tag),
// {count}, {item} (the item object), {definition}, {handle}, {owner}, {row} (a copy
// of the catalog row, its quantity set to {count}), {entry} (the carried row), {field:Name} (an object field of the owner).

#include "core/lower_case.hpp"
#include "core/manifest_syntax.hpp"
#include "core/replaced.hpp"
#include "memory/manifest.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm {

enum class ValueKind { Float, Int32, Gas, Flag }; // Flag: bits of 4 bytes, the number's; the others left to the game

constexpr std::string_view kRegenAmount = "{amount}"; // a regen's `by` call: where the health due goes

// In the place of a class or an owner: the executable itself, the field an address from its base (exePath(), exeField()).
constexpr std::string_view kInExecutable = "exe";

struct ManifestValue {
    std::string label;
    std::string owner;
    std::string field;
    ValueKind kind = ValueKind::Float;
    std::string maxField;           // the field to copy, empty if none
    std::optional<double> constant; // or the number to keep
    std::string maxTimes;           // written "A*B": B, the max being maxField times it; empty if none
    // With a max field: raised toward it by this percent of it per second, not held at it; several: the player's choice
    // (`hold ... <max field> regen <percent>... [by <function> <arguments>]`), `source` then pointing at the one chosen
    // (0: off).
    std::vector<double> regen;
    // A regen through the game's own function of the owner, called each second with {amount} in its arguments the
    // health due (the game caps it and says it), instead of the field written.
    std::string regenBy;
    std::vector<std::string> regenArgs;
    // `hold <label> +clear ... =<number>`: a state of the character (bleeding, radiation), not a setting of the game's:
    // what it was before the switch went on is not given back when it goes off.
    bool clear = false;
    // `hold <label> off=<number> ... float =<number>`: what is written when it goes off, whatever the field held before: a
    // field the game saves can hold the switch's own number since the last session.
    std::optional<float> off;
    // `scale <label> +saved ... float <factors> times`: the game saves the field. What was written there is remembered, so
    // that a number of ours out of a save is never taken for the game's own (see Written in holder.hpp).
    bool saved = false;
    bool inExe() const { return owner == kInExecutable; }
    bool whole = false;             // the label was quoted: it is the switch's whole text ("No sword skill cooldown")
    // A scale line: the number held follows a choice of factors, its row's, from lowest to highest by step (or a list of
    // factors, "1,1.5,2,3,5", in place of the three), plus offset (a damage amplification is the factor less 1), or with
    // `times` the field's own value times it (a multiplier skills already raise), or with `less` a reduction whose part
    // let through is its own times the factor (x0.25 damage taken: 0 held at 0.75, 0.2 from armor at 0.8). At 1 the
    // game keeps its own: nothing is held.
    struct Scale {
        double lowest = 0, highest = 0, step = 0, offset = 0; // a list's: its lowest, its highest, its nearest to 1's distance
        bool times = false;
        std::optional<float> own; // "times own=2.2": the field's normal value, held only while it is there (the game sets others)
        bool less = false; // 1 - (1 - its own) x the factor; its highest factor 1 at most (more let through: unknown)
        bool slider = false; // shown as a slider (any number in the range) rather than a choice of its factors
        std::vector<float> factors; // a list's factors, the first 1; empty for a range
    };
    std::optional<Scale> scale;
    const float* source = nullptr; // the factor a scale line follows: given by the module before the holder gets it

    // The text of the switch that holds it: the quoted label as it is, else "Infinite <label>". Lines with the same text
    // share one switch ("Super damage": melee, claws and magic).
    std::string switchText() const { return whole ? label : "Infinite " + label; }
};

struct ManifestEffect {
    std::string label;
    std::string owner;
    std::string effectClass;
    bool whole = false; // the label was quoted: it is the switch's whole text, as for a value
    bool grant = false; // a grant line: the effect is applied while the switch is on (an immunity), removed when off

    // The text of the switch that removes it: the quoted label, else "Infinite <label>"; shared with values of that text.
    std::string switchText() const { return whole ? label : "Infinite " + label; }
};

// A game function and its arguments, as words.
struct ManifestCall {
    std::string objectClass; // create, handle, locked, gold
    std::string function;
    std::vector<std::string> args;
};

// "Class>Function(<word>,<word>...)": a call written in one word, {this} the object it is about, for what a game tells of
// its characters through a function library only (their health). In a number's place (a mark's bar, the enemies line's
// health) it is what the function answers. None when the text is no such call.
//     GameplayLibrary>GetStat({this},7)
std::optional<ManifestCall> libraryCall(std::string_view text);

// Where characters other than the player keep their health: the object each one has (an attribute set, a stats
// component; the character is its Outer), and a path to its health from it (a GAS attribute, a float, a map's entry:
// "Stats[1]"). For super damage: one that loses health is killed. Optional: "tagged <path> <name>", who is an enemy when
// the game gives no list (a hostiles line): an array of names a path from that object leads to holds the name; and
// "kill <function> <arguments>", the character's function that makes it die (a hit the game takes as mortal), when
// its health at 0 is not enough; {pawn} names the player. kill comes last: its arguments run to the line's end. Its
// functions may be a library's instead (libraryCall), one or several, called in their order.
//     enemies NpcStats_C Stats[1] tagged FoeTags Player kill TakeHit - 100000 {pawn}
//     enemies Creature GameplayLibrary>GetStat({this},7) kill GameplayLibrary>SetStat({this},7,0) GameplayLibrary>Die({this})
struct ManifestEnemies {
    std::string setClass;
    std::string health;
    std::string tagPath, tag;           // empty: none
    std::vector<ManifestCall> kill;     // empty: health set to 0; a call without a class is the character's own function
    // only: the characters and their health read (the Overlay page's bars and enemies, summons removed), without the
    // Super damage switch and the Kill nearby enemies button (a game whose fights a death the menu forces leaves stuck).
    bool listOnly = false;
    // once (before kill): the kill function is the game's own death, taking seconds (each call starts it again): called
    // again every 25 s only, not each second as a mortal hit is (a game took one hit of three in a frame).
    bool killOnce = false;
};

// Who the player's enemies are, by the game's own reckoning, for "Kill nearby enemies": a function returning (or giving
// out) an array of objects, and the path from a character to the object of it that array holds (its AI, say).
//     hostiles AgentComponent/Agent AISubsystem GetEnemiesInRange {AgentComponent/Agent} 4000
//     hostiles - SidesHelper GetSideRelation {pawn} {character} = 2
// With "= <value>" at the end, the function is asked about each character instead ({character} in its arguments, the
// object the path leads to from it, '-' for the character itself): an enemy is one for whom it returns that value.
struct ManifestHostiles {
    std::string fromCharacter; // fields from a character, '/' between them; "-": the character
    std::string objectClass;   // as a command's
    std::string function;
    std::vector<std::string> args;
    std::string equals;        // "": the function lists the enemies; else asked of each, an enemy when it returns this
};

// The same key for a game whose reckoning no reflection names: a native function of its executable (it needs the build
// line) taking what `path` leads to from the player's character, then from another (8 bytes each), and answering how that
// one stands with the player, a whole number: an enemy up to `enemies`, a friend from `friends`. Asked of every character
// around at each look of the Overlay page: +hostile lines mark the enemies, the others whoever is none, and each marker
// takes its color from it (red, yellow, green). No Kill nearby enemies comes of it.
//     hostiles +0x120>+0x40 exe:0x1234560 enemies=-500 friends=300
struct ManifestAttitude {
    enum class Side { Enemy, Neutral, Friend };

    std::vector<std::int32_t> path; // offsets, a pointer followed at each but the last
    std::uint32_t function = 0;     // from the executable's base
    std::int32_t enemies = 0;
    std::optional<std::int32_t> friends; // none: no one shown as a friend

    Side sideOf(std::int32_t number) const
    {
        if (number <= enemies)
            return Side::Enemy;
        return friends && number >= *friends ? Side::Friend : Side::Neutral;
    }
};

// A game picture for the right panel: a texture by its asset path ("/Game/UI/T_Loading.T_Loading"), loaded through the
// engine, and the offsets from the texture object down to its Direct3D texture (as an icon line's).
struct ManifestArtwork {
    std::string path;
    std::vector<std::int32_t> offsets;
};

// The Map tab: the game's own map pictures (a grid of textures by asset path, {x} the column from the left and {y} the
// row from the top; one picture: a grid of 1x1), each `tile` pixels square, and how a place in the world lands on it:
// the world axis to the right and the one up (X or Y, each with its sign), the signed values at the picture's left and
// bottom edges, the pixels per world unit. The offsets from a texture down to its Direct3D texture, as an icon line's.
struct ManifestWorldMap {
    std::string label;
    int columns = 1, rows = 1, tile = 0;
    char rightAxis = 'Y', upAxis = 'X';
    int rightSign = 1, upSign = 1;
    double left = 0, bottom = 0, scale = 1;
    std::string path; // a texture's; or "chunk:" and the id of the game's file holding a virtual texture's tiles (no offsets)
    std::vector<std::int32_t> offsets;
    static constexpr std::string_view kChunk = "chunk:";
    // A building drawn floor by floor, a picture each ({floor} in the path: 01, 02...): the height each starts at, rising
    // (floors=<height>,<height>...). The one shown is the character's; they are on this map only within its picture.
    std::vector<double> floors;
    static constexpr std::string_view kFloor = "{floor}";
    std::size_t floorAt(double height) const // the last one starting below, else the first
    {
        const auto above = std::ranges::upper_bound(floors, height);
        return above == floors.begin() ? 0 : static_cast<std::size_t>(above - floors.begin()) - 1;
    }
    static constexpr std::size_t kChunkDigits = 24; // its id's, in hex
    static constexpr int kChunkTile = 128;          // a virtual texture's tiles, in pixels: `tile` is a multiple of it
    // Its places (map places and map place lines, after it): the DataTable holding them, the field of a row with its place
    // (an FTransform or an FVector), and each row shown, by name, with its label (translated when shown).
    // `placesNames`: a row's text field naming it in the game's language (an FText or a localization key), for the rows
    // no map place line names.
    // Or "<namespace>:<key with {}>" (no field): the places are its own (spots), each labelled by a number, its name the
    // text of that key with the number in it.
    std::string placesTable, placesField, placesNames;
    bool placesNumbered() const { return placesTable.contains("{}"); }
    std::vector<std::pair<std::string, std::string>> places;
    // Places of its own (map place "<label>" at=x,y,z lines, no table): a world location each, gone to by moving the
    // character there. For a game keeping its places out of DataTables. With type=, a pin of that map pin line's kind
    // (under map pins inline) rather than a travel place.
    struct Spot {
        std::string label;
        std::array<double, 3> at{};
        int type = -1; // -1: a travel place
        std::string id; // a pin's spawn id (32 hex digits), "" none: taken once the newest save no longer holds it
        bool pin() const { return type >= 0; }
    };
    std::vector<Spot> spots;
    static constexpr std::string_view kSpotRow = "@"; // the inner mapplace line's row word of such a place: "@x,y,z[/type[#id]]"
    static constexpr char kSpotType = '/', kSpotId = '#';
    // How a place is gone to (map travel line, after map places): the game's own travel, an actor of this class spawned
    // with this string field set to the row's name; empty: the character moved there at once.
    // Numbered places: an object of this class made, its field set to the place's number, then `travelFunction` called on it
    // with a structure whose World and Owner are the level and the character.
    std::string travelClass, travelField, travelFunction;
    // Where the character is, asked of the game (map project line, after it) rather than by the axes and scale: an
    // object of this class (a live one: a subsystem), its function taking a world location and the map's id (an FName;
    // several, comma-separated, for maps sharing the picture: the first that has the place) and giving the place on the
    // picture in fractions from its top left (0, 0 outside that map). For a map drawn out of true, its anchors only the
    // game knows.
    std::string projectClass, projectFunction, projectMap;
    // The level it is the map of (world=<its world's name>, several with commas: a level's variants), for a game whose
    // levels share their coordinates: the character and what is around are on it only there. "": any.
    std::string world;
    // In any case: the engine spells a name as it first met it.
    bool ofWorld(std::string_view name) const { return !name.empty() && ("," + lowered(world) + ",").contains("," + lowered(name) + ","); }
    // The heights it is the map of (heights=<lowest>,<highest>), for a game drawing several maps of one place, one above the
    // other, each to look at: what is at another height is on another map.
    double lowest = -std::numeric_limits<double>::infinity(), highest = std::numeric_limits<double>::infinity();
    bool atHeight(double height) const { return height >= lowest && height < highest; }
    // The layer's name as the game gives it (map label line, after it): a DataTable row's text field (an FText or a
    // localization key), read in the game's language; the label until then. Or labelTable is "<namespace>:<key>", no row; its {} the
    // number the label begins with ("12.3": 12).
    std::string labelTable, labelRow, labelField;
    // The region each place lies in (map regions line, after it): an object of this class (a live one), its function
    // taking a world location and giving a region's number, the row of that number (in its order, 0 none) of a
    // DataTable naming it by a text field; places in no region keep the layer's name. After them, visited=<function>:
    // that object's function taking a region's number and saying whether the player went there; the places of the
    // others are not uncovered yet (the map's spoiler-free filter).
    // Or outlined by actors with a spline (map regions outlines:<regionClass>): regionField is their text field holding the
    // key of the region's name, regionNamesClass.regionNamesFunction the static function giving the name.
    std::string regionClass, regionFunction, regionTable, regionField, regionVisited, regionNamesClass, regionNamesFunction;
    static constexpr std::string_view kOutlines = "outlines:";
    bool regionOutlines() const { return !regionNamesFunction.empty(); }
    // The game's own map pins (map pins line, after it): a DataTable's rows, each a pin with its world place (an FVector
    // field) and its type (a byte field), shown by kinds (map pin lines: the types, an icon, a label). Their state asked
    // of the game: a live object of pinsClass keeps the pins in a TMap at pinsMap (a 64-bit id first in each element,
    // pinsStride bytes apart); a library's functions give an id's world place and its state. A pin in state pinsDone
    // is taken; in one of pinsKnown, uncovered; in another or none, not yet.
    // With a database (pinsTable "sqlite:<its path in the game's .pak files>"), the kinds are its tables instead: each
    // row a pin, its name and its place in the table's own columns. Their state, when the game tells it, asked by name: a
    // function of a live object (pinsClass, pinsStateFunction) taking the row's name; pinsDone and pinsKnown as above.
    struct PinTable {
        std::string table, prefix, column; // "Table[:<its names' start>][?<a column, for the rows where it is not 0>]"
    };
    struct PinKind {
        std::vector<int> types;
        std::string icon, label;
        std::vector<PinTable> tables;
        // A static function giving a pin's name by its row's, and the game's own travel to it by that name; "" without.
        std::string namesClass, namesFunction, travelClass, travelFunction;
        bool stateless = false; // `state=none`: places the game keeps no state of (shops): always uncovered, never counted
    };
    static constexpr std::string_view kDatabase = "sqlite:";
    static constexpr std::string_view kInline = "inline"; // map pins inline: the pins are its map place ... type= lines
    bool pinsInline() const { return pinsTable == kInline; }
    // map pins inline state=saves:<folder>: the folder under the game's Saved folder whose newest .sav (its size, then
    // packed with Oodle) holds the ids of the spawns still in the world, each as a GUID (four little-endian ints).
    std::string pinsSaveFolder;
    static constexpr std::string_view kSaves = "saves:";
    static constexpr std::size_t kIdDigits = 32;
    static constexpr int kGone = 0, kThere = 1; // such a pin's state: its id no longer in the save (taken), still there
    static constexpr int kUnread = -1;          // a pin's state while no save was read (or it has no id)
    bool pinsDatabase() const { return pinsTable.starts_with(kDatabase); }
    // Or their state as the player's save has it: a table (name, state) of the SQLite database a property of the save file
    // holds, packed. The files: those the functions of pinsSlotsClass list (an array of entries starting with a slot's name),
    // the newest one read again each time the game writes it.
    std::string pinsSaveImage, pinsSaveTable, pinsSlotsClass;
    std::vector<std::string> pinsSlotsFunctions;
    bool pinsHaveState() const { return !pinsStateFunction.empty() || !pinsSaveTable.empty() || !pinsSaveFolder.empty(); } // else never taken, always uncovered
    std::string pinsTable, pinsPlace, pinsType, pinsClass, pinsLibrary, pinsPlaceFunction, pinsStateFunction;
    std::int32_t pinsMap = 0, pinsStride = 0;
    int pinsDone = -1;
    std::vector<int> pinsKnown;
    std::vector<PinKind> pinKinds;
    // The kind whose types hold `type` (a table's byte, an inline pin's type=), else pinKinds.end().
    std::vector<PinKind>::const_iterator kindOf(int type) const
    {
        return std::ranges::find_if(pinKinds, [&](const PinKind& kind) { return std::ranges::contains(kind.types, type); });
    }
    bool pinsSame = false; // `map pins same`: the pins and their kinds are those of the worldmap line before, copied here
};

// Where the game keeps the marker the player sets on its map, out of reflection: an object (the first live one of a
// class) and the offset of an FVector in it. The World page gets "Go to the map marker". After them, a call returning
// true while a marker is set (the game may keep the place of one taken away).
//     map marker MapMarkerSystem at=0x568 check=MapLibrary.IsMarkerSet {object:MapMarkerSystem}
// Or the game keeps the player's markers among its map's places, each its own record: "0x2A0[/16].0x4=0x240[/64].0x8>0x8:0x20",
// the ids of the player's (a table at 0x2A0, 16 bytes an entry, the id 4 bytes in) and the places (a table at 0x240, 64
// bytes an entry, the pointer to the record 8 bytes in, its id 8 bytes and its X, Y, Z, floats, 32 bytes in it).
struct MarkerRecord {
    std::int32_t ids = 0, idStride = 0, id = 0;
    std::int32_t places = 0, placeStride = 0, pointer = 0, recordId = 0, at = 0;
};
std::optional<MarkerRecord> markerRecord(std::string_view text);

struct ManifestMarker {
    std::string objectClass;
    std::int32_t offset = 0;
    std::optional<MarkerRecord> record; // instead of the offset
    std::string isSetClass, isSetFunction; // empty: none
    std::vector<std::string> isSetArgs;
};

// A number shown with an item's description: its label ("Weight") and the definition's field, or two for a range
// ("Base damage": min and max). A field the item's class lacks is left out. In a listed catalog, whose items have no
// definition to read: each item's number, by its id (detail Weight Bread=0.2,Medkit=0.1; one label's lines add up).
struct ManifestDetail {
    std::string label;
    std::vector<std::string> fields;
    std::map<std::string, double> values;
};

// Items a catalog lists by their ids (listed model), under the kind they are shown in.
struct ManifestListed {
    std::string id;
    std::string picture;  // the row of its picture (the id itself, or "id=Row")
    std::string textsOf;  // whose texts it takes when it has none of its own ("id:Other"); empty: its picture's row's
    bool operator==(const ManifestListed&) const = default;
};
struct ManifestKind {
    std::string category;
    std::vector<ManifestListed> items;
};

struct ManifestInventory {
    std::string owner;
    std::string catalogClass, tagField, titleField;
    std::string descriptionField; // optional: the definition's FText shown with the item (definitions only, not rows)
    std::string categoryField;    // optional, names model: the row's FText filing the item (catalog's fifth word)
    std::vector<ManifestDetail> details; // optional: numbers shown with it (definitions only)
    std::vector<std::string> excluded;
    // Names model: rows whose enum field holds one of these values (by name) are items one carries once at most.
    std::vector<std::pair<std::string, std::vector<std::string>>> unique;
    ManifestCall give, remove;
    ManifestCall gold; // optional: function empty if not given
    std::string currency; // the manifest's `currency <word>` (Manifest::currency), given by the module
    // Object model.
    std::string array;
    std::string definitionClass, definitionField;
    std::string countClass, countField;
    ManifestCall create;
    ManifestCall consume; // optional
    // Handle model.
    std::string itemsFunction;
    int itemSize = 0, itemDefinitionOffset = 0, itemCountOffset = 0;
    ManifestCall handle;
    ManifestCall locked; // optional
    // Rows model: catalogClass is the row structure.
    std::string rowDefinition, rowCount;
    std::vector<std::string> slots;
    // Names model: catalogClass is the row structure, an item's id its row's name (catalog's id
    // field "-") or that field of the row (a game whose rows are named in another language); the items
    // carried are objects of carriedClass owned by the inventory, with the id and quantity fields named.
    std::string carriedClass, carriedId, carriedCount;
    // Names model: more catalogs added the same way, each opened by a section line and given its own catalog, icon
    // (the field only: the main icon line's offsets serve), give and remove lines; their carried line names the owner's
    // function returning the ids carried (an array of names), each carried once.
    std::vector<ManifestInventory> sections;
    std::string carriedFunction; // a section's carried line
    // Optional: the field of an item's definition (or of its class defaults, rows model) holding its picture, an object
    // or soft object property to a Texture2D; then the offsets followed from that texture to the Direct3D texture:
    // UTexture::Resource, the resource's RHI texture, its native object. Not reflected: they depend on the engine version.
    std::string iconField;
    std::vector<std::int32_t> iconPath;
    // Listed model: the game keeps its items out of reflection (a database), so the manifest lists their ids, by kind.
    // catalogClass is the row structure of the table of pictures; `titled`, the static function giving the text of a key
    // (an item's id; the id and describeSuffix: its description); `counted`, the function giving how many are carried
    // (none, a game that tells it nowhere: its items are only added, no page of the carried ones).
    std::vector<ManifestKind> kinds;
    ManifestCall titled, counted;
    std::string describeSuffix; // "" without descriptions; with `{}`, a key the item's id is put in, as titleKey's
    // Listed model by localization keys (title=<namespace>:<key>): the engine's text of that key in that namespace (a
    // string table's), `{}` standing for the item's id (title=ST_Game:txt_goods_{}_title). titled is then empty. Several
    // keys, separated by |, are tried in turn (describeSuffix too).
    std::string titleSpace, titleKey;
    // Listed model: the pictures are assets by path, this followed by the path each item gives after its "=" (the
    // texture's object name added when that path has none: Food/T_bread is Food/T_bread.T_bread).
    std::string picturesPath;

    bool handles() const { return !itemsFunction.empty(); }
    bool rows() const { return !slots.empty(); }
    bool names() const { return !carriedClass.empty(); }
    bool listed() const { return !titled.function.empty() || !titleKey.empty(); }
    bool counts() const { return !listed() || !counted.function.empty(); } // what is carried can be told
    // Whether the game can take an item back: this catalog, or one of its sections, has a remove line.
    bool takesBack() const
    {
        return !remove.function.empty() || std::ranges::any_of(sections, [](const ManifestInventory& s) { return !s.remove.function.empty(); });
    }
};

// A game function the menu shows the result of ("show": a level) or calls from a button ("button": gain a level), on the
// first live object of a class, or the class default object when there is none (static functions).
// A button line "button <label> wait <ms>" calls nothing: the button's next lines run that many milliseconds later
// (a game function that finishes its work after it returns, the next line needing that work).
//     button "Save the game" SaveSubsystem Gather
//     button "Save the game" wait 2000
//     button "Save the game" SaveSubsystem WriteSlot text:Slot1
// A function written "0xD8[Backpack,Pouch/32].0xC:i32" (RawField) is no call: the one argument, a number, is written there,
// once, in each of these entries.
struct ManifestCommand {
    std::string label;             // "Gain a level": in quotes in the manifest when it has spaces
    std::string objectClass;       // "ProgressionSubsystem"; kWait for a wait line
    std::string function;          // "GrantLevel"; a wait line's milliseconds
    std::vector<std::string> args; // in parameter order: numbers, true or false
    static constexpr const char* kWait = "wait";
    static constexpr int kMostWaitMs = 10000; // a wait line's longest: a button still answering within seconds
    bool waits() const { return objectClass == kWait; }
};

// drawn=<class>.<field>[+<byte>]:<first>-<last>: the byte telling the weather the game draws by itself while playing, and
// the numbers that are one; another than the option's number (its last argument): the option is given again.
struct DrawnValue {
    std::string objectClass, field;
    int byte = 0; // in the field, a structure's
    int first = 0, last = 0;
    bool covers(int value) const { return value >= first && value <= last; }
};
std::optional<DrawnValue> parseDrawn(std::string_view text);

// A condition "{this>+0x..>+0x..}&<mask>": the number kept natively there has one of these bits; nullopt when not so written.
struct NativeBits {
    std::vector<std::int32_t> path;
    std::int32_t mask = 0;
};
std::optional<NativeBits> nativeBits(std::string_view word);

// A mark line's title (or named path) kept out of reflection, "+0x2B8>+0x0>+0x20@0x1234560/32": the whole number found
// from the object, each step but the last a pointer followed, is an entry of the game's table of texts, whose header
// (data, count) is at that address of the executable; an entry of that many bytes starts with its text (pointer, count):
// the catalog's item of that id, or a name to compare. nullopt when not so written.
struct NumberedText {
    static constexpr std::string_view kTable = "@0x"; // before the table's address
    std::vector<std::int32_t> path;
    std::int32_t table = 0, stride = 0;
};
std::optional<NumberedText> numberedText(std::string_view word);

// A localization key as a line names it, "<namespace>:<key>"; nullopt when not so written.
struct TextKey {
    std::string space, key;
    bool numbered() const { return key.contains("{}"); } // its {} a number's place
    std::string keyOf(std::string_view number) const { return replaced(key, "{}", number); }
};
std::optional<TextKey> textKey(std::string_view word);

// A mark line's title by a localization key, "Config.PlaceId@ST_Game:place_{}_name": the text of that key in that namespace,
// {} standing for the whole number at that path of fields (a place's id). nullopt when not so written.
struct KeyedTitle {
    std::string path;
    TextKey text;
};
std::optional<KeyedTitle> keyedTitle(std::string_view word);

// What an each line with loot= takes: the Auto loot page's rows in place of a switch. The object is an item, its line's call
// made when the player's choices let it through; or it is a bag, and the native call is made for each item let through,
// {item} its number.
// An item: the field naming it in the catalog, which gives its type (one of types=, '_' for a space; one the page does not
// list is taken) and, by the detail lines, its price and weight; or type=, the same for all the line's. owned=: a bool of its
// own, true for a theft. quest=always, in place of both: a quest's items, whatever they are. grades=: the item definition's
// field and the names of its values from 1, the lowest first.
//     loot=ground item=ItemName types=Weapons,Raw_food owned=Stolen? grades=Rarity:Common,Rare combat=Fighters
// A bag is a list of item numbers (its pointer, its count), `stride` bytes apart; an item's entry is found by its number in
// the game's table of items: blocks of so many entries, each block's first field the next one's address.
//     loot=bodies items={this>+0x310>+0x90}/24 entries=0xABCD20&0xFFFFFF[1024/96].0x8 id=+0x28@0xABCD30/32
//     needs=+0x30&4 quest=+0x31&8 full={pawn>+0x310>+0x1A4}
struct EachLoot {
    std::size_t source = 0; // xm::loot::kSources' index
    static constexpr std::string_view kAlways = "always"; // quest=, for an item
    std::string item, type, owned;
    bool allQuest = false; // the line's items are a quest's
    std::vector<std::string> types;
    std::string gradeField;
    std::vector<std::string> grades;
    std::string combat; // either kind: from the character, a bool true during a fight, or a number or a list then not empty, or a class's object's, "Class>field"; empty: not told
    // A bag's list by its fields, "Inventory/Items": structures whose field `item` is an item's class or definition; or what a
    // function of the inventory's answers, "Inventory/Items()".
    std::string rows;
    static constexpr std::string_view kAnswered = "()";
    // Such a path read: the object's field, then what is asked of the object there. Views into the path.
    struct Held {
        std::string_view holder, name;
        bool answered = false; // `name` is a function
        bool whole() const { return !holder.empty() && !name.empty(); }
    };
    static Held held(std::string_view path)
    {
        const bool answered = path.ends_with(kAnswered);
        path.remove_suffix(answered ? kAnswered.size() : 0);
        const std::size_t slash = path.rfind('/');
        return slash == std::string_view::npos ? Held{{}, path, answered} : Held{path.substr(0, slash), path.substr(slash + 1), answered};
    }
    bool answered() const { return held(rows).answered; }
    std::vector<std::string> open;   // rows: a function of that inventory's called first, its arguments after (what it holds drawn then)
    struct ByteIs {                  // a byte field of an item's definition, and the value asked
        std::string field;
        int value = 0;
    };
    std::optional<ByteIs> money, questIs; // coins; a quest's items
    std::vector<std::string> leave;  // bools, numbers or lists of the object: one true, not 0 or holding something, and it is left alone
    std::string at;                  // its field with the object that lies there (a body apart from what holds its things); empty: itself
    std::vector<std::int32_t> items; // a bag's list kept natively; that and rows empty: the object is the item
    std::int32_t stride = 0;
    struct Entries {
        std::int32_t table = 0; // from the executable's base
        std::int32_t mask = 0;  // the bits of a number that are its place
        std::int32_t block = 0, stride = 0, first = 0; // entries in a block, bytes each, where the first one is in it
    } entries;
    NumberedText id;                         // from the entry: the catalog's id
    std::optional<NativeBits> needs, quest;  // from the entry: only an item with one of these bits; one with these is a quest's
    struct Number { // a field, or offsets followed from where it is kept (with `exe`, the executable's base)
        bool exe = false;
        std::vector<std::int32_t> path;
        std::string field;
        bool native() const { return !path.empty(); }
    };
    std::optional<Number> full; // from the character: a number there (not -1), or a bool of theirs, while they carry too much
    std::optional<Number> load, limit; // the weight they carry and the most without that, floats
    std::optional<Number> count; // how many lie there together: from an item's entry, or a field of its row, or of the object; none: one
    std::vector<std::string> words;          // as written
    bool bag() const { return !items.empty() || !rows.empty(); }
};

// A switch that calls a game function on every object of a class (that class only, not those deriving from it: the
// player's own may derive from the others'), each object once while the switch is on, the ones that appear later too;
// when it goes off, the same function (or off='s) with the arguments after "/", if the line has them. After "if"
// ("unless": false), a function of the object that returns true for the objects to act on (a character present in the
// world); one for which it turns false is left, and acted on again when it turns true. Lines with one label share one
// switch, whose text is the label.
//     each Invisibility GuardAIAgent SetSensesEnabled false / true if HasPawn
struct ManifestEach {
    std::string label;
    std::string objectClass; // with a last "+": every class deriving from it too
    bool derived() const { return objectClass.ends_with('+'); }
    std::string className() const { return derived() ? objectClass.substr(0, objectClass.size() - 1) : objectClass; }
    std::string function;
    std::vector<std::string> onArgs, offArgs;
    bool restores = false; // the line has "/" or off=: something to call when the switch goes off
    std::string offFunction; // off=<function>: that one called then, not the same (one switches on, another off); "" the same
    // After "if" or "unless", one after the other: the object is acted on while every one holds; none: every object. A
    // condition "Class>Function" asks that other object (a command class's, as a line's own) instead of the one acted on;
    // "{pawn}" among any arguments is the player's character.
    struct Condition {
        std::string asked; // the function, or a Bool field
        std::vector<std::string> args;
        bool negated = false; // "unless": holds while it returns false
        // "<n" as its last word: the function returns a number, the condition holds while it is below n (a count kept topped up).
        std::optional<double> below;
        std::optional<double> above; // "m<n": and above m (0<120: only what is carried); never without below
        bool asksBits() const { return asked.starts_with(kThisPath); } // read natively (NativeBits), no function asked
    };
    std::vector<Condition> conditions;
    static constexpr std::string_view kPawn = "{pawn}"; // among any arguments: the player's character
    // "{pawn>+0x230>+0x90>+0x44}", among any arguments: the whole number (4 bytes) kept natively there, each step but
    // the last a pointer followed (the number of the item worn). None (-1, or a step unread): the call is not made.
    static constexpr std::string_view kPawnPath = "{pawn>";
    static constexpr std::string_view kThisPath = "{this>"; // the same from the object acted on
    static constexpr std::string_view kExePath = "{exe>";   // the same from the executable's base
    // A function written "exe:0x<address>": the game's native code at that address of its executable (needs a build line),
    // for what no reflected function does. Its arguments, one word "with=<a>,<b>", kMostNative at most: whole numbers, true or
    // false, "{pawn}" and the paths above, "exe:0x<address>" the pointer kept there, "out" a place for an answer nobody reads.
    //     each "Auto loot" Item_C exe:0x1234 with=exe:0x5678,out,{pawn>+0x230>+0x8},{this>+0x310>+0x8},true near 5
    static constexpr std::string_view kExe = "exe:0x";
    static constexpr std::string_view kWith = "with="; // or the arguments of a loot= line's function, when it holds items
    bool withWord = false; // so written
    static constexpr std::string_view kOut = "out";
    static constexpr std::string_view kItem = "{item}"; // with loot=: the number of the item taken, or its row
    static constexpr std::string_view kBag = "{bag}";   // with loot= and rows: the object whose list it is
    // With rows too: "{item>Find}" what that function of the bag's answers given the item, "{item/Count}" a number of its row,
    // "{pawn/Pack}" an object of the character's.
    static constexpr std::string_view kItemAsked = "{item>", kItemField = "{item/", kPawnField = "{pawn/";
    static std::optional<std::string> inWord(std::string_view word, std::string_view opening) // "Find" of "{item>Find}"
    {
        const bool whole = word.starts_with(opening) && word.ends_with('}') && word.size() > opening.size() + 1;
        return whole ? std::optional(std::string(word.substr(opening.size(), word.size() - opening.size() - 1))) : std::nullopt;
    }
    static constexpr std::size_t kMostNative = 8;
    bool native() const { return function.starts_with(kExe); }
    // "amounts=0,100,200" among the arguments: a choice of those instead of a switch, {amount} in them the one chosen; the
    // first is the game's own: called with it once when the choice comes back to it.
    std::vector<std::string> amounts;
    static constexpr std::string_view kAmount = "{amount}";
    // Whether they are factors (the game's own is 1, not an addition of 0): lines of one label then give the same ones.
    bool multiplies() const { return !amounts.empty() && amounts.front() == "1"; }
    // With factors, "{add*10000}" among the arguments of a function that adds: what the factor chosen adds to a number the
    // game counts in ten-thousandths (×1.5: 5000), less what this line gave before; "{add*-10000}" for one that lessens.
    // One object's line only ("Lib>"). What the game adds by itself meanwhile (an armor put on) stays. A switch, without amounts=, adds the unit itself.
    // The unit, or none for another word.
    static std::optional<double> addedUnit(std::string_view word);
    std::optional<EachLoot> loot; // loot=<source>: the Auto loot page's, not a switch
    double nearMetres = 0;     // "near <m>": only the objects within that many metres of the character (0: all)
    bool nearAhead = false;    // "near <m> ahead": and in front of them, as the game's own key takes things
    // A tag line ("tag <label> <class> <tags>"): these gameplay tags, comma-separated, added to each object as loose
    // tags while on, taken off when off; function and arguments unused.
    std::string tags;
};

// A switch under which the game's calls of a function about the player never reach it: the calls whose parameter holds
// the player's character, or the object a path of fields leads to from it, are dropped; the others go on. Lines with
// one label share one switch, whose text is the label.
//     block Invisibility OnSomeoneNoticed Actor              no AI learns it has seen or heard the player
//     block Invisibility BP_MarkEnemy Agent AgentComponent.Agent        nor makes the player's AI stub a hostile
// An answer line, under the same switch, makes a native function without parameters answer a fixed value (true,
// false or a number) to the blueprints and game calls asking it, as long as the switch is on:
//     answer Invisibility IsWatchedByGuards false                   stealing is never seen as risky
struct ManifestBlock {
    std::string label;
    std::string function;  // by name, in every class that has one
    std::string parameter; // the object parameter compared with the player's character; "" for an answer line
    std::vector<std::string> fromPlayer; // field names from the character to the object compared; empty: the character
    std::string answer;    // an answer line's value; "" for a block line
};

// A switch under which a field of every object of a class (or deriving from it) holds a value, the objects loaded later
// too; each one gets its own value back when the switch goes off. The field is a bool (true, false), an int, a float, a
// double, or an object or class reference (none: no object).
// Lines with one label share one switch, whose text is the label.
//     set "Unlimited item use" ThingDataAsset ConsumedOnUse false        items used are not consumed
// A switch that, while on, makes a blueprint pass another bool constant to a function: in every function of the
// blueprint class, each call to `callee` ("Class.Function") gets `value` for `parameter` instead of the constant
// written there.
//     literal "Free crafting" CraftingScreen_C WorkshopSystem.MakeItem bFree true
// The value may be a number instead, for a float or int constant (a timer's time, a quantity); `with <text>` keeps to the
// calls that also pass that text constant (the timer's function name), among a function called from many places.
//     literal "Easy parry" Combat_C KismetSystemLibrary.K2_SetTimer Time 0.3 with ParryOff
// The blueprint class may name one function ("Combat_C.TakeHit"): only its calls are changed. `let` in the function's
// place names a variable instead of a parameter: the constants that function gives it (every variable of that name,
// whatever its number: "Factor" for Factor_1 too). factors=<factors> in the value's place makes a choice of factors
// rather than a switch: each constant is its own times the factor chosen.
//     literal "Damage taken" Combat_C.TakeHit let Factor factors=1,0.5,0
// `none with <name>` for a variable: where it is given that name, it is given no name (a tag looked for is never found).
//     literal "Make friendly" Combat_C.SeeSomeone let Tag none with Hero
struct ManifestLiteral {
    static constexpr std::string_view kNone = "none"; // in the value's place: the name `with` gives, taken away
    static constexpr std::string_view kLet = "let"; // in the callee's place: a variable's constants
    std::string label;
    std::string blueprintClass;
    std::string function; // of that class; empty: all of them
    std::string callee;
    std::string parameter;
    bool value = true;
    std::optional<float> number; // a number constant's value, in place of the bool
    std::vector<float> factors;  // a choice of factors, in place of a value
    bool unnames = false;        // none, in place of a value
    std::string with;            // empty: every call; with none, the name taken away

    bool lets() const { return callee == kLet; }
    bool ofNumbers() const { return number || !factors.empty(); } // else of bools
};

// A switch that, while on, makes one of a class's own C++ functions do nothing (it returns at once, giving 0): the one
// at `offset` in its table of virtual functions, as the game's code reaches it (found by reading a function's native
// code). For what the game does natively, out of any blueprint's reach. The menu's own buttons still get it.
//     stop "Freeze the clock" ClockSystem 0x2A8
struct ManifestStop {
    std::string label;
    std::string objectClass;
    std::int32_t offset = 0;
};

// What the Overlay page marks around the player, one switch per label: the live objects of a class (an actor, or a
// component: then its actor), within the page's range, that pass every condition. "state": a byte reached by a path of
// fields from the object, and the values it must have (an interaction available, not used up; a rarity); "named": the
// object such a path leads to, by name (a loot table); "value": a number reached the same way (an item's price), for
// the page's minimum value; "+treasure": the treasure detector beeps for these. "title": the item definition a path leads to,
// whose title (the inventory's catalog) names the point; "rarity": a byte whose value colors it (junk, then common,
// superior, master, epic, unique, mythic; "lowest" and "quest" below); "stolen" and "locked": a bool that, set, marks it as theft or locked;
// "title" may lead to a name (FName) instead: the catalog's item of that id (a pickup naming its table row); "value" and
// "rarity" starting with '@' are read on the item definition the title found (on its class's defaults for a class);
// "highest": the rarity scale's top value, a higher one coloring nothing.
// "tagged": an array of names (FName) a path leads to holds that name (the game's own list of whom a character fights);
// "+neutral", "+friend": the others (syntax::MarkSide); they take neither the player's character nor one a
// +hostile line may mark. "hostile": only the characters the game lists as the player's enemies (the hostiles line), the object's actor tested;
// without a hostiles line, the line's conditions alone say who is an enemy (for the threat alert);
// "icon": what the marker shows (chest, gem, sword, swords, leaf, bag; a ring without);
// "bar": a value and its maximum (attributes of the Gameplay Ability System, or numbers), drawn as a bar, and the point
// left out when the value is 0 (dead); "posture": the same, a thinner bar under it (what is left before an enemy
// staggers), none while its maximum is 0. An object goes to the first line it passes.
// A path from the object may be several, '|': the first it has (classes of one line, each with its own field).
//     mark Caches +treasure ChestActor state Interaction/State 2-4 named Loot/Table HiddenLoot
//     mark Items PickupComponent state State 4-4 value Item/Price
struct ManifestDetect : syntax::MarkSide {
    struct Condition {
        std::string path;
        int min = 0, max = 255; // state
        std::string still;      // state told by a name: the object there has one of these (nameMatches) until used up
        std::string name;       // named: not empty; an object's name, or its class (several, '|'); several at a NumberedText path
        std::string tag;        // tagged: the name or array of names at the path is or holds it (or one of several, '|')
        bool own = false;       // own: the field's value is not its class's default (a boss's name), or kTitle
    };
    static constexpr std::string_view kTitle = "title"; // after `own`: the key its title is by has a text in the game
    std::string label;
    std::string objectClass;
    std::vector<Condition> conditions;
    std::string valuePath;
    std::string titlePath, rarityPath, stolenPath, lockedPath;
    // loot <name path> <table> and lootitem <row path>...: what it holds names it when its title path gives nothing:
    // the name (FName) at that path is a row of that DataTable (its object path); each row path, field by field, an
    // array's first element at each step, leads to an item's name in the catalog (its tag): the first found titles it.
    std::string lootPath, lootTable;
    std::vector<std::string> lootItems;
    // lootmoney <row path> <name>: a row with no item but money there (an array not empty) titles it with that name
    // (a game text: its .lang translates it).
    std::string lootMoneyPath, lootMoneyName;
    int rarityLowest = 0; // lowest: the rarity's value for junk, the first color
    int rarityQuest = -1; // quest: the rarity's value for quest items, their own color; -1 none
    int rarityHighest = -1; // highest: the scale's top; a value above it (a kind, not a rarity) colors nothing; -1 none
    std::string barPath, barMaxPath;
    std::string posturePath, postureMaxPath;
    std::string icon;
    bool treasure = false;
    bool onMap = false; // +map: the Map tab shows those met, remembered (a chest, an item: not taken yet, or taken)
    bool held = false; // +held: marked only while its title's number (NumberedText) leads to one: a chest emptied is not;
                       // without such a title, with loot: only if a lootitem path names something (a weapon, not the rest)
};

bool needsExe(const ManifestDetect& line); // a title or a named condition read so

// The recipes the player can make, for the Overlay page's herbalist: a function (of the first live object of a class)
// returning the known recipes as row indices into a DataTable the object holds (its field `table`), and the rows'
// ingredients field (a map: item definition -> how many). An ingredient is missing when a recipe asks more of it than
// the player carries.
//     recipes WorkshopSystem GetKnownRecipes RecipeTable Ingredients
struct ManifestRecipes {
    std::string objectClass;
    std::string function;
    std::string table;
    std::string ingredients;
};

// The Summon page: creatures made in front of the player through the game's own function (the summoner line), from
// definitions given by their class path, filed under a group; a quoted title, else the asset's name ("CreatureDef_Wolf"
// shows "Wolf"). The summoner's arguments are words, as a call's, and {definition} (the definition's class, as a soft
// class reference), {default:Field} (that field of the definition's default object, copied as it is), {place} (a point
// in front of the player, a vector) and {yaw} (the player's facing, degrees). An object returned that has an Activate
// function gets it called (an asynchronous action).
//     summoner SpawnAction Spawn {pawn} {definition} {default:FoeDefinition} {place} {yaw}
//     summon Beasts /Game/Creatures/Wolf/CreatureDef_Wolf.CreatureDef_Wolf_C "Grey wolf"
// A summoner table line names a DataTable of the game whose rows give a creature its picture (a soft reference to a
// texture) and its name in the game's language (an FText): a summon line takes them from the row it names after "row"
// (the inventory's icon offsets lead from the texture to the Direct3D one); the name only when the line has no title
// (a variant keeps its own, with its base's picture).
//     summoner table /Game/Codex/DT_Codex.DT_Codex Image Name
//     summon Beasts /Game/Creatures/Wolf/CreatureDef_Wolf.CreatureDef_Wolf_C "Grey wolf" row Wolf
struct ManifestSummon {
    static constexpr std::string_view kRowWord = "text:{row}"; // among the summoner's words: the line's row, given to the function
    static constexpr std::string_view kNoPicture = "-";          // "row Wolf=-": a name only, for a creature the game has no picture of
    std::string group;
    std::string path;
    std::string title; // empty: from the path
    std::string row;   // the summoner table's row giving its picture and name (and the game's id, {row}); empty: none
    std::string picture; // the row of its picture when it is another ("row Wolf=WolfPicture"); empty: `row`'s

    // The title shown: its own, else the asset's name without a type prefix (one ending in "Def", or in capitals) and
    // the class suffix, underscores as spaces ("/Game/A/CreatureDef_Wolf.CreatureDef_Wolf_C": "Wolf").
    std::string shownTitle() const;
};

// set <label> <class> <field> <value> [where <field>=<name>[,<name>...]] [watch]. The field may lead through containers:
// "Name[]" each element of an array, "Name{}" each value of a map ("ItemGroups[].Items[].MostHeld"); after `where`,
// only the elements whose field there (beside the last one) is an object, a name or a gameplay tag of one of those
// names, or, with `key`, the map values whose key is.
//     set "No panic shouts" ReactionsConfig Overrides{}.Limit 0 where key=VoiceSet.Danger.Base
// Whether an object's name is one of `patterns`, comma-separated ("Hero_*_A**,Hero_*_B"): "*" stands for any run of
// characters but "_", "**" for any run.
bool nameMatches(std::string_view patterns, std::string_view name);

struct ManifestSet {
    std::string label;
    std::string objectClass;
    std::string field;
    std::string value;
    bool watch = false; // "watch": new objects looked for every second (a menu's widgets, made at each opening), not 15 s
    std::string whereField;              // empty: every element
    std::vector<std::string> whereNames; // what that field names, one of them
    static constexpr std::string_view kWhereKey = "key"; // the where field that names a map value's key

    // Whether the field leads through an array or a map ("[]", "{}").
    static constexpr std::string_view kEachValue = "{}";   // after a map's name: each of its values
    static constexpr std::string_view kEachElement = "[]"; // after an array's name: each of its elements
    bool nested() const { return field.find(kEachElement) != std::string::npos || field.find(kEachValue) != std::string::npos; }

    // Whether a choice's field is in a table of the game's executable (exeField()), the word `exe` in the class's place.
    bool inExe() const { return objectClass == kInExecutable; }
};

// hold pausewand <label> view=<slot> [+projection] eyes=<bone>,<ahead>,<up> [+headless] [hide=<part>,...] [facing=<part>,<function>,<arguments>,<function>] [with=<bool>,!<bool>,...] [unless=<bool>,...]:
// the world drawn from the character's eyes while on, in a game seen from behind them.
// hold pausewand <label> view=<slot> [+projection] behind=<back>,<right>,<up> [shades=<collection>.<name>:<number>,...] [wears=<mesh>[:<body>|...],...] [bends=<most degrees>,<the eyes' bone>,<back bone>|...,<head bone>,<carried bone>|...] [shrinks=<widget class>:<scale>,...] [with=...] [unless=...]:
// the other way round, seen from behind them in a game seen from their eyes.
struct ManifestEyes {
    std::string label;
    int slot = 0;                    // ULocalPlayer::GetViewPoint's, in the local player's virtual table
    bool projection = false;         // or GetProjectionData's, in a build where that one holds a copy of the other, not a call
    std::string bone;                // the head's, in the character's body
    double ahead = 0, up = 0;        // cm from it to the eyes, along the look and across it
    bool headless = false;           // that bone hidden, with all that follows it: a body of one piece
    std::vector<std::string> hidden; // the body's parts the character does not see, with what hangs on them
    // The character made to face where they look: a part of theirs (or `pawn`), its function called as the view goes to the
    // eyes, and the one given its answer back after (0 when it answers nothing). Empty: the game does it, or not at all.
    struct Facing {
        std::string part, take, giveBack;
        std::vector<std::string> args; // the first one's
    };
    std::optional<Facing> facing;
    struct Held {
        std::string path; // of a bool, from the character
        bool value = true;
    };
    std::vector<Held> held;          // with=: given that value while the view is at the eyes, their own after
    std::vector<std::string> filmed; // unless=: paths of bools from the character, or "<Function>()" of theirs without arguments, the game's
                                     // view while one is true (a dialogue it films without looking at something else)
    struct Behind {
        double back = 0, right = 0, up = 0; // cm from the eyes, across the look; up the world's
    };
    std::optional<Behind> behind; // the view goes there, instead of `bone`, `ahead`, `up`, `headless`, `hidden` and `facing`
    struct Shade { // a number of a material parameter collection, given that value while the view is outside, its own after
        std::string collection, name;
        double value = 0;
    };
    std::vector<Shade> shades;
    struct Worn { // a mesh put on the character's body while the view is outside, following its moves
        std::string asset;               // "/Game/<path>/<name>.<name>"
        std::vector<std::string> bodies; // only on those meshes of the body; empty: on all
    };
    std::vector<Worn> worn;
    // The body bends by a few degrees only while the view is outside (unbent.hpp): its bones.
    struct Bends {
        double most = 0; // degrees; 0: as the game bends it
        std::string eyes, head;
        std::vector<std::string> back;    // from the lowest; the game turns the last with the look
        std::vector<std::string> carried; // that keep the look: the arms, what they hold
    };
    Bends bends;
    struct Shrunk { // a widget of the game's, a crosshair, drawn at that scale while the view is outside
        std::string widget; // its class
        double scale = 1;
    };
    std::vector<Shrunk> shrunk;
};

// choice <label> <option> <class> <field> <value>: one option of a choice row, the set line its option gives while
// chosen. The first option of a label is the game's own: nothing is set while it is chosen, and its lines say the values
// the game has. The field may be a hex offset and a size ("0x418:i32", i8, i32 or i64), for a value the game keeps out
// of reflection: written only while it holds one of the values the label's lines know.
// choice <label> <factors> <class> <field> times: a choice of factors ("1,1.25,1.5,2,3", the first 1: the game's own),
// the field (an int, a float or a double, by name) of every object of the class at its own value times the factor
// chosen (0 allowed, down to nothing; through containers, only those the game never rebuilds, such as a curve's keys: a
// rebuilt one's own 0 would pass for ours). Lines of
// one label give the same factors, and are all of this form or none.
//     choice "Fast run" 1,1.25,1.5,2,3 MovementProfile:DA_Run WalkConfig.BaseSpeedScale times
struct ManifestChoice {
    std::string option;
    ManifestSet set;
    std::vector<float> factors; // the times form's factors (its option and value unused); empty for an option's line
};
inline constexpr std::string_view kTimesChoice = "times"; // the value a factors= choice line is given: a choice of factors

// A choice's field by its offset and size ("0x1E8:i64"): past UObject's own fields and aligned to its size; nullopt for
// a field by name or one that is not so.
struct RawField {
    std::int32_t offset = 0;
    std::size_t size = 0; // in bytes: 1, 4 or 8
    // "0xD8[Backpack/32].0xC:i32": in the entry of that name of a table out of reflection, its header (data, count) at
    // `table`, its entries `stride` bytes each starting with their name (an FName); the offset is in the entry. Several
    // names, separated by commas: in each of these entries.
    std::int32_t table = -1; // -1: in the object itself
    std::int32_t stride = 0;
    std::vector<std::string> entries;
};
std::optional<RawField> rawField(std::string_view field);

// The address of an "exe:0x<address>" word (ManifestEach::kExe), from the executable's base; nullopt when not so written.
std::optional<std::uint32_t> exeAddress(std::string_view word);
// The offsets of an each line's "{this>+0x..>+0x..}" word (kThisPath), as pawnPath's.
std::optional<std::vector<std::int32_t>> thisPath(std::string_view word);
// The offsets of an each line's "{pawn>+0x..>+0x..}" word (kPawnPath), first to last; nullopt when not so written.
std::optional<std::vector<std::int32_t>> pawnPath(std::string_view word);

// A factors= choice's field in a table of the game's executable, its class the word `exe`: "0x1234560[/24].0x8>0x80:half",
// the table (data, count) at `table` from the executable's base, in each of its entries of `stride` bytes the pointer at
// `pointer`, and `inner` bytes past what it points to a half float (2 bytes); "[35,84-149/24]" takes these entries only,
// counted from 0 (`entries`, each a first and a last; none: every one). `:i32` for an int, `:float` for a float, `:1/float`
// for one the game divides by (its inverse is what is multiplied). More pointers may follow the first ("...0x8>0xC0>0x4:float",
// `pointers`). Past them, lists may lead to the number: "...0x8>0x18[0x4=1,5/96].0x8[/48].0x0:i32", the list (data, count) at 0x18, in each of its elements of 96
// bytes whose int at 0x4 is 1 or 5 the list at 0x8, and the int each of its elements of 48 bytes starts with. Such an
// address holds for one build of the game: the manifest needs its build line, and the choice is not offered on another
// build. nullopt when not so written.
struct ExeField {
    enum class Number { Half, Int, Float, Divisor }; // how it is written: `half`, `i32`, `float`, `1/float`
    // Numbers taken, each run a first and a last; none: every one.
    using Runs = std::vector<std::pair<std::int32_t, std::int32_t>>;
    static bool among(const Runs& runs, std::int32_t number)
    {
        return runs.empty() || std::ranges::any_of(runs, [&](const auto& run) { return run.first <= number && number <= run.second; });
    }
    struct List {
        std::int32_t at = 0, stride = 0, kindAt = -1; // kindAt -1: every element
        Runs kinds;
        bool takes(std::int32_t kind) const { return among(kinds, kind); }
    };
    std::int32_t table = 0, stride = 0, inner = 0;
    std::vector<std::int32_t> pointers; // the entry's, then each the one before it leads to
    Number number = Number::Half;
    Runs entries;
    std::vector<List> lists;
    bool takes(std::int32_t entry) const { return among(entries, entry); }
};
std::optional<ExeField> exeField(std::string_view field);

// The offsets of "+0x230>+0x90>+0x44", first to last; nullopt when not so written.
std::optional<std::vector<std::int32_t>> offsetSteps(std::string_view word);

// A hold line's field whose owner is `exe`: "+0x1234560>+0x40>+0x10>+0x8", from the executable's base a pointer followed
// at each step but the last, the place itself. For one build of the game, as an ExeField. nullopt when not so written.
std::optional<std::vector<std::int32_t>> exePath(std::string_view field);

// refresh <label> <class> <function>: after a choice row's option changes, the function (no arguments) is called on every
// live object of the class (that class exactly): a widget the game drew once from the value (a HUD's segment bar).
struct ManifestRefresh {
    std::string label;
    std::string objectClass;
    std::string function; // in quotes when it has spaces: "Setup Segment Display"
};

// Chances kept in maps of ranked keys (a loot table's rarities, Common to Unique), reached from an object by a path of
// fields: "Pools{}.ZoneTierPools{}.TierSettings[].TierChances", where {} is each value of a map and []
// each element of an array, the last a map of byte or int keys to floats. A tilt line is a choice of factors (×1: the game's own)
// that weighs each chance by the factor to the power of its rank, the lowest key ranked 0; an unlock line is a switch
// giving its chances to the keys a row leaves at 0 (gated by level). Lines of one object and path work together.
//     weights "Rarer loot" DropTiersDataAsset <path> tilt 1 3 0.25
//     weights "Locked rarities unlocked" DropTiersDataAsset <path> unlock 4=0.13 5=0.07 6=0.04
struct ManifestWeights {
    std::string label;
    bool whole = false;
    std::string owner; // a class (its first live object) or a path from the character, as a command's
    std::string path;
    bool tilt = false;                      // else unlock
    double lowest = 1, highest = 1, step = 0; // tilt
    std::vector<std::pair<int, double>> seeds; // unlock: key, chance
};

// Whether a factor (a scale's, a tilt's, a tablescale's) at `value` has left its 1, the game's own: by half a step or
// more, so that its 1 read back with a float's rounding still counts as 1. A number typed may be nearer to 1 than the steps.
inline bool offOne(float value, double step)
{
    return std::abs(value - 1.0f) >= std::min(static_cast<float>(step), 1 / syntax::kTypedParts) / 2;
}

// A field of every row of a DataTable (an int or a float: the experience a reward gives) at the game's own value times a
// factor chosen (×1: the game's own, given back), the table loaded by its path. Lines with the same label share one
// choice: the experience of the quests' table and of the combats' at once.
//     tablescale "Experience multiplier" /Game/Combat/DT_FightPrizes.DT_FightPrizes XP 1 10 0.5
struct ManifestTableScale {
    std::string label;
    std::string table; // the asset's path
    std::string field;
    double lowest = 1, highest = 1, step = 0;
};

// The line under a switch or a button of the player module, by the text the player reads in English ("Infinite Health"
// for a hold line labelled Health); without one, the row keeps its default line. Translated by the menu when its
// translations have the text.
//     describe "Unlimited item use" "Items used are not consumed."
//
// A function of the menu greyed out while a game value is true ("Free camera" while a battle is in progress), the reason
// shown in its place; a switch that is on is turned off.
struct ManifestCondition {
    std::string label;       // the row: "Free camera"
    std::string reason;      // "In combat"
    std::string objectClass; // as a command's: a class, or a path from the character
    std::string function;    // a function returning a bool, or a field
};

// base <name> exe=0x<address> [then=<n>] [disp=<n>] [next=<n>] [+code] <signature>: how to find again, in another build of
// the game (an update, another store's), an address of the executable that other lines name. The signature is a base
// line's, and must be there once only; then=<n>: what it leads to is code too, itself reading the address by a
// displacement n bytes in (a small function repeated for each table is told from the others by who calls it). On another
// build than the build line's, every line naming the address is read with the one found there; without it, it is left out.
// With one such line, every address of the executable the manifest names needs its own.
//     base Prices exe=0x1234560 disp=1 next=5 then=17 E8 ?? ?? ?? ?? 33 C0 8B 4A 60
struct ExeBase : memory::Base {
    std::uint32_t address = 0; // in the build line's build
    std::optional<int> then;
};

struct Manifest : syntax::ManifestHeader {
    int processEventSlot = -1; // -1: not given
    // movekeys inputsettings: the free camera and flying read the player's keys from the input settings' axis and
    // action mappings (Unreal 4's input), when the game has no Enhanced Input mappings. Without it: keys by position.
    // `+byplace`: this game takes a letter there by its place on a QWERTY keyboard, not by what it types.
    bool moveKeysFromInputSettings = false;
    bool moveKeysByPlace = false;
    // movekeys typed: a letter in the Enhanced Input mappings is the key that types it, not the key at its place on a
    // QWERTY keyboard (the default, as the first game with flying took them).
    bool moveKeysTyped = false;
    std::vector<ManifestValue> values;
    std::vector<ManifestEffect> effects;
    std::optional<ManifestEnemies> enemies;
    std::optional<ManifestHostiles> hostiles;
    std::optional<ManifestAttitude> attitude; // a hostiles line of the native form
    memory::StartPatches startPatches; // base and patch lines: the menu's own page's switches
    std::vector<ExeBase> exeBases; // base lines with exe=
    std::vector<std::uint32_t> lost; // read for another build (movedTo): what stands for the addresses not found there
    std::optional<ManifestArtwork> artwork;
    std::vector<ManifestWorldMap> worldMaps; // the Map tab's layers, in the order of their lines
    ManifestWorldMap everyMap; // what the map lines before the first worldmap say of every one: its name's key, numbered places, travel
    std::optional<ManifestMarker> marker;
    // Where the game shows its version, when its project's version is left as made ("1.0.0.0"): a text or string field
    // of an object, "Class:ObjectName" and the field ("gameversion TextBlock:VersionLabel Text"); its last word with a digit.
    std::optional<std::pair<std::string, std::string>> gameVersion;
    // title <world>: the game's title screen is the world (map) of that name, the one the engine's game viewport shows
    // there ("MainMenu"): Pausewand's logo is shown meanwhile. Empty: the module never says it.
    std::string titleWorld;
    std::optional<ManifestInventory> inventory;
    std::string currency; // `currency <word>`: the money's name ("groschen"), "" for gold
    // The version the game's publisher gives the build line's build ("1.0000001" in its patch notes), after the build on its line:
    // shown while that build runs, for a game whose executable and screens say no such version. "" if none.
    std::string buildVersion;
    std::vector<ManifestCommand> shows; // the Character page's values, then its buttons
    std::vector<ManifestCommand> calls;
    std::vector<ManifestEach> eaches;
    std::vector<ManifestSet> sets;
    std::vector<ManifestChoice> choices;
    std::vector<ManifestRefresh> refreshes;
    std::vector<ManifestWeights> weights;
    std::vector<ManifestTableScale> tableScales;
    // fov <class> <float field>: the field of view's degrees are added to that field of every object of the class (a
    // camera mode's own view, which the game moves towards), not to the view the camera manager gives. For a game whose
    // camera moves from the view of the frame before, which would take the degrees added there in again. Label and
    // value unused. The field may be a float the game keeps out of reflection, by its hex offset ("0x9D4"). The class's
    // default object is left alone: objects made from it would copy the degrees.
    //     fov CameraModeAsset Settings.ViewSettings.ViewAngle
    std::vector<ManifestSet> fovs;
    std::optional<ManifestEyes> eyes; // at most one
    std::vector<ManifestLiteral> literals;
    std::vector<ManifestStop> stops;
    std::vector<ManifestDetect> detects;
    // "overlayhide cursor": the Overlay page's marks are not drawn while the game shows its mouse cursor (its map, its
    // menus). Not for a game that always shows one (a tactics game).
    bool overlayHidesWithCursor = false;
    // "overlayhide <Function>()": nor while that function of the player's character, without arguments, answers true (a
    // talk the game keeps in first person); as many lines as there are such functions.
    std::vector<std::string> overlayHidesWhile;
    std::optional<ManifestRecipes> recipes;
    std::optional<ManifestCall> summoner;
    // summoner remove <path from the creature> <function> [arguments]: called once a summoned creature is dead or gone, on an
    // object reached from it (its spawner, destroyed so the game neither keeps nor saves it).
    std::optional<ManifestCall> unsummon;
    std::vector<ManifestSummon> summons;
    struct SummonTable {
        std::string path;    // the DataTable's object path; "-", a game without one: the two below are patterns, {} the line's row
        std::string picture; // its rows' soft texture field; or a texture's path ("/Game/UI/Beast_{}")
        std::string name;    // its rows' text field; or a localization key ("ST_Game:beast_{}_name")
        bool byPattern() const { return path == "-"; }
    };
    std::optional<SummonTable> summonTable;
    // order lines: the Player page's rows by their English text, in the order they are shown (within the values shown,
    // the buttons, then the switches; rows not named come after the named ones).
    std::vector<std::string> order;
    // world lines: rows of the Player page shown on the World page instead (after its buttons, before its switches).
    std::vector<std::string> world;
    // A button label's pick= (syntax::knownPick): one option of that action choice row rather than a row of its own.
    std::map<std::string, std::string> picks;
    std::optional<DrawnValue> drawn; // a pick=weather button's drawn=, for all of them
    std::vector<ManifestBlock> blocks;
    std::vector<ManifestCondition> conditions;
    // speed pin: the game sets the world's time itself (its slow motions) and so undoes the menu's game speed at once;
    // the menu then pins it, the world's own bounds (WorldSettings' Min and MaxGlobalTimeDilation) set to its speed.
    // The game's slow motions do not play while the speed is not 1.
    bool pinSpeed = false;
};

// nullopt and `error` set ("line 4: ...") if a line is malformed.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The manifest's text with the addresses of the executable it names written as those `found` gives for them.
std::string movedTo(std::string_view text, const std::map<std::uint32_t, std::uint32_t>& found);
// Whether words of a line name an address that was not found in the build the manifest is read for.
bool namesLost(const Manifest& manifest, std::string_view words);
// The manifest as text, read back identically by parseManifest, but for its base and patch lines, which are not written.
// `header` lines are written first, as comments.
std::string toText(const Manifest& manifest, const std::vector<std::string>& header = {});
// One "hold" line (a value, or with +effect or +grant an effect), without its end of line.
std::string toLine(const ManifestValue& value);
std::string toLine(const ManifestEffect& effect);

} // namespace xm
