# Memory manifests

Some engines keep no names to read: no reflection, no console, no script to run. For such a game the generic module
`memory_values` builds the menu from a **manifest** that says where each value lies in memory: a global found from the
executable's own code, then pointers followed from it. No code to build: a text file, sealed with the game's theme like
an [Unreal manifest](manifest.md).

## How it works

- **Bases.** A `base` line names a global the game's code reads, by a signature of that code: bytes, `??` for any
  byte. At start, the module looks for the signature's first match in the executable's code; the 32-bit displacement
  inside it, added to the end of the instruction, is the global's address. A game update that moves the global keeps
  the signature working as long as the code around it stays the same; a signature not found is said once in the log,
  and its rows do nothing.
- **Places.** A row's place is a base's name, maybe plus an offset (`Flags+C`: the global itself, 12 bytes on), then
  offsets read through pointers: `Data 8 6C` reads the pointer at `Data`, then the one 8 bytes into what it points at,
  and stops 0x6C bytes into that. A pointer that is null or unreadable (no save loaded yet) leaves the row waiting:
  nothing is written.
- **Reads and writes** go through the process's own handle: a page freed meanwhile fails the call instead of the game.
- **Add items.** With `messages`, `params`, `items` and `give` lines, the module reads the game's own tables and texts
  in memory once they are loaded: each `items` line keeps the rows of a table that its text categories name and its
  filters let through, a name once per group, with its description. Names come in the language the game runs in.
  Pressing Add calls the game's function on the game's own thread with a `tick` line (before a function the game
  calls often there, detoured), else on the module's own thread; never during a frame.
