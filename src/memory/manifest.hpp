// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest of a game read through its memory: values found from the executable's own code (a signature leading to
// a global's address), then followed through pointers. For an engine without names to read (no reflection, no console).
//
//     game My Game
//     exe MyGame.exe
//     engine memory
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> <label> [options] <payload>.
//
//     base <name> [disp=<n>] [next=<n>] <signature>   a global's address, found from code that reads it: the
//                                       signature's first match in the executable ("48 8B 05 ?? ?? ?? ?? 48 85 C0",
//                                       ?? any byte), the 32-bit displacement at disp bytes into it (3 by default)
//                                       added to the match's address plus next (7 by default: the instruction's end)
//     base <name> +code <signature>     a function's address: the signature's match itself (for give)
//     write [world] <label> <place> <hex>=<byte|int|float>:<number>...   a button on the Player page, or the World
//                                       page, writing those values at the place (plus each offset) once, a save in
//                                       ("HourBase 0 28=int:6 2C=int:0 30=int:0": the hour the game goes to)
//     hold [world] <label> [off=<n>] <place> <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>   a switch on the Player page (or
//                                       the World page) keeping that value there
//                                       while on (one byte, or four; bit: only those bits of the byte set, 0 the
//                                       lowest, the others left as the game has them), written again a few times a
//                                       second (a load remakes it); the game's own given back when off
//     holdmax <label> max=<hex> count=<n> <place>   a switch on the Player page keeping count ints in a row from the
//                                       place at their most, each one's read max= bytes further (gauges that empty
//                                       toward an effect: kept full), written again a few times a second
//     regen <label> max=<hex> <percents> <place>   a choice on the Player page (Off, then each percent): the int at the
//                                       place raised toward its most (the int max= bytes further) by that percent of it
//                                       a second, while above 0 ("max=4 0.5,1,2": health coming back)
//     multiplier [world] <label> <factors> <place>   a choice on the Player page, or the World page, multiplying the
//                                       float there by the one chosen (factors above 0, one of them 1, the default:
//                                       "1,1.5,2" or "0.25,0.5,1,2,4"): the game's own times it, written again a few
//                                       times a second (a load remakes it); 1 gives it back. +bonus: a number the
//                                       game adds to 1 (0.5: half as much again): that whole is multiplied
//     multiplier [world] <label> <factors> <Table> <byte|u16|int|float>@<hex>...   the same choice multiplying those
//                                       fields of every row of the table (params line): each row's own times it, rounded
//                                       and kept within the field's range ("FoeTable int@2C": the runes each foe
//                                       gives); 1 gives the rows' own back
//     patch <label> <base>[+<hex>] <hex byte>...   a switch on the Player page writing those bytes into the game's
//                                       code at a +code base's match (plus the offset) while on, its own bytes given
//                                       back when off; written with the game's other threads held (core/detour).
//                                       Lines of one label make one switch (a place each)
//     patch world <label> +menuopen ...   the same on the World page; +menuopen: written only while the menu is open too
//                                       (hold lines too: one of a patch line's label follows its switch);
//                                       +fullwidth: on as the game starts, the picture fills a wide screen (no black bands)
//     show <label> <byte|int|float> <place>   a value shown at the top of the Player page
//     amount <label> default=<n> <place> [with <place>]   an amount typed on the Player page, added to the int there at
//                                       each Enter (a negative one takes away; never below 0); with: what was added is
//                                       added to that int too (a level counting the attributes)
//     position <place>                  where the character stands: three floats there, x, y and z, read and written
//                                       (the World page's saved positions; with area)
//     area [tile=<size> [open=<hex>,...]] <place>        the int naming the map those coordinates belong to: a position is only gone
//                                       back to on the same one. With tile, a map cut into square tiles of that size:
//                                       the int's bytes, high to low, are the map, the tile's column and row, and a
//                                       part; the map is its first byte, and coordinates count from the map's corner
//                                       (x plus column times size, z plus row times size), across its tiles
//     located <place>                   where the character stands in the area's own frame, three floats, when the
//                                       position line's are in another (a physics block's): positions are saved from
//                                       these, and going back moves the position by the difference
//     title <place>                     an int, 0 while no save is loaded (the time played): with no character there
//                                       either (position line), the game's title screen: Pausewand's logo shown
// The Add items page, from the game's own tables and texts in memory (messages, params, items and give together):
//     messages <place>                  the game's texts: the place holds a pointer to a table of text files (FMG,
//                                       version 2), one per category, in the language the game runs in
//     params <place>                    the game's tables: the place holds the list of their entries (begin, end), each
//                                       its name and its rows (id, data)
//     items <Group> names=<n>[,<n>...] [captions=<n>[,<n>...]] kind=<hex> [icon=<hex>] [weight=<width>@<hex>]
//           [value=<width>@<hex>] [+nolevels] <Table> [filter]...   a group of
//                                       the page: the rows of that table named in a text category n (the first naming
//                                       it; an expansion's texts lie apart), captions their descriptions (after the
//                                       weight= and value= fields of the row, when given); given
//                                       as kind plus the row's id; +nolevels leaves out the names ending " +<n>" (a
//                                       better copy of another); a filter keeps the rows whose byte@<hex>, u16@<hex>
//                                       (in the row's data), id%<m> (the id modulo m) or digit<k> (the id's decimal
//                                       digit k, 0 the units) is one of the values given ("byte@3E=7,8"), or with
//                                       "!=" none of them ("byte@6C!=6,7")
//     raise <label> [above=<m>] [+lower] <Table> <byte|u16|int|float>@<hex>=<n>...   a switch on the Player page
//                                       raising that field of every row of the table (params line) to at least n
//                                       while on ("u16@3A=999": each item's most carried), only where the row's own
//                                       is above m (0 without above: a row at 0 stays; "above=1": a unique item stays
//                                       unique); +lower instead lowers the fields above n to it ("int@4=0": free
//                                       prices; no above= then); int is signed, float a number ("float@10=0"). A
//                                       row's own given back when off, where the game left n. Lines of one label make
//                                       one switch (a table each)
//     give <function> <place>           gives items: the base's function (+code) called with the pointer the place
//                                       holds, a request (1, the item, its quantity, -1, -1), a word to write and 0
//          [addon=<n> [icons=<n>[-<n>],...] [ids=<hex>[-<hex>],...]]   the Add items page keeps the items of the game's
//                                       paid add-on of that number on Steam to who owns it and has it installed: those
//                                       whose picture's number (icon=), or whose own (kind and row), is one of these
//     archives <name>... [addon=<name>] the game's archives beside its executable, each an index (<name>.bhd) whose blocks
//                                       its RSA public key (PEM, in the executable: tried in turn) decrypts, and its data
//                                       (<name>.bdt); addon= a paid add-on's, there only once it is installed
//     pictures <index> <data> <name>    the items' pictures: a container (its index and data's paths in the archives),
//                                       each picture a compressed texture file named so, {icon} its items line's icon
//                                       number ({icon:5}: padded with zeros to 5 digits)
//     tick <function>                   a function the game calls often on its own thread (+code): gives run there, in
//                                       the game's own flow, rather than on the module's thread beside it
// The Map pages (with the archives, params, eventflags, position and area tile= lines):
//     worldmap <label> area=<hex> world=<x>,<z>,<scale> tiles=<index>,<data> masks=<path>:<n> levels=<f>[:<du>:<dv>],...
//              pieces=<Table>:<ids> flag=<hex> <name>   a page drawing a map of the game's own: its tiles, pictures in
//                                       a container of the archives (index and data), each named so, {level} {x} {y}
//                                       (two digits, x right, y up) and {mask} (eight hex digits) put in; levels each
//                                       level of detail (most detailed first) against the first: its pixel = scale ×
//                                       the first's + (du, dv), y up (1 for the first itself); the
//                                       tile masks (an XML file, the n-th of the bundle at path, see archives) give the
//                                       pieces each tile depends on, bit k the k-th of the table's rows listed (ids, as
//                                       10-20,70), each obtained when its event flag (an int at flag in its row) is
//                                       set; the picture drawn is named with (pieces obtained AND the tile's mask).
//                                       area the map byte where the character's place shows on it, at the first
//                                       level's pixel ((x - <x>) * scale, (z - <z>) * scale) from the bottom left.
//                                       Several lines: the layers of one Map page (Tab changes it, it opens on the
//                                       character's); only=<hex>,... the map bytes a layer shows (an underground's),
//                                       each place of another map shown on the layer without only= of its frame;
//                                       +addon a paid add-on's land: no layer without the archives line's addon=
//                                       (never the first worldmap line)
//     map frames <Table> from=<hex>:<hex> to=<hex>:<hex>  the game's conversions between frames: each row of the table
//                                       a place in one map (an area int at the first offset, three floats at the
//                                       second) and the same place in another: a place in a map of no worldmap line
//                                       (a dungeon) turned into a worldmap's frame through them, three hops at most
// The Inventory page (with the Add items page's lines):
//     inventory size=<n> item=<hex> quantity=<hex> [levels=<n>] <place>   what the character carries: the place holds a
//                                       pointer to its entries, n bytes each, the item's id (as give takes it) and its
//                                       quantity at those offsets (32 bits each); levels: an item whose id is not in the
//                                       catalog is named after the one levels below it, its id modulo levels its "+"
//     inventorycount <place>            how many entries are used (an int), from the first
//     storage <place>                   what the character stored (its chest), entries as the inventory's; with
//     storagecount <place>              how many are used: with a tick line, a give the game refused is then told
//                                       apart (nothing more carried nor stored), rather than said added
// The Summon page (with the Add items page's lines): the items of a group summoned by writing the game's own request.
//     summoner <Group> <place> <field>=<value>... the page offers the items of that items line's group; Enter writes the
//                                       fields at the place, in their order, on the game's thread (a tick line). A field is
//                                       <hex>=<byte|int|float>:<value>, the value a number, {id} (the item's row) or
//                                       {row@<hex>} (an int of its row's data); or <hex>=position[+<x>,<y>,<z>]: the
//                                       position line's three floats, moved by those
//     summoner keep <function> <field>=<value>... if <field>=<value>...   after each call of the function (+code, its
//                                       arguments all in registers), when its first argument is a summon line's
//                                       place and every while field holds (relative to it, {id} the last summoned),
//                                       the fields are written there: what the game would undo kept
//     summoner remove <place> <field>=<value>... the Summon page's Remove: those fields written at the place
//     foes magic=<text> lists=<hex> parts=<n> kind=<hex>:<n> data=<hex> think=<hex> npc=<hex>   the characters the
//                                       treasurefiles lines' map files place (a part of that kind, its data's pointer,
//                                       there its AI's and its character's rows)
//     foes pictures <model>=<row>... a foe of that model shown with the icon of the item of that row (the ash's kind)
//     foes summon bosses=<Group> enemies=<Group> ash=<n>[,<n>...] buddy=<Table>:<n>:<hex>:<hex> npc=<Table> team=<hex>:<n>
//         life=<hex>:<n>[:<row>:<n>] names=<category>:<first>:<divisor>:<step>   those foes on the Summon page, named, in two groups
//                                       (bosses from that health up, scaled as that row's health is to the one written:
//                                       a mod may raise them all), through the first of those ashes the game has, summoned through the ash's summon, its row holding
//                                       the foe's character and AI for it; the World page's switch makes them allies
//     hold pausewand <label> shown=<function>,<hex> eyes=<function>,<n>,<cm ahead>,<cm up> [<option>...] <place>   the View
//                                       row: the world seen from the character's eyes (see Eyes, which says each option)
// The Overlay page (camera, characters and mark lines together): markers over the characters around the player.
//     camera <place> matrix=<hex> fov=<hex> [widest=<w>:<h>] [+yup]   the game's camera: at matrix, four rows of four
//                                       floats (its right, up and forward, then its place), at fov its vertical field
//                                       of view in radians; widest: the game's picture never wider than w:h (black
//                                       bands beside it on a wider screen: the overlay's arrows kept inside); +yup: the
//                                       game's y is up and its axes left-handed (turned into the page's z up)
//     characters <place> entry=<hex> position=<hops> [health=<hops> most=<hops> [posture=<hops>]] [name=<hex>:<Table>@<hex>:<n>] [friends=<hops>:<hex>]   the
//                                       characters around the player: the place holds a list's begin and end
//                                       pointers, entries of that size with a character's pointer first; from an
//                                       entry, comma-separated hops (as a place's) reach the character's three
//                                       floats, its health and most health (ints), and its posture (two floats: what
//                                       is left before it staggers, then its most). name: the int at that offset
//                                       of the character is a row of the table (params line), whose int at that
//                                       offset is a text of category n (messages line): its name, when it has one;
//                                       friends: another list (hops from the same base, then its entries' size), read
//                                       by the +friend marks only, where the first one leaves the summoned ones out
//     mark <label> icon=<icon> [+hostile|+neutral|+friend] <byte@<hex>=<n>,...|u16@<hex>=<n>,...>...   one switch of the page: the
//                                       characters whose fields (in the character itself) hold one of the values;
//                                       +hostile: enemies (health bars, the threat alert);
//                                       +neutral and +friend: the others (syntax::MarkSide); a dead one of the
//                                       three not marked;
//                                       +named / +unnamed: only the characters that have a name (the characters
//                                       line's name=), or none
//     overlayhide <place> bit:<n>        the Overlay page draws nothing while that bit of the byte there is set (one of
//                                       the game's menus or its map showing); several lines: any of them
//     assets <place> list=<hex> part=<hex> position=<hex>   the objects placed on the maps (chests, map
//                                       steles): the place holds a tree of the maps loaded (an MSVC std::map, its head
//                                       node's pointer: each node's key a map's int as the area line reads it, its
//                                       value a pointer), each map's objects a list of pointers at list= (begin, end),
//                                       each object's part a pointer at part=, the part's name a pointer to UTF-16
//                                       text first and its three floats at position= (in its own map's frame, turned
//                                       into the character's through the area, located and position lines)
//     mark <label> icon=<icon> +asset <prefix>...   a switch of the page over the assets line's objects whose name
//                                       starts with one of the prefixes ("+asset OBJ012_630 OBJ012_631": chests)
//     eventflags <place> divisor=<hex> size=<hex> blocks=<hex> tree=<hex>   the game's event flags: the place gives
//                                       their manager, holding at those offsets the divisor (flag / divisor: its
//                                       block's key, the rest its bit, the highest of a byte first), a block's bytes,
//                                       the blocks' array and an MSVC std::map's head node (key: a block's; value: a
//                                       mode, 1 a block of the array at the int 8 bytes in, 2 its own pointer there)
//     treasures magic=<text> lists=<hex> events=<n> parts=<n> kind=<hex>:<n> data=<hex> part=<hex> lot=<hex>
//                                       <Table>@<hex>   the treasures of the maps' files: each map's file found back
//                                       from one of its objects' parts (its first bytes the magic), its lists from
//                                       lists= (each a version int, a count plus one, a name, the entries' pointers,
//                                       the next list's), events= and parts= which ones; an event whose int at kind's
//                                       offset is n is a treasure, its data's pointer at data=, there its part's index
//                                       and its lot; the lot's row of the table holds the int of its taken flag.
//                                       entity=<hex> given=<entity>=<lot>,...: lots the game's scripts give, on the Map
//                                       tab where the part of that entity number stands (in a part, the offset of its
//                                       data that starts with the number): a creature that drops its item once
//     mark <label> icon=<icon> +treasure <prefix>...|* [<byte|u16>@<hex>=<n>,...]   a switch of the page over the
//                                       treasures not taken yet (eventflags line), their object's name starting with
//                                       one of the prefixes; with *, or filters alone, every treasure an earlier
//                                       +treasure mark does not take; filters on the lot's row ("byte@20=2,3,4": its
//                                       first item a weapon, an armour or a talisman)
//     kill <mark label>                 the Player page's Kill nearby enemies: the characters of that +hostile mark
//                                       line within 40 m of the position line's place get no health left (the
//                                       game's own death follows); with the characters line's health
//     fov <Table> <hex>                 the Pausewand page's Field of view: degrees added to the float at that offset
//                                       of every row of the table (params line), each row's own kept and given back
//                                       at +0°
//     flags [world] <label> <function> <place> <n>[-<n>],...   a button on the Player page, or the World page, setting
//                                       each event flag listed through the game's function (+code) on its thread (a
//                                       tick line):
//                                       called with the pointer the place holds, the flag's number's address and 1
//     describe <row text> <line>        an explanation under that row
//     section <title> <row text>...     those rows under a heading the player opens and closes
//
// A place: a base's name, maybe plus a hexadecimal offset ("Flags+C": the global itself, 12 bytes on), then
// hexadecimal offsets, each read through a pointer: "Data 8 6C" reads the pointer at Data, the one 8 bytes into what
// it points at, and stops 0x6C bytes into that.
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/manifest_syntax.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::memory {

constexpr int kDefaultDisplacement = 3; // "48 8B 05 <disp32>": a mov from a global, its displacement after 3 bytes
constexpr int kDefaultNext = 7;         // and its end, where the displacement counts from

struct Base {
    std::string name;
    std::string signature;
    int displacement = kDefaultDisplacement;
    int next = kDefaultNext;
    bool code = false; // +code: the match itself, a function
};

// An items line's filter: which field of a row, and the values kept.
struct ItemFilter {
    enum class Field { Byte, U16, IdModulo, Digit } field = Field::Byte;
    std::uint32_t at = 0; // the byte's or u16's offset in the row, the modulo, or the digit's rank
    std::vector<std::int64_t> values;
    bool negated = false; // written "!=": kept when the value is none of them
};

// A table's field, a raise line's or a multiplier line's: its width at `at` in each row, and a raise line's value
// (its bits: an int's two's complement, a float's).
struct TableField {
    enum class Width { Byte, U16, Int, Float } width = Width::Byte;
    std::uint32_t at = 0;
    std::uint32_t value = 0;
    std::uint8_t mask = 0;      // a raise line's bit:<n>: that bit of the byte alone, its value 0 or 1; 0 for a whole field
    std::uint32_t size() const; // its bytes
};

// Whether the field's value `a` is below `b` (both its bits), as the width reads them (an int signed).
bool below(const TableField& field, std::uint32_t a, std::uint32_t b);
// The field's value `own` (its bits) times factor, rounded and kept within the width's range.
std::uint32_t scaled(const TableField& field, std::uint32_t own, float factor);

struct ItemGroup {
    std::string group;
    std::string table;
    std::vector<int> names, captions; // text categories, the first naming a row winning
    std::uint32_t kind = 0;         // added to a row's id to name the item to give
    bool noLevels = false;
    std::optional<std::uint32_t> icon; // icon=<hex>: where a row's picture number lies (16 bits)
    std::string mapIcon;               // mapicon=<name>: its things' drawn icon on the Map tab (xm::knownIcon); "" a bag
    std::vector<ItemFilter> filters;
    std::optional<TableField> weight, value; // weight=, value=: shown beside the item's tile with its caption
};

// Whether every filter holds: byte@ and u16@ read through `byteAt` and `u16At`, id% and digit on `id` (an items line's
// rows, a mark line's characters).
bool holdsAll(const std::vector<ItemFilter>& filters, std::uint64_t id, const std::function<std::optional<std::uint8_t>(std::uint32_t)>& byteAt,
              const std::function<std::optional<std::uint16_t>(std::uint32_t)>& u16At);
// A pictures line's name for an icon number: {icon} replaced by it, {icon:<n>} padded with zeros to n digits.
std::string pictureName(const std::string& pattern, std::uint32_t icon);
// A worldmap line's picture name for a tile: {level}, {x} and {y} (two digits) and {mask} (eight hex digits) put in.
std::string mapTileName(const std::string& pattern, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t mask);
// A placed object's name from its model's on: "<part>-OBJ012_630_1" is OBJ012_630_1.
std::string_view modelName(std::string_view name);
// The row a placed object's model has in the objects' table, from its name: "OBJ012_630_9004" (or "<part>-OBJ012_630_1") is
// 12630, its first number a thousand times and its second; none for another name.
std::optional<std::uint32_t> modelRow(std::string_view name);
// Whether a name ends " +<digits>" (a better copy of another item).
bool leveled(std::u16string_view name);
// Whether the game names nothing: no text, a placeholder ("[ERROR]..."), or only spaces.
bool unnamed(std::u16string_view name);

// Where a value lies: a base's address plus offset, then each hop read through a pointer and added to.
struct Place {
    std::string base;
    std::uint32_t offset = 0;
    std::vector<std::uint32_t> hops;
};

enum class Kind { Byte, Int, Float };
constexpr std::size_t sizeOf(Kind kind)
{
    return kind == Kind::Byte ? 1 : 4;
}

struct Hold {
    bool world = false; // on the World page
    std::string label;
    Place place;
    Kind kind = Kind::Byte;
    std::uint32_t value = 0;         // its bits (a float's too)
    std::uint8_t bits = 0; // bit:<n>[,<n>...]: only those bits of the byte set (value 1); 0 for a whole value
    bool menuOpen = false; // +menuopen: held only while the menu is open too
    std::optional<std::uint32_t> off; // off=: given back when the game held the line's value already
    // loot= or type= (the chrome kit's): one of the game's own auto loot settings, held as the Auto loot page says while that
    // is on: `on`; `distance`, a float; a source's word (xm::loot::kSources); or a type of items ('_' written for a space).
    std::string loot, type;
    static constexpr std::string_view kLootOn = "on", kLootDistance = "distance";
    bool autoLoot() const { return !loot.empty() || !type.empty(); }
};

// A hold with near= and loot=: what auto loot takes from one source, by calling the game's own function on its thread.
// Lying things: nodes of the game's lists, each with its number (what the function is given after `manager`'s object),
// where it lies and its items. Plants (`part`): the objects a +gather mark finds, the function given that part of them
// while `button` (the game's "was it pressed?") is answered yes.
struct Loot {
    std::string label;
    std::size_t source = 0;       // xm::loot::kSources
    float within = 0;             // near=: metres, until the player says otherwise
    std::string function;         // a +code base
    std::vector<std::string> quest; // quest=: the items lines' groups left as quest items
    std::optional<Place> combat;  // combat=: a byte not 0 in a fight
    std::optional<Place> manager; // none for plants
    std::vector<std::uint32_t> lists; // in the manager's object: each list's first node, a node starting with the next one's
    std::uint32_t id = 0, area = 0, position = 0, count = 0, items = 0, itemSize = 0; // in a node; an entry starts with its item's id, then how many (ints)
    // chain=: the node before and the one after of those taken together, each a pointer; none without.
    std::optional<std::pair<std::uint32_t, std::uint32_t>> chain;
    std::uint32_t readyAt = 0;    // ready=: the byte and the mask of its bit set when it can be taken
    std::uint8_t readyBit = 0;
    std::uint32_t part = 0;
    std::string button;           // a +code base
};

// A holdmax line: ints in a row kept at their most, each one's read `max` bytes further.
struct HoldMax {
    std::string label;
    Place place;            // the first int
    std::uint32_t max = 0;  // the offset from an int to its most
    std::uint32_t count = 1; // ints in a row, 4 bytes apart
};

// A regen line: an int raised toward its most, by a percent of it each second, the rate chosen (Off first).
struct Regen {
    std::string label;
    std::vector<float> percents; // each above 0
    Place place;                 // the int
    std::uint32_t max = 0;       // the offset from it to its most
};

struct CodePatch {
    std::string label;
    Place place;                   // a +code base and an offset, no hops
    std::vector<std::uint8_t> bytes;
    bool world = false;            // on the World page
    bool menuOpen = false;         // +menuopen: written only while the menu is open too
    bool fullWidth = false;        // +fullwidth: on as the game starts, its picture fills the screen: the camera line's widest= aside
    bool pausewand = false;        // `patch pausewand`: its switch on the Pausewand page (the game's start: its logos)
};

struct Show {
    std::string label;
    Kind kind = Kind::Int;
    Place place;
};

struct Amount {
    std::string label;
    std::string amount; // its default, as written
    Place place;
    std::optional<Place> with; // with: the same amount added there too
};

struct Raise {
    std::string label, table;
    std::vector<TableField> fields;
    std::uint32_t above = 0; // only fields whose own value is above it raised (above=)
    bool lower = false;      // +lower: the fields above their value lowered to it
    bool all = false;        // +all: the fields at 0 raised too (a field whose 0 means "not used")
};

struct Multiplier {
    bool world = false; // on the World page
    std::string label;
    std::vector<float> factors;
    Place place;
    bool bonus = false; // +bonus: the place's number is added to 1 by the game, so that whole is multiplied
    std::string table;  // a table's fields instead of the place: every row's (fields)
    std::vector<TableField> fields;
    // from=<Table>:int@<hex>: only the rows whose id that int holds in a row of that table kept by the filters (the
    // effects the consumables give).
    struct Source {
        std::string table;
        TableField field;
        std::vector<ItemFilter> filters;
    };
    std::optional<Source> from;
    // events=<n>:<type>:<first>: the place is a list of n animation events files (memory/timeact): how long their events
    // of that type with that first int last.
    struct Events {
        std::uint32_t files = 0, type = 0;
        std::int32_t first = 0;
    };
    std::optional<Events> events;
    // rows=<hex>:<name>,<name>...: the place is an engine's list, each row that many bytes and its name first: the
    // fields of the rows whose name starts with one of those.
    struct Rows {
        std::uint32_t size = 0;
        std::vector<std::string> names;
    };
    std::optional<Rows> rows;
};

// A field a summoner, summoner keep or summoner remove line writes, or an if condition reads.
struct SummonField {
    enum class Source { Number, Id, RowInt, Position } source = Source::Number;
    std::uint32_t at = 0;     // in the place
    Kind kind = Kind::Int;
    std::uint32_t number = 0; // Number: its bits (a float's too)
    std::uint32_t rowAt = 0;  // RowInt: the int's offset in the item's row
    float moved[3] = {};      // Position: added to the position's x, y and z
};

struct Summon {
    std::string group; // an items line's
    Place place;
    std::vector<SummonField> fields;
};

struct SummonKeep {
    std::string function; // a base, +code
    std::vector<SummonField> fields, conditions;
};

struct Unsummon {
    Place place;
    std::vector<SummonField> fields;
};

// A write line: a button writing numbers at a place.
struct Write {
    bool world = false; // on the World page
    std::string label;
    Place place;
    std::vector<SummonField> fields; // numbers only
    std::string pick; // pick= (syntax::knownPick): one option of that choice row rather than a row
};

struct Camera {
    Place place;
    std::uint32_t matrix = 0, fov = 0;
    bool yUp = false;
    double widest = 0; // widest=W:H: the game's picture at most that wide (black bands beside on a wider screen); 0 any
};

// The free camera (freecamera, freecamera move and freecamera hold lines): a camera of the game driven from the module,
// turned as the camera line's (the game's own, which the mouse still turns) and moved by the game's own movement input
// (the player's keys as the game reads them), while the holds keep the game showing it and the character still.
struct FreeCamera {
    Place view; // the camera driven: its matrix at the camera line's offset
    Place move; // the game's movement input: left at 0, back at 8 (floats, -1 to 1)
    // freecamera actions: the game's own action requests (64 bits, the player's keys as the game reads them), the bits
    // that move the camera up, down and faster; none without the line.
    std::optional<Place> actions;
    int up = -1, down = -1, fast = -1;
    struct Held {
        Place place;
        Kind kind = Kind::Int;
        std::uint32_t value = 0; // its bits (a float's too)
    };
    std::vector<Held> holds; // held while on, each one's own given back when off
};

// A character's name: its row id (an int in the character), the table's int naming it, its text category.
struct CharacterName {
    std::uint32_t at = 0;
    std::string table;
    std::uint32_t rowAt = 0;
    int category = 0;
};

// A list of characters: where its begin and end pointers lie, and the size of an entry.
struct CharacterList {
    Place place;
    std::uint32_t entry = 0;
};

struct Characters {
    CharacterList list;
    Place position, health, most; // from an entry (no base): hops, the first reading the character's pointer
    Place posture;                // the same: two floats, what is left before a stagger, then its most; no hops for none
    std::optional<CharacterName> name;
    std::optional<CharacterList> friends; // friends=: the list the +friend marks read
};

struct MarkLine : syntax::MarkSide {
    std::string label, icon;
    std::vector<ItemFilter> filters; // byte@ / u16@ of the character (of a +treasure mark: of the lot's row)
    enum class Named { Any, Named, Unnamed } named = Named::Any; // +named / +unnamed: by the characters line's name=
    std::vector<std::string> assets; // +asset: the assets line's objects whose name starts with one of them, not characters
    bool gather = false;             // +gather: the assets line's objects to gather, by `assets` (none, written *: the rest)
    bool treasure = false;           // +treasure: the treasures not taken, by `assets` (none, written *: those no earlier mark takes)
    // +table: the rows of a params table, each a place on the maps: its map (three bytes at `map`: the map, the tile's
    // column and row) and its position there (three floats at `position`); `filters` on the row (sites of grace);
    // name=: its name, a text id (an int at `nameAt`) in that text category (the Map page shows it); region=: the
    // region it lies in, the same way (the places near it on the Map tab said to lie there).
    struct Table {
        std::string name;
        std::uint32_t map = 0, position = 0;
        // Text categories, one or several: the first that has the text names it (an expansion's texts lie apart).
        std::optional<std::uint32_t> nameAt;
        std::vector<int> nameCategories;
        std::optional<std::uint32_t> regionAt;
        std::vector<int> regionCategories;
        // rows=: these rows alone, each done with (a foe defeated, left out then) once its event flag is set, and named by
        // a text id of `rowsCategories`, the table naming none. Empty: every row.
        struct Row {
            std::uint64_t id = 0;
            std::int32_t text = 0;
            std::uint32_t flag = 0;
        };
        std::vector<Row> rows;
        std::vector<int> rowsCategories;
        // +landmark: places known by name alone (a church, a ruin), on the Map tab only: their height may be anything, so
        // the character is never sent there.
        bool landmark = false;
        bool listed() const { return !rows.empty(); }             // rows= alone, each until it is done with
        bool travels() const { return !listed() && !landmark; }   // each row a place one travels to (a site of grace)
    };
    std::optional<Table> table;
    bool objects() const { return !assets.empty() || gather || treasure || table; } // the maps' objects or places, not characters
};

// The eventflags line: where the game's event flags are read.
struct EventFlags {
    Place place;                                            // gives the flags' manager
    std::uint32_t divisor = 0, size = 0, blocks = 0, tree = 0; // offsets in it (see the line)
};

// The treasures line: the treasure events of the maps' files.
struct Treasures {
    std::string magic;                   // a map file's first bytes
    std::uint32_t lists = 0, events = 0, parts = 0; // the first list's offset; which lists hold events and parts
    std::uint32_t kindAt = 0, kind = 0;  // a treasure event: that int at that offset
    std::uint32_t data = 0, part = 0, lot = 0; // its data's pointer; there, its part's index and its lot
    std::string table;                   // the lots' table (params line)
    std::uint32_t flag = 0;              // in a lot's row: its taken flag's int
    std::uint32_t position = 0;          // in a part: its position (three floats); 0: not read from map files
    // A lot's first item, to name a treasure (names=): its id's int and its kind's byte in the lot's row, and each kind's
    // text category (the messages line's); none: unnamed.
    std::optional<std::uint32_t> itemAt;
    std::uint32_t itemKindAt = 0;
    std::vector<std::pair<std::uint32_t, int>> itemTexts;
    // given=: lots no event of the map's files holds, the game's scripts giving them where a part of that entity number
    // stands (a creature that drops its item once); `entity`: in a part, the offset of its data starting with that number.
    std::uint32_t entity = 0;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> given; // the entity's number, its lot
};

// A treasurefiles line: the map files to read the treasures of, from the game's archives (the Map tab's). Their path with
// {a} {b} {c} {d} two digits each, every value of each range tried; the four numbers also make the map's area int.
struct TreasureFiles {
    std::string path;
    std::array<std::vector<std::pair<std::uint32_t, std::uint32_t>>, 4> ranges; // inclusive, by letter
};

// The foes line: the characters placed on the maps (the treasurefiles lines' files), for the Summon page: a map file's
// lists as the treasures line reads them, the parts in list `parts`, a character one with `kind` at `kindAt`, its data's
// pointer at `data`, there its AI's row id at `think` and its character's row id at `npc`.
struct Foes {
    std::string magic;
    std::uint32_t lists = 0, parts = 0, kindAt = 0, kind = 0, data = 0, think = 0, npc = 0;
};

// The foes summon line: a foe of the foes line summoned through a spirit's summon. The summoner line's item `ash` (its row
// id, the first of `ashes` among the items) is summoned while row `buddy` of `buddyTable`, theirs, holds the foe's character and AI (at `buddyNpc`, `buddyThink`),
// given back after. In `npcTable` (a character's row): its team's byte at `teamAt`, set to `ally` while an ally is
// summoned (else the foe's own: hostile), its health at `lifeAt` (a boss from `boss` up, times row `scaleRow`'s health over
// `scaleLife`, when given). Named from text category
// `nameCategory`: a character of model id / `modelDivisor` named by the first text from nameBase + model × modelStep on,
// modelStep ids; a foe without a name is left out. `bosses` and `enemies`: the Summon page's groups.
struct FoeSummon {
    std::string bosses, enemies;
    std::vector<std::uint32_t> ashes;
    std::uint32_t buddy = 0;
    std::string buddyTable;
    std::uint32_t buddyNpc = 0, buddyThink = 0;
    std::string npcTable;
    std::uint32_t teamAt = 0, ally = 0, lifeAt = 0, boss = 0;
    std::uint32_t scaleRow = 0, scaleLife = 0; // 0: not scaled
    int nameCategory = 0;
    std::uint32_t nameBase = 0, modelDivisor = 1, modelStep = 1;
};

// The assets line: where the objects placed on the maps are.
struct Assets {
    Place tree;                                 // holds the tree's head node pointer
    std::uint32_t list = 0, part = 0, position = 0; // in a map's value, an object, its part
    // gather= and gathered=, for +gather marks: the objects' table (modelRow) and where its rows hold the lot a model gives
    // when gathered; the object's byte and the mask of its bit set once it is.
    std::string gatherTable;
    std::uint32_t gatherLot = 0, gatheredAt = 0;
    std::uint8_t gatheredBit = 0;
};

// hold pausewand <label> shown=<function>,<hex> eyes=<function>,<n>,<cm ahead>,<cm up>
//     [hide=<hex>,<hex>,<hex>,<hex>:<n>,...] [masks=<hex>,<hex>:<bit>,...]
//     [turn=<function>,<hex>,<function>,<hex> [free=<hex>,...:<hex>[/<hex>,...:<hex>]...]]
//     [follow=<function>,<hex>,<hex>,<hex>,<hex>] [fades=<function>] <place>:
// a game seen from behind its character seen from their eyes, once in a manifest. The functions are +code bases, their
// arguments all in registers, run as they were.
struct Eyes {
    std::string label;
    Place character; // the character itself (a place ending on 0)
    // shown=: the function that settles the camera drawn, and where its first argument holds that camera's pointer. Its
    // matrix where the camera line says; only a camera turned and placed as that line's is moved: another one films a scene.
    std::string shown;
    std::uint32_t shownAt = 0;
    // eyes=: the function (character, matrix, point's number by address, 1) writing where a point of their skeleton is (the
    // head's), then how far from it the eyes are, along the look and up, in centimetres.
    std::string point;
    std::uint32_t pointId = 0;
    double ahead = 0, up = 0;
    // hide=: in the character, the pointer of their model; in it, the first of its parts' pointers; in a part, the
    // pointer of what is drawn; in that, a number whose bit 0 is set while it is; then the parts not drawn meanwhile.
    std::uint32_t model = 0, parts = 0, drawn = 0, flags = 0;
    std::vector<std::uint32_t> hidden;
    // masks=: in the character, the pointer to bytes; those bits of them set meanwhile (a hood part of what the body wears).
    std::uint32_t masksAt = 0;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> masks; // a byte's offset, a bit as a mask
    // turn=: the function that follows the character's locked target, the byte of its first argument not 0 while they have
    // one; the function (character, bool) that makes them face a target, and where they keep its place (four floats). With
    // no target, they are made to face what the player looks at, while every byte of free= holds its value.
    struct Turn {
        std::string targets;
        std::uint32_t locked = 0;
        std::string face;
        std::uint32_t at = 0;
        std::vector<std::pair<std::vector<std::uint32_t>, std::uint8_t>> free; // free=: reached from the character
    };
    std::optional<Turn> turn;
    // follow=: the function that makes the camera line's camera follow the character, that camera's pointer to what
    // follows; in it, a byte not 0 while it trails behind, and its look's lowest and highest angles (floats, radians).
    struct Follow {
        std::string function;
        std::uint32_t at = 0, trails = 0, lowest = 0, highest = 0;
    };
    std::optional<Follow> follow;
    std::string fades; // fades=: the function telling whether a model near the camera fades; "no" meanwhile
};

inline constexpr std::size_t kMostTalkNumbers = 8; // a talk line's numbers, at most: the game's events take a few

struct Manifest : syntax::ManifestHeader {
    std::vector<Base> bases;
    std::vector<Hold> holds;
    std::vector<HoldMax> holdMaxes; // holdmax lines
    std::vector<Loot> loots;         // hold lines with near=: the Auto loot page
    std::vector<Regen> regens;       // regen lines
    std::vector<CodePatch> patches; // patch lines
    std::vector<Show> shows;
    std::vector<Amount> amounts;
    std::vector<Multiplier> multipliers;
    std::vector<Raise> raises;           // raise lines: with params
    std::optional<Place> position, area; // position and area lines: both or neither
    std::optional<Place> mount;          // the position line's mount=: the mount's place, which its rider's follows
    std::optional<Place> noSave;         // the position line's nosave=: the byte whose bit forbids the game to save
    std::uint8_t noSaveBit = 0;          // that bit, as a mask
    std::optional<Place> located;        // the located line: with position
    std::optional<Place> title;          // the title line: with position
    std::uint32_t tile = 0;              // the area line's tile size, 0 without
    std::vector<std::uint32_t> openMaps; // the area line's open=: maps a character may be moved in that no worldmap line draws
    std::optional<Place> messages, params; // messages and params lines
    std::vector<ItemGroup> items;          // items lines, in the page's order
    std::string giveFunction;               // the give line's base (+code)
    std::optional<Place> giveManager;       // and its place
    // The give line's addon=: the items of a paid add-on of the game's, offered only to who has it.
    struct AddOn {
        using Range = std::pair<std::uint32_t, std::uint32_t>; // both ends in
        std::uint32_t app = 0;          // its number on Steam
        std::vector<Range> icons, items; // its items: by their picture's number, by their own (kind and row)
        bool has(std::uint32_t item, std::optional<std::uint32_t> icon) const;
    };
    std::optional<AddOn> addOn;
    bool catalog() const { return messages && params && giveManager && !items.empty(); }
    struct Inventory {
        Place entries;
        std::uint32_t size = 0, item = 0, quantity = 0, levels = 0;
    };
    std::string tick;                     // the tick line's base (+code), "" without
    std::vector<std::string> archives;    // archives line
    std::string addOnArchive;             // its addon=: a paid add-on's, there only once installed
    struct Pictures {
        std::string index, data, name;
    };
    std::optional<Pictures> pictures;     // pictures line
    struct WorldMap {
        std::string label;
        std::uint32_t area = 0;               // the map byte of the area line where the character stands on it
        double x = 0, z = 0, scale = 1;       // world=: the first level's pixel of a place
        std::string index, data, name;        // tiles= and the pictures' name
        std::string masks;                    // masks=: the bundle's path in the archives
        std::size_t masksFile = 0;            // and which of its files
        struct Level {
            double scale = 1, du = 0, dv = 0; // its pixel = scale × the first level's + (du, dv)
            bool operator==(const Level&) const = default;
        };
        std::vector<Level> levels;
        std::string table;                    // pieces=
        std::vector<std::uint32_t> pieces;    // bit k: the k-th row id
        std::uint32_t flag = 0;               // where a piece's row holds its event flag
        bool addOn = false;                   // +addon: a paid add-on's land, no layer without the add-on's archive
        std::vector<std::uint32_t> only;      // only=: the map bytes drawn on it (through the map frames line); all others if empty
    };
    std::vector<WorldMap> worldMaps;      // worldmap lines: the layers of the Map page
    // Whether a layer draws that map byte (its own, or one its only= lists: an underground); another is a dungeon's.
    bool drawsMap(std::uint32_t map) const;
    // Whether a character may be moved in that map: none but the open world's, a dungeon unloads around it.
    bool movesIn(std::uint32_t map) const;
    // The map frames line: a table whose rows each tie a place of one map (its area int and position) to the same place
    // in another, the game's own conversions between frames (a dungeon's to the world's).
    struct MapFrames {
        std::string table;
        std::uint32_t from = 0, fromPosition = 0, to = 0, toPosition = 0; // offsets in a row
    };
    std::optional<MapFrames> mapFrames;
    // The map marker line: the list of the markers the player set on the game's map (16 bytes each: its
    // number, -1 none, x, y down, the layer it was set on).
    struct MapMarker {
        Place list;
        std::uint32_t count = 0, layer = 0; // the list's length; the first worldmap line's layer, as an entry says it
        double x = 0, z = 0;                // world=: a marker lies at x + its own, z - its own, from the map's corner
    };
    std::optional<MapMarker> mapMarker; // with the first worldmap line
    std::optional<Camera> camera;         // camera line: with characters and mark lines
    std::optional<FreeCamera> freeCamera; // freecamera lines: with the camera line
    std::optional<Eyes> eyes;             // hold pausewand line: with camera and position lines
    std::optional<Characters> characters; // characters line
    std::optional<Assets> assets;         // assets line: with +asset marks
    std::optional<EventFlags> eventFlags; // eventflags line: with +treasure marks
    std::optional<Treasures> treasures;   // treasures line: with +treasure marks
    std::vector<TreasureFiles> treasureFiles; // treasurefiles lines: the treasures of every map on the Map tab
    std::optional<Foes> foes;                 // foes line: the characters on the maps, with treasurefiles lines
    std::optional<FoeSummon> foeSummon;       // foes summon line: those summoned, with a foes and a summoner line
    // foes pictures lines: a foe's picture, the icon of an item of the game showing it (a spirit's ash, a boss's
    // remembrance): by model (the foe's character id / foesummon's divisor), that item's row (of the ash's kind).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> foePictures;
    struct OverlayHide {
        Place place;
        std::uint8_t bit = 0;
    };
    std::vector<OverlayHide> overlayHides; // overlayhide lines: with the camera line
    std::vector<MarkLine> marks;          // mark lines
    struct FlagButton {
        bool world = false; // on the World page
        std::string label, function;
        Place manager;
        std::vector<std::uint32_t> flags;
    };
    std::vector<FlagButton> flagButtons;  // flags lines
    // A talk line: a button calling the game's dispatcher of talk events (what an NPC's conversation asks: open the
    // chest, a shop...) with that event and its numbers, as a conversation would.
    struct TalkButton {
        bool world = false; // on the World page
        std::string label, function;
        std::int32_t event = 0;
        struct Arg {
            bool real = false;    // a float, else an int
            std::uint32_t bits = 0;
        };
        std::vector<Arg> args;
        bool player = false; // +player: the talk the player's own (talkhandle), else no character's
    };
    std::vector<TalkButton> talkButtons; // talk lines
    std::optional<Place> talkHandle;     // talkhandle: where the player's character handle is (8 bytes)
    std::string kill;                     // the kill line's mark label, "" without
    struct FieldOfView {
        std::string table;
        std::uint32_t at = 0;
    };
    std::optional<FieldOfView> fov;       // fov line: with params
    std::vector<Summon> summons;          // summoner lines: with the Add items page's lines
    std::optional<SummonKeep> summonKeep; // summoner keep line: with a summoner line
    std::vector<Write> writes;           // write lines
    std::optional<Unsummon> unsummon;     // summoner remove line: with a summoner line
    std::optional<Inventory> inventory;   // inventory line
    std::optional<Place> inventoryCount;  // inventorycount line
    std::optional<Place> storage, storageCount; // storage and storagecount lines: both, with inventory
};

// The manifest, or none with `error` ("line 4: ..."): an unknown line, a row missing its parts, a signature that does
// not read, a place naming no base line.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The lines another kit reads the same way (chrome/manifest): a place's words, "Flags+C" or "Data 8 6C"; a base line's
// rest, its name none of `bases`; a hold line's, a choice line's. None when it does
// not read (with `why`, the last two their `usage` too).
std::optional<Place> placeOf(const std::vector<std::string>& words);
inline constexpr std::string_view kBaseUsage = "base <name> [disp=<n>] [next=<n>] [+code] <signature>";
std::optional<Base> baseOf(const std::string& rest, const std::vector<Base>& bases, std::string& why);
// A patch line's switch; none (with `why` when a byte is wrong) when it does not read.
inline constexpr std::string_view kPatchUsage = "patch <label> <base>[+<hex>] <hex byte>...";
std::optional<CodePatch> patchOf(const std::string& rest, std::string& why);
// What is wrong with those patches' bases: one that is no code, or whose signature stops before the bytes replaced (found in
// another build of the game, it would not tell that they are still the same: written blindly, they close it). "" when nothing is.
std::string patchesError(const std::vector<CodePatch>& patches, const std::vector<Base>& bases);

// The base and patch lines of a kit that reads nothing else in the game's code: `patch pausewand` alone, what the game does
// before any save (its first screens; modules/common/start_patches.hpp).
struct StartPatches {
    std::vector<Base> bases;
    std::vector<CodePatch> patches;

    const Base* baseOf(const CodePatch& patch) const; // null without it
};
inline bool startPatchKey(std::string_view key) { return key == "base" || key == "patch"; }
// Such a line added to `lines`: "" once done, else its usage, `why` telling what is wrong in it.
std::string addStartPatch(std::string_view key, const std::string& rest, StartPatches& lines, std::string& why);
// What is wrong between those lines: a patch whose base is missing, or no code. "" when nothing is.
std::string startPatchesError(const StartPatches& lines);

std::optional<Hold> holdOf(const std::string& rest, std::string& usage, std::string& why);
// What a hold keeps and where ("<place> byte:1"), no label yet; none, `usage` maybe completed, when it does not read.
std::optional<Hold> heldOf(const std::string& payload, std::string& usage);
std::optional<Show> showOf(const std::string& rest, std::string& usage, std::string& why);
// A value read as its bits, as a show row says it.
std::string valueText(Kind kind, std::uint32_t bits);
std::optional<Multiplier> multiplierOf(const std::string& rest, std::string& usage, std::string& why);
// Lines of one label make one choice; "" when theirs agree, else what does not.
std::string multipliersDiffer(const std::vector<Multiplier>& lines);

// The address a place leads to: `start` (its base's address) plus its offset, then for each hop the pointer read
// there plus the hop. None when a read fails or a pointer is null (the game has not made the object yet).
std::optional<std::uintptr_t> follow(std::uintptr_t start, const Place& place,
                                     const std::function<std::optional<std::uintptr_t>(std::uintptr_t)>& readPointer);

// A base's address from its signature's match at `match`, given the displacement read there (base.displacement in).
constexpr std::uintptr_t baseAddress(std::uintptr_t match, const Base& base, std::int32_t displacement)
{
    return match + static_cast<std::uintptr_t>(base.next) + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(displacement));
}

} // namespace xm::memory
