# CryEngine manifests

A CryEngine game keeps its rules in Lua: its characters, their stats, their inventory are Lua tables the engine's
script system calls into. The generic module `cry_values` builds a game's menu from a **manifest** whose lines are Lua,
run inside the game's own script system, on its main thread. No code to build: a text file, sealed with the game's
theme like an [Unreal manifest](manifest.md).

## How it works

```mermaid
sequenceDiagram
    participant M as cry_values (its thread)
    participant Q as Queue
    participant U as CScriptSystem::Update (game's main thread)
    participant L as The game's Lua
    M->>Q: chunk "player.soul:SetState('health', 9999)"
    Note over M: waits (3 s at most)
    U->>U: the game's own update
    U->>Q: anything queued?
    Q->>L: lua_load, lua_pcall
    L-->>Q: its result, as text
    Q-->>M: "" (nil) or the value
```

- **The script system** is found by its RTTI name, `CScriptSystem`, in the DLL the `script` line names. Its `Update`,
  which the engine calls once per frame on the main thread, is replaced in its virtual table by Pausewand's, which runs
  the queued chunks after the game's own update. The game's code is untouched (`src/cry/script.cpp`).
- **Lua's own functions** (`lua_load`, `lua_pcall`, `lua_tolstring`, `lua_settop`) are found through Lua 5.1's base
  library: what its `loadstring`, `pcall` and `next` call. Nothing depends on an address.
- **A chunk** runs inside a function: `return` gives the result, turned to text by Lua's `tostring`. A Lua error comes
  back as the error's text, said in the log; the game goes on.

## A manifest

```
# My Game, version 1.0: found through its Lua (player.soul, player.inventory).
game My Game
exe MyGame.exe
engine cryengine
script GameDll.dll
version 1.0.0
theme MyGame.theme
translations MyGame.lang
# Run once per Lua state, before every line below: the helpers they share.
define mygame = {}
	function mygame.give(class, n)
	  player.inventory:CreateItem(class, 1, n)
	end
ready return player ~= nil and player.soul ~= nil
show Money return math.floor(player.inventory:CountCoins())
hold Health player.soul:SetState("health", 9999)
hold "Never hungry" player.soul:SetState("hunger", 9999)
describe "Never hungry" Keeps the hero fed.
gold player.inventory:CreateItem("<money item>", 1, {count})
carried return mygame.carriedLines()
catalog return mygame.catalogLines()
give mygame.give("{key}", {count})
remove player.inventory:DropItemOfClass("{key}", {count})
pictures ../../Data/GameData.pak Libs/UI/Textures/Icons/Items/ _icon.dds
```

The rows follow the grammar every engine's manifest shares: `<kind> [world] <label> [options] <Lua>`. A label with
spaces is quoted; an option is `name=value` or `+flag`, after the label and before the Lua (`::` ends the options, for
Lua that would start like one, `x=1`). A line starting with a space or a tab continues the line before it, so that
longer Lua stays readable.

