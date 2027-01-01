# Chrome manifests

Techland's C-Engine (once called Chrome) ships as a library whose functions are exported with their C++ names: the
level, the camera, the objects' places, their fields, the weather. The generic module `chrome_values` calls those by
name, on the game's own thread, and builds a game's menu from a **manifest**. Only what belongs to the game itself (its
player, its session, its teleport, its spawner) is found by signatures, in the game's own library. No code to build: a
text file, sealed with the game's theme like an [Unreal manifest](manifest.md).

## How it works

- **The engine by its names.** At start the module waits for the engine's and the game's libraries (`engine_x64...`,
  `gamedll...`), then looks up the exported functions it calls. One missing is said in the log, and the module does
  nothing more: another version of the engine.
- **The game's thread.** Everything is asked between two frames, in a function the game calls once a frame. A load
  makes the rows wait.
- **The game's own part by signatures.** `base` lines are the [memory kit's](memory.md): a signature of the game's code,
  then the global it reads or the function it calls; places follow pointers from there.
- **Characters by their presets.** The engine describes each character by a text of presets
  (`Character;Guard;Tier;Tier_2`). A `summon` line asks for one the same way, a `mark` line recognises them by it, and
  the name of a summon tile is shown over a character met in the world.

## A manifest

The names, offsets and signatures below are invented.

```
game My Game
exe MyGame.exe
engine chrome
version 1.0.0

base Player 48 8B 05 ?? ?? ?? ?? 48 85 C0
base Session 48 8B 0D ?? ?? ?? ?? 48 85 C9
base Clock 48 8B 15 ?? ?? ?? ?? 48 85 D2
base Teleport disp=1 next=5 E8 ?? ?? ?? ?? 84 C0
base Spawn +code 48 89 5C 24 08
base SetHour +code 40 53 48 83 EC 20

position Player 0
teleport Teleport
position hour=SetHour day=10/14 Clock 0

hold Invincible Session 10 2A byte:1

button world Noon pick=time hour=12
button world Rain pick=weather weather=rainy
button world "Natural weather" pick=weather weather=natural

summoner Spawn
summon Guards "Guard with a spear" Guard_Spear
mark Enemies icon=swords class=Creature health=30.8.10/14 +hostile Danger;
kill Enemies call=1A8
mark Chests icon=chest class=Chest +treasure Loot unless opened=3
```

## Reference