- **Overlay.** With `camera`, `characters` and `mark` lines, the Overlay page every engine shares marks the characters
  around the player: the camera read about once a frame (its matrix and field of view, the game's axes turned into the
  page's), the characters from a list the game keeps, each `mark` line one switch keeping those whose fields hold its
  values; an enemy line (`+hostile`) gets health bars and the threat alert, its dead left out.
- **Summon.** With `summon` lines, a Summon page offers the items of an `items` line's group; Enter writes the game's
  own request for one, field by field, on the game's thread (a `tick` line). What the game undoes on its own each frame
  (a rule tying a summon to a place, say) is kept by a `summonkeep` line: right after the game's function that undoes
  it, the fields are written again, only while the request is still the one summoned. Remove writes the `unsummon`
  line's fields: the game's own dismissal.

## Lines

```
game My Game
exe MyGame.exe
engine memory
version 1.0.0
translations MyGame.lang

base Data 48 8B 05 ?? ?? ?? ?? 48 85 C0 74 05
base Flags disp=2 next=7 80 3D ?? ?? ?? ?? 00

show Gold int Data 8 6C
amount "Gold to add" default=1000 Data 8 6C
hold Invincible Flags+C byte:1
```

| Line | What it does |
|---|---|
| `base <name> [disp=<n>] [next=<n>] <signature>` | A global's address: the signature's first match, plus `next` (the instruction's end, 7 by default), plus the 32-bit displacement `disp` bytes into the match (3 by default). |
| `hold [world] <label> <place> <byte:<n>\|int:<n>\|float:<x>\|bit:<n>[,<n>...]>` | A switch on the Player page keeping that value there while on (one byte, or four; `bit`: only those bits of the byte set, 0 the lowest, `bit:0,1` two of them, the others as the game has them), written again a few times a second (a load remakes the object); the game's own given back when off. |
| `holdmax <label> max=<hex> count=<n> <place>` | A switch on the Player page keeping count ints in a row from the place (4 bytes apart) at their most, each one's read `max=` bytes further: gauges that empty toward an effect kept full (`max=1C count=7`: seven resistances, none ever filled). Written again a few times a second; off, nothing to give back. |
| `regen <label> max=<hex> <percents> <place>` | A choice on the Player page, Off then each percent: the int at the place raised toward its most (the int `max=` bytes further) by that percent of it a second, while it is above 0 (`max=4 0.5,1,2`: health coming back). |
| `write [world] <label> <place> <hex>=<byte\|int\|float>:<number>...` | A button on the Player page, or the World page, writing those numbers at the place (plus each offset) once, a save loaded: `WorldAreaTime 0 28=int:8 2C=int:0 30=int:0` asks the game for 8:00. |
| `multiplier [world] <label> <factors> <place>` | A choice on the Player page, or the World page, multiplying the float there by the one chosen (factors above 0, one of them 1, the default: `1,1.5,2` or `0.25,0.5,1,2,4`): the game's own times it, written again a few times a second; ×1 gives it back. |
| `multiplier [world] <label> <factors> <Table> <byte\|u16\|int\|float>@<hex>...` | The same choice multiplying those fields of every row of a table (with a `params` line): each row's own times the factor, rounded and kept within the field's range (an int or float below 0, a sentinel, left as it is) (`NpcParam int@2C`: the runes each foe gives). ×1 gives the rows their own back. |
| `multiplier [world] <label> from=<Table>:int@<hex> <factors> <Table> <width>@<hex>... [filters]` | The same, over only the rows whose id that int holds in a row of from='s table that the filters keep (`byte@3E=0`, as on an items line): the effects the consumables give, not every effect. |
| `raise <label> [above=<m>] [+lower] [+all] <Table> <byte\|u16\|int\|float>@<hex>=<n>...` | A switch on the Player page raising that field of every row of a table (with a `params` line) to at least n while on: `u16@3A=999` for each item's most carried. With `+lower`, the fields above n are lowered to it instead (`int@4=0`: free prices; `float@10=0`: no weight); `int` is signed, `float` a number. Only rows whose own value is above m are raised: 0 without `above` (a row at 0 stays 0), `above=1` keeps a unique item unique; `+all` raises the rows at 0 too (a field whose 0 means "not used"). When off, each row gets its own back, unless the game changed it since. Several raise lines with the same label make one switch, each changing its own table. |
| `patch [pausewand] <label> <base>[+<hex>] <hex byte>...` | A switch on the Player page (the Pausewand page with `pausewand`: what the game does before any save, its logos) writing those bytes into the game's code at a `+code` base's match (plus the offset) while on; the code's own bytes, read before the first write, given back when off. Written with the game's other threads held, none of them inside those bytes. Several patch lines with the same label make one switch, each writing its own place. |
| `show <label> <byte\|int\|float> <place>` | A value at the top of the Player page, read once a second. |
| `amount <label> default=<n> <place> [with <place>]` | An amount typed on the Player page, added to the int there at each Enter (a negative one takes away; never below 0). With `with`, what was added is added to that int too: a level counting the attributes. |
| `position <place>` | Where the character stands: three floats there, x, y and z. With `area`, the World page's saved positions: saved, gone back to (written there), named. |
| `area [tile=<size>] <place>` | The int naming the map those coordinates belong to: a saved position is only gone back to on the same one. With `tile`, a map cut into square tiles of that size: the int's bytes, high to low, are the map, the tile's column and row, and a part; positions then count from the map's corner, across its tiles. |
| `located <place>` | Where the character stands in the area's own frame (three floats), when the position line's are in another one (a physics block's): positions are saved from these, and going back moves the position by the difference. |
| `base <name> +code <signature>` | A function's address: the signature's match itself (for `give`). |
| `messages <place>` | The game's texts: the place holds a pointer to a table of text files (FMG, version 2), one per category, in the language the game runs in. |
| `params <place>` | The game's tables: the place holds the list of their entries (begin, end), each with its name and rows (id, data). |
| `items <Group> names=<n>[,<n>...] [captions=<n>[,<n>...]] kind=<hex> [icon=<hex>] [weight=<width>@<hex>] [value=<width>@<hex>] [+nolevels] <Table> [filter]...` | (`weight=`, `value=`: those fields of the row, `float@10` or `int@20`, shown beside the tile before its caption.) A group of the Add items page: the table's rows named in a text category n, the first naming each (an expansion's texts lie apart; captions: their descriptions), given as `kind` plus the row's id. `+nolevels` leaves out the names ending ` +<n>`. A filter keeps the rows whose `byte@<hex>`, `u16@<hex>` (in the row's data), `id%<m>` or `digit<k>` (the id's decimal digit k) is one of the values given: `byte@3E=7,8`. |
| `give <function> <place>` | Gives items: the function (`+code`) called with the pointer the place holds, a request (1, the item, its quantity, -1, -1), a word it writes and 0. |
| `archives <name>...` | The game's archives beside its executable: each an index (`<name>.bhd`) whose blocks one of the RSA public keys written in the executable (PEM) decrypts, and its data (`<name>.bdt`), its files' AES-encrypted ranges decrypted when read. |
| `worldmap <label> area=<hex> world=<x>,<z>,<scale> tiles=<index>,<data> masks=<path>:<n> levels=<f>[:<du>:<dv>],... pieces=<Table>:<ids> flag=<hex> <name>` | A Map tab of its own, below the Overlay's: the game's own map drawn from its tiles, pictures in a container of the archives named so (`{level}`, `{x}` and `{y}` two digits with y up, `{mask}` eight hex digits); `levels` each level of detail against the first (its pixel = scale × the first's + (du, dv), y up); the tile masks (the n-th XML file of the bundle at `path`, `<MapTileMask id="<level*10000 + x*100 + y>" mask="<n>"/>`) give the pieces of the map each tile depends on, bit k the k-th row listed of the table, obtained when its event flag (an int at `flag` in the row) is set: the picture drawn is the one named with (pieces obtained AND the tile's mask), as the game does. The character (`area` its map byte) and the `+table` marks' places drawn over it, at the first level's pixel ((x - `x`) × `scale`, (z - `z`) × `scale`) from the bottom left. The arrows or a drag with the left button move, + and - and the wheel zoom, Enter comes back to the character; a place clicked is picked, clicked again the character goes there (as the saved positions do, on the same map only). Several lines: the layers of one Map tab, Tab changes it, it opens on the character's; `only=<hex>,...` the map bytes a layer shows (an underground's), every other map's places on the layer of their frame without `only=`. |
| `mapframes <Table> from=<hex>:<hex> to=<hex>:<hex>` | The game's conversions between frames, for the Map tab: each row of the table a place in one map (its area int at the first offset, x y z at the second) and the same place in another; a place in a map no worldmap line draws (a dungeon) is turned into a worldmap's frame through them, two hops at most, rows straight into a frame first. With the archives, params, eventflags lines and an area line with `tile=`. |
| `pictures <index> <data> <name>` | The items' pictures: a container in the archives (its index and data's paths), each picture a compressed texture file (Oodle, the game's own library) named so, `{icon}` its items line's icon number (`{icon:5}`: 5 digits); read at start, made 128 pixels at most, never shipped. With `icon=<hex>` on the items lines. |
| `tick <function>` | A function the game calls often on its own thread (`+code`): detoured, it runs the gives first, in the game's own flow rather than beside it. Its arguments are left as they were. A give the game has not taken within 5 seconds (the function no longer called: a menu, a load) is dropped, never run on a later save, and the player is told to load a save first. |
| `inventory size=<n> item=<hex> quantity=<hex> [levels=<n>] <place>` | The Inventory page (with the Add items page's lines): what is carried among what the catalog offers. The place holds a pointer to the entries carried, n bytes each, the item's id (as `give` takes it) and its quantity at those offsets. With `levels`, an id not among the game's named rows is named after the one `levels` below it, with its level: `Dagger +3`. |
| `inventorycount <place>` | How many entries are used (an int), from the first. |
| `storage <place>` | What the character stored (a chest): the place holds a pointer to its entries, laid out as the inventory line's. With `storagecount`. |
| `storagecount <place>` | How many of those entries are used. With both and a `tick` line, a give the game refuses (its limit: nothing more carried nor stored after the call) is said as not added, rather than added. |
| `camera <place> matrix=<hex> fov=<hex> [+yup]` | The game's camera: at `matrix`, four rows of four floats (its right, up and forward, then its place); at `fov`, its vertical field of view in radians. `+yup`: the game's y is up and its axes left-handed. With `characters` and `mark` lines. |
| `freecamera <place>` | The World page's Free camera: the game's camera there (its matrix at the `camera` line's offset, which it needs) driven from the module: it looks where the `camera` line's looks (the game's own, which the mouse still turns) and moves along that view as the `freecameramove` line's input says. |
| `freecameramove <place>` | The game's own movement input for the free camera (the player's keys as the game reads them): left at +0 and back at +8, floats from -1 to 1. |
| `freecameraactions <place> [up:<bit>] [down:<bit>] [fast:<bit>]` | The game's own action requests there (64 bits: the player's keys as the game reads them): while a bit is set, the free camera goes straight up, down, or faster (jump, crouch, sprint). |
| `freecamerahold <place> <byte:<n>\|int:<n>\|float:<x>>` | A value held while the free camera is on (the game showing that camera, the character still), its own given back when off. |
| `characters <place> entry=<hex> position=<hops> [health=<hops> most=<hops>] [name=<hex>:<Table>@<hex>:<n>]` | The characters around the player: the place holds a list's begin and end pointers, entries of that size with a character's pointer first. From an entry, comma-separated hexadecimal hops (as a place's, the first reading the character's pointer) reach its three floats, and its health and most health (ints). `name`: the int at that offset of the character is a row of the table (a `params` line), whose int at that offset is a text of category n (a `messages` line): the marker says that name, else the line's label. |
| `mark <label> icon=<icon> [+hostile] <byte@<hex>=<n>,...\|u16@<hex>=<n>,...>...` | One switch of the Overlay page: the characters whose fields (in the character itself) hold one of the values, or with `!=` none of them. `+hostile`: enemies, with health bars and the threat alert; a dead one is not marked. `+named` / `+unnamed`: only the characters the game names (the `characters` line's `name=`), or those it does not (bosses and people apart from common foes). |
| `assets <place> list=<hex> part=<hex> position=<hex>` | The objects placed on the maps (chests, map steles), for `+asset` marks: the place holds a tree of the maps loaded (an MSVC `std::map`, its head node's pointer; each key a map's int as the `area` line reads it), each map's objects a list of pointers at `list=`, an object's part a pointer at `part=`, the part's name a pointer to UTF-16 text first and its position at `position=`, in its own map's frame. Needs `position`, `area` with `tile=` and `located` lines, which turn each map's frame into the character's. |
| `mark <label> icon=<icon> +asset <prefix>...` | A switch of the Overlay page over the `assets` line's objects whose name starts with one of the prefixes (`+asset AEG099_630 AEG099_631`: chests). |
| `mark <label> icon=<icon> +table map=<hex> position=<hex> [name=<hex>:<category>] <Table> [<byte\|u16>@<hex>=<n>,...\|id%<n>=<n>,...]` | A switch of the Overlay page over the rows of a table (with a `params` line), each a place on the maps: its map at `map` (three bytes: the map, the tile's column and row) and its position there at `position` (three floats), turned into the character's frame as the assets' (it needs the same lines); the filters on the row; `name=` its name, a text id (an int at that offset of the row) in that text category, shown on the Map page. The sites of grace, from their table. Icon `flame` for such a place. |
| `eventflags <place> divisor=<hex> size=<hex> blocks=<hex> tree=<hex>` | The game's event flags, for `+treasure` marks: the place gives their manager, holding at those offsets the divisor (a flag divided by it: its block's key; the rest: its bit, the highest of a byte first), a block's size, the blocks' array and an MSVC `std::map`'s head node pointer (each key a block's; each value a mode, 1: a block of the array, its index 8 bytes in; 2: the block's own pointer there). |
| `treasures magic=<text> lists=<hex> events=<n> parts=<n> kind=<hex>:<n> data=<hex> part=<hex> lot=<hex> <Table>@<hex>` | The treasures of the maps' files, for `+treasure` marks (with the `assets`, `eventflags` and `params` lines): each map's file is found back from one of its objects' parts, its first bytes the magic. Its lists start at `lists=` (each a version int, its count plus one, a name, its entries' pointers, then the next list's), `events=` and `parts=` say which hold the events and the parts. An event whose int at kind's offset is n is a treasure: its data's pointer at `data=`, there its part's index (`part=`) and its lot (`lot=`); the lot's row of the table holds its taken flag at `@<hex>`. |
| `mark <label> icon=<icon> +treasure <prefix>...\|* [<byte\|u16>@<hex>=<n>,...]` | A switch of the Overlay page over the treasures not taken yet, their object's name starting with one of the prefixes (`+treasure AEG099_630`: the chests not opened). With `*`, or filters alone, every treasure an earlier `+treasure` mark does not take (the items lying on the ground). Filters read the lot's row: `byte@20=2,3,4`, its first item a weapon, an armour or a talisman. Taken, a treasure is no longer marked. |
| `fov <Table> <hex>` | The Pausewand page's Field of view: degrees added to the float at that offset of every row of the table (a `params` line: each camera setting's view, say), each row's own read once and given back at +0°. |
| `overlayhide <place> bit:<n>` | The Overlay page draws nothing while that bit of the byte there is set: one of the game's menus or its map showing. Several lines: any of them. With the Overlay page's lines. |
| `flags [world] <label> <function> <place> <n>[-<n>],...` | A button on the Player page, or the World page with `world`, setting each event flag listed (numbers and ranges) through the game's function (a `+code` base) on its thread: called with the pointer the place holds, the flag's number's address and 1. |
| `talk [world] <label> <function> <event> [<int>\|<float>]...` | A button on the Player page, or the World page with `world`, sending that talk event (what an NPC's conversation asks: 30 opens the chest) through the game's dispatcher of talk events (a `+code` base), with those numbers (a float written with a dot), on the game's thread (with a `tick` line). With `+player`, the talk is the player's own: its handle read where the `talkhandle` line says (selling needs it). |
| `talkhandle <place>` | Where the player's character handle is (8 bytes), for `talk ... +player`. |
| `kill <mark label>` | The Player page's Kill nearby enemies: the characters of that `+hostile` mark line within 40 m of the `position` line's place get no health left, and the game's own death follows. Needs the `characters` line's health. |
| `summon <Group> <place> <field>=<value>...` | The Summon page offers the items of that `items` line's group; Enter writes the fields at the place in their order, on the game's thread. A field is `<hex>=<byte\|int\|float>:<value>`: a number, `{id}` (the item's row id) or `{row@<hex>}` (an int of its row's data); or `<hex>=position[+<x>,<y>,<z>]`: the `position` line's three floats, moved by those. Needs the Add items page's lines and a `tick` line. |
| `summonkeep <function> <field>=<value>... while <field>=<value>...` | After each call of the game's function (a `+code` base, its arguments all in registers), when its first argument is the last summon's place and every `while` field holds there (`{id}` the last summoned), the fields are written there again. |
| `unsummon <place> <field>=<value>...` | The Summon page's Remove: those fields written at the place. |
| `describe <row text> <line>` | An explanation under that row. |
| `section <title> <row text>...` | Those rows under a heading the player opens and closes. |

The header lines (`game`, `exe`, `engine memory`, `version`, `theme`, `translations`, `build`, `requires`) are those of
every manifest. `pwcheck <manifest>` reads one as the module does.
