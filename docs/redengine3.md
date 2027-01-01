# REDengine 3 manifests

A REDengine 3 game keeps its rules in its scripts, and leaves a debug console behind them: every function its scripts
mark `exec` (`addmoney`, `additem`, `spawn`...) can be typed there. The generic module `red3_values` builds a game's menu
from a **manifest** whose lines are mostly those console commands, run on the game's own thread. What a command cannot
give (a value to show, the camera, what lies around the player) is read through the engine's own reflection, and the
items, their names and their pictures from the game's installed files. No code to build: a text file, sealed with the
game's theme like an [Unreal manifest](manifest.md).

## How it works

```mermaid
sequenceDiagram
    participant M as red3_values (its thread)
    participant Q as Queue
    participant T as Engine Tick (game's thread)
    participant C as Console executor
    M->>Q: "addmoney(1000)"
    Note over M: waits (3 s at most)
    T->>T: the game's own tick
    T->>Q: anything queued?
    Q->>C: Execute("addmoney(1000)")
    C-->>Q: what the console printed
    Q-->>M: done, or why not
```

- **Commands.** The console's executor is found in the executable by the text its debug server prints next to it; the
  engine's tick is hooked through its virtual table, and runs the queued commands between two frames, as one typed in
  the debug console would. Only the scripts' `exec` functions run this way. Several commands separated by `; ` run in
  the same frame (`src/red3/console.cpp`).
- **Values.** Each object knows its class, each class its properties by name, offset and kind; a name is an index in
  the engine's name pool. A path of property names from the game's object (`player.levelManager.level`) is followed
  through handles. **Every read goes through `ReadProcessMemory`**: a fault, even caught, can freeze such a game, so a
  read that fails returns nothing instead (`src/red3/objects.cpp`).
- **Writes.** The few values a line keeps (a `hold` switch) are found and written on the game's thread at its tick,
  so that a load, on that thread too, cannot free the object in between.
- **Files.** The item definitions (XML in the game's bundles), their names in the player's language (the texts file)
  and their pictures (the texture cache, BC2, BC3 or 8-bit RGBA) are read from the game's folder at start
  (`src/red3/files.cpp`). Nothing of the game is shipped, and a game update is followed.
- **Native methods.** A method of the game's object with no console command (the engine's free camera) is called
  through its virtual table slot, found from the method's registration in the executable, on the game's thread.

## A manifest

```
# My Game: its console's exec functions, its reflection (CMyGame), its bundles.
game My Game
exe MyGame.exe
engine redengine3
version 1.0.0
theme MyGame.theme
translations MyGame.lang
root CMyGame
show Level player.levelManager.level
show Money player.inv#Money
button "Restore health" healme()
switch Invincible god()
switch "Infinite stamina" removefact("debug_stamina"); addfact("debug_stamina") / removefact("debug_stamina")
describe "Infinite stamina" The game's own cheat. Kept in the save.
hold Invisibility player.isGameplayVisible 0
gold addmoney({count})
button world "One hour later" wait(0,1)
speed slow({speed})
position player.transform
world activeWorld
teleport tptopos({x},{y},{z})
itembundle ../../content/bundles/xml.bundle
itemfiles gameplay\items
texts ../../content/{language}.strings
pictures ../../content/texture.cache gui_new\
give additem('{key}',{count})
remove removeitem('{key}')
summon spawn('{alias}',{count})
summon Beasts wolf picture=textures\journal\bestiary\wolf.png wolf
```

The rows follow the grammar every engine's manifest shares: `<kind> [world] <label> [options] <command>`. A label with
spaces is quoted; an option is `name=value` or `+flag`, before the command (`::` ends the options, for a command that
would look like one). Lines starting with `#` are comments; a line starting with a space continues the one before.

## Lines