| Line | What it does |
|---|---|
| `base <name> [disp=<n>] [next=<n>] [+code] <signature>` | An address in the game's library, by a signature of its code (see [Memory manifests](memory.md)): a global the code reads; `disp=1 next=5`, the function a call goes to; `+code`, the match itself |
| `hold [world] <label> [off=<n>] <place> <byte:<n>\|int:<n>\|float:<x>\|bit:<n>[,<n>...]>` | A switch keeping that value at the place while on, the game's own given back when off. Several lines of one label make one switch |
| `hold <label> <loot=<on\|ground\|bodies\|plants\|chests>\|type=<group>> <place> byte:1`, `hold <label> loot=distance <place> float:<metres>` | For a game with an auto loot of its own: its settings, held as the Auto loot page's choices say while its switch is on, the game's own given back when off. `loot=on`: the one turning it on, needed; a word of where from; a type of items (`_` for a space); how far, the distance until the player says otherwise |
| `hold pausewand <label> [call=<function> shown=<hex>] <place> <byte:<n>\|int:<n>\|float:<x>\|bit:<n>[,<n>...]>` | On the menu's own page, a choice between first person, the game's own view, and third person, for a game that has one it does not offer: that value kept at the place while it is chosen, one line a value, all of one label. On one of them, `call=`: the base's function changing the view, called with the player's object, third person or not, and true (as the player asks); `shown=`: in the player's object, the byte where the game keeps what was asked, so that it is asked again after a load. Needs a `position` line |
| `patch [world\|pausewand] <label> <base>[+<hex>] <hex byte>...` | A switch (on the World page with `world`, on the menu's own with `pausewand`) writing those bytes into the game's code while on, at a `+code` base's match (plus the offset), whose signature must reach the bytes replaced; the code's own given back when off. Several lines of one label make one switch, each writing its own place; a `hold` line cannot have the same label |
| `choice [world] <label> factors=<factors> [+bonus] <place>` | A choice multiplying the float there by the one chosen, as the memory kit's (see [Memory manifests](memory.md)); `+bonus`: the float is what the game adds to 1. Several lines of one label make one choice |
| `choice [world] <label> factors=<factors> rows=<hex>:<name>,<name>... <place> float@<hex>...` | The same over one of the engine's lists: the place is the list (its pointer, then how many), each row that many bytes with the pointer to its name first. Those floats of each row whose name starts with one of the names are multiplied, when above 0 (`rows=30:Brew_,Snack_ Effects float@18`: how long what is drunk or eaten lasts). Needs a `position` line: the list is read once a character is there |
| `title <place>` | Where the game keeps the session being played: while it is null, the game is at its title screen and the menu shows its logo |
| `overlayhide <place> [+byte]` | The Overlay page draws nothing while the number there is not 0 (how many of the game's menus are open, a cutscene playing): four bytes, or that byte alone with `+byte` (a bool, its neighbours something else); as many lines as there are such numbers. With `mark` lines |
| `position <place>` | Where the player's object lies: the saved positions (with `teleport`), the Overlay page and the summons need it |
| `teleport <function>` | The base's function moving the player's object |
| `position hour=<function> day=<hex>/<hex> <place>` | The base's function setting the hour, and where the game's clock object lies; `day=`, two offsets in it: its day, then the day its last change was made, put back to the first after a change (else the game counts a night gone by) |
| `button [world] <label> [pick=time\|weather] hour=<0-24>\|weather=<name>` | A button setting the hour, or the weather: `foggy`, `clear`, `overcast`, `cloudy`, `rainy`, `stormy`, or `natural`, the game's own again. With `pick=`, one option of that choice row |
| `button [world] <label> call=<hex> <place>` | A button calling the function at that offset in the virtual functions of the object at the place, with nothing else (the game's own function opening one of its menus) |
| `button [world] <label> call=<function> with=<n> [ask=<function>] <place>` | A button calling the base's function with the object at the place and that number. Both functions say yes or no: `ask=` is asked first, with the same, whether it may be done now (the game saved) |
| `button [world] <label> call=<function> all=<class> [done=<hex>] [open=<hex>] <place>` | A button calling the base's function on each component of that class the engine keeps in its pool, which starts at the place, but those whose byte at `done=` is set already, or whose byte at `open=` is not (every place of the map made known, but those the game keeps closed) |
| `button [world] <label> forget=<hex> learnt=<hex>,<hex> skills=<hex>,<hex> node=<hex>,<hex> bought=<hex> kind=<hex> kinds=<n>,... <place>` | A button forgetting the skills bought with points, by the function at that offset in the virtual functions of what keeps those learnt; the game counts the points left by itself. From the object at the place: the pointer to it, then its tree of skills; the pointer to the manager, then its list of every skill. Before a node of the tree: a skill's number and how it was learnt (0: bought). In a skill: the byte set when points buy it, and its kind, one of `kinds=` |
| `freecamera <place> forward=<n>:<hex> back=<n>:<hex> left=<n>:<hex> right=<n>:<hex> up=<n>:<hex> down=<n>:<hex> [fast=<n>:<hex>]` | The World page's Free camera, flown with the player's own keys: the place holds the game's list of keys (a pointer to scan codes, then how many), each direction its number in the list and the scan code of the game's default key, taken when the list has 0 there (`forward=3:11`). Needs `position` |
| `show <label> <byte\|int\|float> <place>` | A value at the top of the Player page, read once a second. |
| `amount <label> default=<n> call=<hex> [with=<n>] at=<hex> <place> [+gain]` | An amount typed on the Player page, added at each Enter (a negative one takes away; never below 0). The object at the place adds it itself: the function at that offset in its virtual functions, called with it, the amount and `with` (0 without). `at`: where the object keeps what there is, an int. `+gain`: the function only adds, a negative amount is refused (experience) |
| `catalog <place> list=<hex> id=<hex> title=<hex> detail=<hex> rank=<hex> [icon=<hex>[,<class>:[>]<hex>]... icons=<pack>:<texture with {name}> [atlas=<pak>:<file>]] [number=<hex> [colour=<hex>] [bundle=<class>:<hex>]]` | Every item the game describes. In the object at the place, `list` holds a pointer to pairs of pointers, the second one the description, then how many there are. In a description: its id, the text keys of its name and of its detail (none: `&<id>_n&` and `&<id>_d&`), the byte of its rank. The names are asked of the game, in its language. `icon`: where the description keeps its picture's name, then where those of some classes do; with `>`, the id of another item is there, whose picture is shown (a blueprint's; needs `number`); `icons`: the resource pack holding them and the texture's name there; `atlas`: the `.atlas` file, in a `.pak`, listing those kept in larger textures of that pack. `number`: the engine's number of the item; `colour`: its colour of rarity (a byte's upper half, 0 the commonest), for a mark's `rare=`; `bundle`: in the descriptions of that class, the list of the items they hold |
| `carried <place> sections=<hex>[><hex>],... list=<hex> item=<hex> count=<hex> [taken=<hex>[><hex>...]]` | The Inventory page. The object at the place holds the pointers to its sections (`>`: one within a section); in a section, its list of items; in an item, its description (as the `catalog` line's) and how many. Those of the `group` lines' classes are shown. Comes with `remove=` on the `give` line. `taken`: from that object, the list of the numbers of everything ever collected (`>`: in what the pointer before leads to), for a `map pin` line's `+done` |
| `group <Group> <class>[,<class>...] [ids=<id>[,<id>...]]` | The Add items page's items whose description is of one of those classes (its C++ name), under that group; `ids`: these items alone. One tile a name, its best rank; an item the game does not name is left out. |
| `exclude <text>[,<text>...]` | Left out too: the items whose id holds one of the texts (tests, quests). |
| `give <function> holder=<hex> [remove=<function>]` | Gives the items picked. The function, a `+code` base, is called with what the player's object holds there, the player's object, the item's id and how many. `remove`: the one taking some away, called with the player's object, the id and how many. `catalog`, `group` and `give` come together. |
| `kill <mark label> call=<hex>` | The Player page's Kill nearby enemies: the characters of that `+hostile` mark line with a `health=`, within 40 m, by the game's function at that offset in the virtual functions of what their health lies in |
| `summoner <function>` | The base's function asking the game for a character |
| `summon <Group> <label> [picture=<name>] <character>[;<preset>;<value>...]` | A tile of the Summon page: the character of that name, with the presets given; `picture`: its picture, named as the catalog's `icons` and `atlas` have them |
| `mark <label> icon=<icon> class=<class>[/<hex>[:byte]],... [health=<path>/<most>] [rare=<hex>:<n>] [+hostile\|+neutral\|+friend] [+treasure] [+shown] <text>[,<text>...] [unless <field>=<number>]` | A switch of the Overlay page: the objects of those classes whose presets hold one of the texts (`*`: all of them), but those whose field is that number (a chest emptied). `class=`, after a `/`: how far from the object's script lies the engine's list of what one of that class still holds, or, with `:byte`, a byte that is not 0 once nothing is left; an emptied one is left out. The list is believed at any distance; by its byte, one seen emptied stays left out from afar until the next load (a game may close it again once the player is far). `health=`: offsets in hexadecimal from the character's object, the last one its health, after the `/` its most. `+neutral` (yellow, its switch off at first: a town is full of them) and `+friend` (green): the others. `+hostile`: enemies, with health bars and the threat alert (put the bosses' line before: a thing is marked by the first line that takes it, and a line switched off leaves it to the next ones); `+treasure`: what the treasure detector looks for; `+shown`: only those the engine draws (it keeps one picked up, no longer drawn; one far away is not drawn yet). `rare=`: only those whose item (its number, that far from the object's script) has that colour of rarity or a rarer one, by the `catalog` line's `colour=` |
| `worldmap <label> level=<name> tiles=<pack>:<texture with {x} and {y}> grid=<columns>x<rows> area=<left>,<top>,<right>,<bottom> detail=<pixels a metre> water=<height> levels=<n> tile=<pixels>` | The Map tab, while the character is in that level: the level's relief, buildings and all, drawn from above with its light and shadows. It is read from squares, textures of a resource pack (`.rpack`, its path from the executable's folder) that hold a byte of height a pixel. `{x}` and `{y}`: the square's column and row, 0 for the lowest x and z. `area`: the x and z of the map's edges, in the game's metres; the left and top ones the higher turn it by half, for a game whose own map is so. `detail`: the squares' pixels a metre; the area is a whole number of pixels for each square, and each may hold one more row and column, the next one's. `water`: the height, 0 to 254, the water lies at. Needs `position` and `teleport`: a double click on the map's places goes there |
| `map pins <pak>:<file>` | After it: the level's list of places (its `.location_mgr` file, in a `.pak`) |
| `map pin <label> types=<n>[,<n>...] icon=<icon> [up=<metres>] [+done]` | After it: the places of those kinds, by the engine's numbers. `up`: how much higher the character arrives (a place inside a wreck: on its roof). `+done`: they leave the map once their item (all of a bundle's) is collected, by the `carried` line's `taken=`, and count in its progress |
| `map marker <base> at=<hex>[,<hex>]... shown=<hex>` | After them: the marker the player sets on the game's map, three floats through the base's hops, and how far after them lies the byte saying it is set. The World page gets "Go to the map marker" (the nearest place of the map's `pin` lines), the Overlay "Map marker". With `mark` and `teleport` lines |

The header lines (`game`, `exe`, `version`, `theme`, `translations`, `build`, `requires`), `describe` and `section` are
those of the [Unreal manifests](manifest.md).

With a `position` line come rows that need no line of their own: the game speed and the pause while the menu is open
(World), the field of view (the Pausewand page). The game asks its engine for its own speed and field of view at each
frame: what it asks is changed on the way, never written over.

## Limits

- The engine's functions are called by their exact C++ names: a game on an older version of the engine may lack some.
- The map's pictures are read when they are not packed inside their resource pack, in BC1 and BC7 alone; the items' likewise.
- A move far from where the game has loaded its surroundings shows them a little at a time.