| Line | What it does |
|---|---|
| `game`, `exe`, `engine cryengine` | The game, its executable, and this format. |
| `script <dll>` | The DLL holding the engine (a CryEngine game often starts from a small executable). Its build is the game's: the `build` line records it, and the player is told when the game was updated since. |
| `version`, `theme`, `translations`, `build`, `requires` | As in an [Unreal manifest](manifest.md#game). |
| `define <Lua>` | Run before the lines below, once per Lua state: helpers they share, in a global table of their own (its `local`s are seen only by the functions it defines). |
| `ready <Lua>` | Returns true once a save is loaded; the other lines wait for it. |
| `overlayhide [object=<class>+<hex>] <Lua>` | Optional. True while nothing may be drawn over the game (its photo mode, its pauses, its cutscenes): the Overlay page's marks, radar and alerts wait. Read with the marks, twice a second. With `object=`, nothing is drawn either while the number (64 bits) at that offset of the engine's one object of that class is not 0, for what no Lua tells (the clip a player of films holds): the class by its RTTI without its marks, the object found through the pointer the engine's library keeps to it. |
| `switch [world] <label> <Lua>` | A switch on the Player page (the hero's own: invisibility, no fall damage...), or with `world` the World page (a quoted label: its whole text). The Lua runs with `{on}` `true` or `false` when it changes, and again after each load while it is on; one never switched on is not given its `false`. |
| `switch [world] <label> +console <on command> / <off command>` | The same switch running one of the game's console commands, cheat-protected ones too (the engine's dev mode on while it runs, as `button +console`): the first when switched on, and again after each load, the second when off (`herb_time 0.1 / herb_time 1.4`). |
| `switch [world] <label> +object <class> <hex>=<n>` | The same switch holding a number (64 bits) of the engine's own: at that offset of the one object of that class its library keeps in its memory, named by its RTTI without its marks (`C_Table@module@game`). A table's count of rows held at 0 empties it; its own is given back when off. |
| `switch [world] <label> +flag <class> <ask>/<set> <Lua>` | The same switch raising a flag the game's Lua can only ask about (`player:HasFlag("no target")`). The Lua asks; the question ends in the function at `<ask>` (hexadecimal, bytes) in the virtual table of that class, named as for `+object`, which tells the object, the owner and the flag; the function at `<set>` is then called for the same ones, `true` when on (again after each load), `false` when off. The game's answer is read back: a flag not taken is said in the log. |
| `paramswitch <label> <key>=<value>...` | A Player page switch giving the engine's RPG parameters (its `rpg_param` table's keys, `BaseCarryLimit`) these values while on, and their own back when off, as a mod of its tables would at start. Each is found where the engine reads it: its offset from the code that registers its name, the structure from the global the code loads it through, then reads as a float (a parameter the code never reads that way is found in the structure another one of its line found). It takes effect at once. |
| `timerhold <label> <module>+<offset> list=<o> item=<o> owner=<o>,<o> kind=<o>,<o>=<n> elapsed=<o> duration=<o> whose <Lua>` | A Player page switch keeping native timed effects from running out, once a second while on: from the pointer at `<module>+<offset>` (the effects' manager), a `std::unordered_map` whose node list's head is at `list` and each node's object at `item`; the objects whose owner (`owner`: the object's field, then the owner's id field) holds the id the `whose` Lua returns (its last hexadecimal number) and whose kind (`kind`: the object's field, then an int field, and its value) matches have their elapsed time (`elapsed`, a double) kept at 0 while their duration (`duration`, a double) is above it. Walked on the game's thread. Nothing given back when off. |
| `crosshair <label> <Lua>` | A Player page switch drawing a dot at the screen's centre while its Lua returns true (a bow drawn), asked a few times a second; drawn by the Overlay page, so the manifest needs mark lines (refused without). |
| `choice [pausewand] <label> factors=<factors> <key>\|/<key>...` | A Player page choice (or, with `pausewand`, on the menu's own page) (factors `1,2,3,5,10`, the first 1) multiplying the engine's RPG parameters by the one chosen: the game's own values times it, a key written `/<key>` divided by it (a distance between two awards); `×1` gives them back. A factor of `0` (`1,0.5,0.1,0`: down to nothing) is allowed when no key is divided. Found as a `paramswitch` line's are; the game keeps them for the session. With `+lua`, a Lua instead of the keys, for what no parameter tells: run with `{factor}` four times a second, as a `hold`'s, while the factor chosen is not 1. |
| `summon <group> <title> [picture=<dds>] <class> <soul>` | A creature on the Summon page, with its picture when given (a DDS's path in the `pictures` line's pak) (a grid, as in Unreal games: a quantity, Summon, Remove), made where the player looks, facing the player (else a creature has its back to him and does not see him). Made as the engine's own spawners make theirs, through the function their requests run through (found by the soul properties it writes, `sharedSoulInstanceId` and `soulPool`), so that its AI runs: an entity from the script system's `SpawnEntity` stands still. `<class>` is the entity class (`Wolf`, `NPC`), `<soul>` the soul's GUID. For engines whose characters have souls. |
| `button world <label> +place <Lua>` | A button on the World page that moves the character to the place its Lua returns, `"x y z map"` as the `position` line does (nothing: none now, said on screen), as a saved position does: Back to the last point returns. Needs `position` and `teleport`. |
| `button world <label> +console <console command>` | A button on the World page running one of the game's console commands (`System.ExecuteCommand`), cheat-protected ones too: the engine's dev mode (what its `-devmode` argument turns on) is on while that chunk runs, on the game's main thread, and back off at once. The flag is found in `CSystem::SetDevMode`, called after the engine reads its `nodevmode` argument; `CSystem`, by its RTTI, among the script system's members. |
| `levels <most> <title>` | A page of its own, on the Player page, for the level lines: their sliders go from 0 to `<most>`. |
| `level <label> <Lua>` | A slider on that page. The Lua runs with `{level}` `nil` to read the level, or the one the player moved the slider to, and returns the level after: `<level>`, or `<level>` and a tab then the row's text in the player's language (the game's own name). `nil` for one the character lacks: no row. All the level lines are read in one chunk, once a second. |
| `title <Lua>` | Optional. Returns true while the game shows its title screen (no game started, none loading: `return not CryAction.IsGameStarted() and not mygame.isLoading()`). There, menu closed, Pausewand's logo shows in the screen's top right corner, and neither the menu nor the rows' shortcuts work. Asked at each pass of the module, a save loaded or not. |
| `holddrawing playing` | Optional. Nothing of the menu is drawn (no menu, logo, banner nor overlay), it does not open and its shortcuts do nothing, all without a word, until a save is loaded and the `playing` line is true: for a game where Pausewand's first drawing before then leaves it unseen for the session. Needs the `playing` line. |
| `playing <Lua>` | Optional. Returns true once the save's loading is over and the world runs (a game may make its player before its loading screen ends). The overlay waits for it; without it, `ready` is enough. |
| `hold [pausewand] <label> <Lua>` | A switch, "Infinite *label*" (a quoted label: its whole text). Its Lua runs four times a second while it is on. On the Player page, or with `pausewand` on the menu's own page (what is the screen's rather than the hero's). |
| `hold pausewand <label> view=<base>:<class>+<hex> head=<base>:<hex> [eyes=<base>,<hex>,...] [aim=<hex>] <Lua>` | A choice on the menu's own page between first person, the game's own and the first shown, and third person: the view out of the character's eyes. One a manifest. `view=` names the `base` line (`+code`) of the function building a camera from its matrix, its one argument, and where the game's views hold their camera: the class by its RTTI without its marks, the offset in it. `head=` names the one of the function that shows or hides the character's head (character, hidden, a byte), and where the character keeps what it was last given. The Lua, asked at each of the game's updates with the place of the game's own view (`{x}`, `{y}`, `{z}`), returns `"back right up ahead"` in metres: from the eyes, back along their look, to their right, up, and how far ahead lies what they look at, which the moved view looks at too; or nothing for the game's own view (a scene). The Lua looks for the walls; the menu eases the moves and shows the head. With `eyes=`, the game's own view too while the number (32 bits) at that place is not 0, for what no Lua tells (a minigame running): a `base` line's address, then for each offset the pointer read there plus the offset. With `aim=`, and while that byte of the character is not 0: the character aims. |
| `hold <label> near=<metres> loot=<ground\|bodies\|plants\|chests> [+owned] [+quest] [types=<groups>] [grades=<names>] [combat=<Lua>] [full=<Lua> [load=<Lua> limit=<Lua>]] <Lua> / <Lua>` | A line of the Auto loot page ([the same in every kit](redengine3.md#the-auto-loot-page)) instead of a switch, `near=` its distance at first. The first Lua lists what lies there within `{range}` metres, one item per line, split by tabs: an id of its own, its key in the catalog (or one of `types=`, for what the catalog lacks: money), flags (`s` taking it is stealing, `q` a quest's), its quality from 1, if any, how many the character carries, how many lie there (the last two may be left out). The second takes `{items}`, the ids of those the player's choices let through (`"3", "7"`), and returns how many it took. `+owned`, `+quest`: the flags the list gives. `types=`: the catalog's groups, `_` for a space; `grades=`: the qualities' names, the lowest first. `combat=`, `full=`: Lua without spaces, true in a fight, true while too much is carried; `load=`, `limit=`: the weight carried and the most without that. Value and weight are the catalog's. Needs the inventory's lines. |
| `button [world] <label> <Lua>` | A button on the Player page, or with `world` the World page (the time of day...). With `pick=time`, `pick=weather` or `pick=season` after its label, the row is one option of a choice row instead ("Time of day", "Weather", "Season", the options in the order of their lines): the option is done once the choice has stayed on it a moment or the menu closes, so going past options does none of them, and a choice the menu restores from the player's settings is never done. |
| `show <label> <Lua>` | A value read once a second, shown on the Player page (and pinnable). |
| `gold <Lua>` | Adds `{count}` money: the Player page's *Gold to add*. A negative count takes some away, when the Lua says how. |
| `currency <word>` | The money's name, in the game's words (`groschen`, `dust`): the gold line's row becomes *Groschen to add* and its notices *Added 50 groschen*, *Removed 5 groschen*. These texts go in the game's translations file. Without it, *Gold to add*. |
| `base <name> +code <signature>`, `patch pausewand <label> <base>[+<hex>] <hex byte>...` | A place in the game's own code, found by its bytes, and a switch of the Pausewand page writing others there while on: [the game's first screens](manifest.md#the-games-first-screens). |
| `describe <row> <text>` | The explanation under that row. |
| `section <title> <row text>...` | Those rows under a heading the player opens and closes, on the page they are on (several lines with the same title add to it; on a page in sections, the rows none names show under "Other"). The title is translated like a row's text. See [sections](manifest.md#sections). |
| `speed <Lua>` | The World page's *Game speed*, x0.25 to x4: sets the game's speed to `{speed}`, given again after each load. With it comes *Pause while the menu is open*, a switch (off at first) stopping the game for as long as the menu is open. |
| `position <Lua>`, `teleport <Lua>` | The World page's saved positions: `position` returns where the character stands, `"x y z map"` (the map a word, so that a position of another map is not gone to); `teleport` moves it to `{x}`, `{y}`, `{z}`. Save this position, Back to the last point, Saved positions (go there, rename, forget), kept as an Unreal game's. Together. |
| `carried <Lua>`, `catalog <Lua>` | What the player carries, and every item that can be added: one item per line, fields split by tabs: key, title, group, quantity, description, icon, weight, value. `\n` in a description is a line break. |
| `give <Lua>`, `remove <Lua>` | Add or remove `{count}` of the item `{key}`. The four inventory lines come together. |
| `fov <Lua>`, `setfov <Lua>` | The Pausewand page's *Field of view*, -10° to +30°: `fov` returns the view's degrees as the game has them, `setfov` sets them to `{degrees}`. A view the game changes itself (a zoom, its own setting) becomes the one the degrees are added to. Together. |
| `camera <Lua>` | The view for the Overlay page: `"x y z  fx fy fz  ux uy uz  fov"`, its place, the direction it looks, its up and its vertical field of view in radians. Read again at each game update while the overlay is on, so that the marks follow the camera. |
| `freecamera [keys=<pak>:<file> saved=<file>] <Lua> / <Lua>` | Optional. The World page's Free camera: the first part puts the view at `{x} {y} {z}`, looking along `{dx} {dy} {dz}` (a unit vector), about 60 times a second while it is on; the second gives the game its own camera back. It starts where the camera line says the view is; the mouse or the arrows turn it, the player's movement keys move it (jump up, crouch down, sprint faster), and the game gets neither keyboard nor mouse meanwhile. `keys=`: the game's default bindings, its superactions file inside a pak (relative to the executable); `saved=`: the player's own, a profile file under Saved Games whose `keybinds_settings` attribute holds them. Key names are places on the keyboard, so AZERTY and QWERTY both work. Without the two options, keys by position (W A S D or Z Q S D, E up, Q down, Shift faster). Needs the camera line. |
| `fly <Lua> / <Lua>` | Optional. The World page's Fly: the first part when the character takes off (its collisions off), the second when it lands. Meanwhile the module puts it, through the teleport line, where the player's movement keys take it (the freecamera line's keys, else by position): along the view across the ground, jump up, crouch down, sprint faster. The mouse stays the game's. Fly and the free camera exclude each other; a load lands it. Needs the position, teleport and camera lines. |
| `mark <label> icon=<icon> [+neutral\|+friend] <Lua>` | One switch of the Overlay page (`+neutral`: its points in yellow, off at first; `+friend`: in green): the points within `{range}` metres (and worth `{minimum}` or more, when a line names it: the page then has the Minimum value choice), one per line, `"x y z"`, then by tabs a title and flags (`s` theft, `l` locked, `h` an enemy, drawn in red, heard by the threat alert; `t` a treasure, heard by the treasure detector), then by a tab the thing's own id: with it, the session summary counts a point gone while near (emptied, picked up, defeated), and when it is `tostring(e.__this)` the mark follows its entity at each frame instead of at each look (0.5 s); then by a tab an enemy's bars, from 0 to 1: its health, and after a space what is left before it staggers, a thinner bar under it (`"0.8 0.35"`). Icons as an Unreal `mark` line's. Drawn while the menu is closed and the game hides its cursor: the closest of each line with its title, the others with their distance, an arrow at the screen's edge for the closest out of view. The page also has the radar, and with the menu's tone (SDK 1.3) the threat alert and the treasure detector, as an Unreal game's. Needs the camera line. Instead of the Lua, `pins <label>,...`: the places of the `map pin` lines of these labels that the player has not discovered yet (the `map states` line's state below 2), each with its name; needs the `position` line. |
| `worldmap <label> level=<name> tiles=<pak>:<file with {n}> grid=<columns>x<rows> [first=<n>] tile=<pixels> affine=<a>,<b>,<c>,<d>,<e>,<f> [places=<pak>:<file>,...] [labels=<pak>:<file>] [texts=<pak>:<file>,...]` | A layer of the Map tab, below the Overlay's: the game's map tiles read from a pak (relative to the executable's folder; a split DDS, its full level in the highest `.dds.<k>`), `{n}` the tile's number (`first`, 0 by default, plus the row from the top times columns, plus the column), each `tile` pixels square (1024 at most, the same on every worldmap line); shown while the position line names `level`. A place lands at the first level's pixel (a x + b y + c, d x + e y + f) from the bottom left: a map turned from the engine's axes is drawn as it is. `places`: the level files' POI objects marked fast travel (several files separated by commas, one ending in `*` for every file starting so: `layers/quicktravel_*`), gone to by a double click (the teleport line); named by their own label (`CustomLabel`), else their location's (`labels`: rows `ui_map_label` with `location_id` and `ui_name`) in the game's texts (`texts`, `{language}` the language's name: French...; rows of cells key, English, translated; several files as for `places`). The route's stops are guided to by the overlay. |
| `map things <label> icon=<icon> [+done] <Lua>` | After the worldmap lines: things the game itself lists in the level it runs, asked every 10 seconds while the map is shown: one per line, `"x y z"`, then by tabs its title (empty: the label) and `done` once it is over. `+done`: those leave the map and count in the kind's progress (done/all). Icons as the Unreal kit's `map pin`. |
| `map pins types=<pak>:<file> names=<key prefix>` | Once, after the worldmap lines: the same files' other POI objects on the map. `types`: the table whose `poi_type` rows give each type's `label`, the text key of its name; `names`: those keys' prefix. |
| `map states <module>+<offset> list=<o>,<o> item=<o> place=<o>,<o> state=<o>` | After the map pins line: whether the player knows each place, read in the game's memory, for the build it was found on (hexadecimal offsets). From the pointer at the module's offset, through the two of `list`: a circular list, each node its next one first, its place's object at `item`; in it, at the first of `place` a pointer to its coordinates (three floats, at the second), and at `state` a whole number, 0 while unknown, 2 once discovered. The filters then offer to hide what the player does not know. |
| `map pin <label> types=<key>,... icon=<icon>` | After it: the places whose type's key is the prefix and one of these, on every layer, as one kind of the map's filters; each named by its own label, else its type's, in the game's texts. Icons as the Unreal kit's `map pin`. |
| `pictures <pak> <prefix> <suffix>` | Item pictures: the file *prefix* + icon + *suffix* of that zip archive, relative to the executable's folder. DDS in BC1, BC3, BC7 or 8-bit RGBA, read by the module (`src/cry/pak.cpp`) and given to the menu as pixels (SDK 1.5). |

`{count}` and `{key}` are replaced before the Lua runs. Group names and labels are English: the menu translates the ones
it knows, and the game's translations file the others.

## Finding the lines

A CryEngine game's Lua can be read while it runs: list a table's functions (`for k, v in pairs(player.soul) do ... end`,
its metatable's `__index` too), read its own scripts (`Scripts.pak` is a zip), and try a line before writing it. The
engine reads its own files with `System.LoadTextFile("Libs/Tables/item/item.xml")`, localization included
(`Localization/text_ui_items.xml`, in the player's language). Try what adds before what removes, and copy the saves
first: a game may save on its own.

## Limits

- Lua 5.1 only, as CryEngine ships it; the script system's class must have its RTTI (most builds do).
- The lines run on the game's main thread, between two of its frames: keep them short. A catalog of thousands of items
  read once takes a fraction of a second.
- A game whose script system is not updated during its loading screens answers nothing there: the lines wait.