| Line | What it does |
|---|---|
| `game`, `exe`, `engine redengine3` | The game, its executable, and this format. |
| `version`, `theme`, `translations`, `build`, `requires` | As in an [Unreal manifest](manifest.md#game). |
| `button [world] <label> <command>` | A button on the Player page, or with `world` the World page. Several commands separated by `; ` run in the same frame. With `pick=time`, `pick=weather` or `pick=season` after its label, the row is one option of a choice row instead ("Time of day", "Weather", "Season", the options in the order of their lines): the option is done once the choice has stayed on it a moment or the menu closes, so going past options does none of them, and a choice the menu restores from the player's settings is never done. |
| `switch [world] <label> [state=<path>&<hex bits>] [+again] <command>` | A switch on the Player page, or with `world` the World page. The command runs at each change: a game's own on/off command (`god()`), one given `{on}` as `true` or `false` (`ShowAllFT({on})`), or one for on and one for off split at the last ` / `. The last two are given the menu's state at start, off too, and again after the engine stalls (a load); after a game's own on/off command, the switches of its page are given again. With `+again`, the on command is given again every few seconds while on, for a state the game itself undoes. With `state=<path>&<hex bits>` before the command, for a game's own on/off command: the switch reads there, every 5 s, whether the game has it on, and sends the command only when it differs (a save may already hold it, and a command that flips would turn it off). |
| `hold <label> <path> <0\|1\|int:<n>\|float:<x>> [<path> <value>]...` | A switch on the Player page keeping one or more properties at their values while on: a **bool** with `0` or `1` (one byte written), an **int** or a **float** with `int:` or `float:` (four bytes: the path must name a property of that kind; its last name may be `<name>:<hex>`, that offset in the array the property holds, as `show` reads it, or `<name>@<size>[<at>=<n>]:<hex>`, that offset in the array's item of that size whose int at `<at>` is n: a stat by its type, `statPoints@c[8=3]:0`), written again a few times a second (a load remakes the object); the game's own value given back when off. Needs `root`. |
| `hold pausewand <label> eyes=<bone>,<cm ahead>,<cm up> [hide=<category>,...] [still=<bool property> turn=<Method>({yaw}, ...)] [unless=<flag>,...]` | A choice on the Pausewand page, in a game seen from behind the character: third person, the game's own and the first shown, or first person, the world seen from their eyes. Once in a manifest. The camera that follows the character answers from there instead of from behind; its angles, its aim and the rest of the game are as before. A scene, a dialogue and the free camera have cameras of their own and keep them. `eyes` names a bone of the character (`head`), then how far ahead along the look and how far up, 50 cm at most each way; its swing is softened, and the eyes go a little further ahead when the player looks behind the character, past what is on their back. `hide`: the categories of the items worn that are not drawn meanwhile (a head, a hairstyle), their shadow neither. `turn`: a script method of the character's, called with `{yaw}` (degrees) once the look is 40 degrees away from the body while the bool property `still` is true, so that the body follows: `still=player.isResting turn="FaceThere({yaw}, 0.2)"`. `unless`: the game's view while one of these is true, written as on an `overlayhide` line. Needs `position`, and `inventory` with the `items` line's options for `hide`. |
| `holdeach <label> <array> [if <bool property>] <field>=<field>` | A switch on the Player page: in each object an array of handles holds (`player.effectManager.effects`), maybe only those whose bool property is true (`if isPotionEffect`), a float property kept at another of its own (`timeLeft=duration`: an effect that never runs out), at each pass. Nothing given back when off. Needs `root`. |
| `holdeach <label> [near=<metres>] <array, or classes [if\|unless <condition>]> <Method>([arguments])[; ...]` | With methods in place of the fields: a switch on the Player page calling the game's own script methods, one after the other, on each thing named as in a `mark` line (an array's things, or the stored entities of classes) within `near` metres of the character, once each time one is newly there: `holdeach "Pick plants" near=5 MyPlant unless isEmpty Gather(); OnGathered()`. `near` is required with classes, and needs `position`. Arguments are written as in the game's console, without quotes; one not given is zero. The method is looked for in the thing's class, then those it derives from, private ones included; a native method (`import`) is refused. Lines with the same label share one switch. Nothing is undone when off. |
| `holdeach "Auto loot" near=<metres> loot=<ground\|bodies\|plants\|chests> from=<inventory> [owned=<flags>] [skip=<flags>] <classes [if\|unless <condition>]> <Method>(...)[; ...]` | A line of the [Auto loot page](#the-auto-loot-page) instead of a switch: where those things lie, and the property holding their inventory. `near` is the distance at first. `owned`: taking from a thing is a theft when one of these flags is true; `skip`: a thing is left alone when one is. A flag is a bool property, `<property>#` a text that is not empty, `!` before either negates it; several are separated by commas. The methods are called on the things something was taken from. Needs the `inventory` line's `take=` and the `items` line's options. |
| `choice <label> factors=<factors> <path>...` | A choice on the Player page (factors `1,2,3,5,10`, the first 1) multiplying **float** properties by the one chosen: the game's own values times it, written again after each load; `×1` gives them back. A path `ability:<ability>.<attribute>.min` (or `.max`) is what an ability's definition gives to an attribute, for every character having it, those already there too; the game draws between the two bounds: name both. Definitions are never in a save. A path ending in `component(<class>):<hex>` is the float at that offset in the entity's first component of that very class (`player.component(CMyComponent):40`), for one no property names. Needs `root`. |
| `choice [world] <label> factors=<factors> base=<number> [+divide] <command>` | A choice on the Player page, or the World page, among factors (`1,0.5,0.333`, the first 1, each above 0), running the command with `{value}`: the base (the game's own value, above 0) times the factor chosen, or divided by it with `+divide` (`setzoom({value})`: a range `×2` gives half the zoom). Given when chosen and again after each load; `×1` is never given before another factor was, then given back once. |
| `amount <label> default=<amount> <command>` | An amount typed on the Player page, run with `{count}` at each Enter. |
| `gold <command>` | The Player page's *Gold to add*: adds `{count}` money. |
| `speed <command> [/ <Method>(<name>)]` | The World page's *Game speed*, x0.25 to x4: `{speed}`, given again after each load. After ` / `, how the game's own speed is given back: the game object's native method taking off the time scale of that name, which the command had set (one left at 1 can hide the game's own slow motion); the command with 1 if it is not found. With it comes *Pause while the menu is open*, a switch (off at first) stopping the game for as long as the menu is open. |
| `base <name> +code <signature>`, `patch pausewand <label> <base>[+<hex>] <hex byte>...` | A place in the game's own code, found by its bytes, and a switch of the Pausewand page writing others there while on: [the game's first screens](manifest.md#the-games-first-screens). |
| `describe <row> <text>` | The explanation under that row. |
| `section <title> <row text>...` | Those rows under a heading the player opens and closes, on the page they are on (several lines with the same title add to it; on a page in sections, the rows none names show under "Other"). The title is translated like a row's text. See [sections](manifest.md#sections). |

### Values from the game's objects

| Line | What it does |
|---|---|
| `root <C++ class>` | The game's object, where each path starts, found by its class. |
| `show <label> <path>[ + <path>]` | A value shown at the top of the Player page, read once a second: property names from the root (handles followed); the last may be `<name>:<hex>` (the int at that offset in its array), or a path to an inventory then `#<item>` (that item's quantity). |
| `items <array> <size> <name> <quantity> [id=<offset> category=<offset> tags=<offset>]` | How an inventory's items lie in its component (hexadecimal): the array's offset, an item's size, its name's and quantity's offsets; for auto loot, those of the item's own number, its category and its tags. |
| `inventory <path>` | The Inventory page: what the inventory component there holds, named from the Add items catalog; Add gives more of the items checked. |
| `inventory <path> take="<Method>({to}, {item}, {count})" [weight=<Method>] [quality=<Method> grades=<names> graded=<groups>] [leaves=<tags>] [quest=<tags>] [combat=<flag>] [full=<path>.<Method>(...) [load=<path>.<Method>(...) limit=<path>.<Method>(...) [unlimited=<switch>]]]` | With options, how [auto loot](#the-auto-loot-page) goes through the game's scripts. `take`: the inventories' method moving an item, `{to}` the character's inventory, `{item}` the item's number, `{count}` how many. `weight` and `quality`: their methods giving a lot's weight (a float) and an item's quality (a whole number, 1 the lowest), `grades` the qualities' names from the lowest, `graded` the groups the limit is for. `leaves`: the tags of the items never taken; `quest`: those of a quest's, taken only when the player asks for them. `combat`: a flag of the game's object, true in a fight. `full`: the method of an object saying whether the character carries too much; `load`, `limit`: those giving the weight carried and the most without that (floats); `unlimited`: the label of the Player page's switch that lifts that limit. |
| `position <path>`, `world <path>`, `teleport <command>` | The World page's saved positions: where the character stands (a pointer to its x, y, z), the world object (its file's name is the map of a position), and the command moving it to `{x}` `{y}` `{z}`. Together. |
| `freecamera <method> <place getter> <state getter>` | The World page's *Free camera*: the engine's own, turned on and off by the game object's native method (one bool parameter), moved by the module through the object the place getter reads; the state getter's flag tells when the game turned it off itself (a load, a scene). Needs `root`. |
| `bindings <path>` | The player's own key file, under their Documents folder: the free camera moves with their forward, back, left, right, up and sprint keys (else keys by position). |

### The Add items and Summon pages

| Line | What it does |
|---|---|
| `itembundle <path>` | A bundle holding item definitions, from the executable's folder (several lines allowed). |
| `itemfiles <part>` | The definitions' XML files: those whose name holds it (several: an item defined again keeps the first line's definition). |
| `texts <path>` | The texts file, `{language}` replaced by the menu's language. |
| `textlanguage <menu> <file>` | The texts file's name for a menu language (`ja jp`). |
| `group <category> <Group>` | The page's group of a category of items; others go to Miscellaneous. |
| `exclude <tag>` | The items with this tag are not offered (quest items...). |
| `worldmap <label> world=<name> size=<metres> levels=<lowest>-<highest> tile=<pixels> <cache> <prefix> [pins=<bundle>:<file> travel=<kind>,... names=<key prefix>]` | A layer of the Map tab: the map of the world the `world` line names, its tiles `<prefix>level<L>\tile<x>x<y>.jpg` in the texture cache (2^L each way, rows going up, `tile` pixels square: 1024 at most, the same on every worldmap line) for each level from lowest to highest, covering the world's square of `size` metres centred on its origin. Quote a label with spaces. The character is shown on it. With `pins`, the places of a map pins resource (a CR2W file of `SEntityMapPinInfo` in that bundle) whose kind is one of `travel`, named by the text whose key is `names` followed by the pin's entity name; a place clicked twice is gone to by the teleport line, within the world the character is in. The route's stops are guided to by the overlay. |
| `map pins system=<getter> known=<method>,... done=<method>,...` | Once, after the worldmap lines: the same files' other pins on the map, and where their state is: the game object's native getter of its map manager (`GetCommonMapManager`), and the manager's native methods telling whether a pin is known or done (`IsEntityMapPinKnown`...), whose sets of names are read in place, nothing called. A place known by none counts as not uncovered yet. With `placed=<count getter>,<area getter>` (the same map manager's native getters: how many pins the player has placed, the area they stand in), the player's own marker is on the overlay too, with its distance. |
| `map pin <label> types=<kind>,... icon=<icon> [+done]` | After it: the pins of these kinds, on every layer, as one kind of the map's filters, each named by the text whose key is the worldmap line's `names` and its kind, else the label. `+done`: they leave the map once done, and count in the kind's progress (done/all). Icons as the Unreal kit's `map pin`. |
| `pictures <cache> <part>` | The items' pictures: the texture cache holding them, each under its item's icon path after `<part>`. Each item's weight (from its base abilities) and value (its price) are shown beside it too. |
| `give <command>` | Adds `{count}` of the item `{key}`. Needs `itembundle`, `itemfiles` and `texts`. |
| `remove <command>` | The Inventory page's Remove: `{count}` at once, or one each time when the command has no `{count}`; never more than is carried. |
| `summoner <command>` | Brings `{count}` of the creature `{alias}`: the Summon page. |
| `summon <group> <name key> [picture=<texture>] <alias>` | A creature the Summon page offers: its name from the game's texts, its picture from the texture cache (with `pictures`). |

### The Auto loot page

The same page in every kit (`modules/common/auto_loot.hpp`), just above Pausewand's own: *Loot around me*, the *Auto loot* switch, then
the player's choices: where to take from, quest items (off at first; on, no type nor limit holds them back), the item
types (the groups of Add items: never, within the limits, or always), the least value, the most weight, the least value
for the weight, the least quality, the quality from which no limit holds, the most of each item (once that many are
carried, the others are left; a stack is taken whole), the distance, and whether to go on in a fight or when overloaded
(off, an item that would overload the character is left too, a quest's as well, where the game tells the weights). An item
is taken when its type is and it is within every limit (`src/core/loot_rules.hpp`); a choice the game gives no means for
is not shown. The value is the item definitions'.

Twice a second, the things newly within the distance are read in place, then taken from on the game's thread, item by item, by the
game's own method; a message then says how many were. A thing already looked at is looked at again when the player changes a choice or comes back, and at each look while it holds
something left only for what the character carries (its weight, or the most of each item).

### The Overlay page

| Line | What it does |
|---|---|
| `camera <world> <getter> <place> <angles> <fov>` | The game's camera: the world object's path, the getter of its camera director, and the director's offsets of its place, angles and field of view (hexadecimal). |
| `mark <label> icon=<icon> [+hostile\|+neutral\|+friend] [+treasure] <array>` | One switch: the things an array property holds (`player.hostileEnemies`), marked where they stand. `+hostile`: an enemy (red, the threat alert); `+neutral` (yellow, its switch off at first: a town is full of them) and `+friend` (green): the others, a dead one not marked and an enemy left to its line; `+treasure`: a treasure (the detector). |
| `mark <label> icon=<icon> [flags] <Class>[,<Class>...] [if\|unless <condition>]` | One switch: the stored entities of those classes (with `storage`), maybe only those meeting a condition: a bool property (`unless isEmpty`), an enumeration's among some values (`if groupKind=1,3`), or an inventory's path then `#*` (it holds something: `if inv#*`) or `#tag:<tag>` (it holds an item having that tag in the item definitions, with `itemfiles`: `if inv#tag:relic`). A thing two lines mark shows as the first one's. |
| `storage <member> <elements> <count> <size>` | The game object's storage of gameplay entities (hexadecimal). |
| `health <manager> <stats> <kind> <size> <current> <most> <kind at> [posture=<kind>@<property>]` | The enemies' health bars over their markers (the `+hostile` lines' things): their manager's path, its array of stats, the property naming the health's kind, the stats' size and offsets (hexadecimal); `posture=` another stat of the array by its kind (a whole number), drawn as a thinner bar under it: what an enemy loses before it gives way, only for those whose int property named after the `@` is 1 (people, not beasts). An enemy with none left is not marked. |
| `title <condition>...` | The game's title screen: every condition true, each a native getter of the game's object (`IsActive()`), a bool property's path, or a chain of native getters and the class of the object it reaches (`GetGuiManager().GetRootMenu()=<Class>`, `*` after a name's beginning); `!` before one negates it. There, menu closed, Pausewand's logo shows in the screen's top right corner, and neither the menu nor the rows' shortcuts work. |
| `overlayhide <flag>` | Nothing drawn while it is true (several lines: any): a native getter of the game's object (`IsPaused()`, `GetPhotomodeEnabled()`), or a bool property's path. |

The page itself (range, minimum value, radar, arrows, threat alert, treasure detector, session summary) is the one every
engine's module shares.

## Finding the lines

- **Console commands.** The game's scripts are plain text: every `exec function` is a candidate, and reading it shows
  what it does (a cheat may toggle, set a fact, or need an argument). Try a command before writing its line, and copy
  the saves first: a game may save on its own.
- **Facts.** Many of a game's cheats are facts its scripts check (`FactsQuerySum("...")`): `addfact` and `removefact`
  turn them on and off, and the save keeps them.
- **Paths.** A property's name is the scripts' own (`var isGameplayVisible : bool;`): the reflection finds it by name,
  native or scripted.
- **Offsets.** What reflection does not name (an inventory's items, the storage of entities, the camera director) is
  measured once in memory and written in hexadecimal; a game update may move them, and the `build` line tells the
  player.

## Limits

- Commands run on the game's thread between two frames; one waits while the game is paused or loading, and is dropped
  after 3 s.
- A script cannot be replaced: what a script mod does by rewriting a function, a line can only do through a command, a
  fact or a value the function reads.
- Reads never fault, so a wrong path or offset shows nothing rather than crashing the game: the log says which line
  could not be read.
