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
mark Chests icon=chest class=Chest +treasure Loot unless opened=3
```

## Reference

| Line | What it does |
|---|---|
| `base <name> [disp=<n>] [next=<n>] [+code] <signature>` | An address in the game's library, by a signature of its code (see [Memory manifests](memory.md)): a global the code reads; `disp=1 next=5`, the function a call goes to; `+code`, the match itself |
| `hold [world] <label> [off=<n>] <place> <byte:<n>\|int:<n>\|float:<x>\|bit:<n>[,<n>...]>` | A switch keeping that value at the place while on, the game's own given back when off |
| `position <place>` | Where the player's object lies: the saved positions (with `teleport`), the Overlay page and the summons need it |
| `teleport <function>` | The base's function moving the player's object |
| `position hour=<function> day=<hex>/<hex> <place>` | The base's function setting the hour, and where the game's clock object lies; `day=`, two offsets in it: its day, then the day its last change was made, put back to the first after a change (else the game counts a night gone by) |
| `button [world] <label> [pick=time\|weather] hour=<0-24>\|weather=<name>` | A button setting the hour, or the weather: `foggy`, `clear`, `overcast`, `cloudy`, `rainy`, `stormy`, or `natural`, the game's own again. With `pick=`, one option of that choice row |
| `summoner <function>` | The base's function asking the game for a character |
| `summon <Group> <label> <character>[;<preset>;<value>...]` | A tile of the Summon page: the character of that name, with the presets given |
| `mark <label> icon=<icon> class=<class>,... [health=<path>/<most>] [+hostile] [+treasure] <text>[,<text>...] [unless <field>=<number>]` | A switch of the Overlay page: the objects of those classes whose presets hold one of the texts, but those whose field is that number (a chest emptied). `health=`: offsets in hexadecimal from the character's object, the last one its health, after the `/` its most. `+hostile`: enemies, with health bars and the threat alert; `+treasure`: what the treasure detector looks for |

The header lines (`game`, `exe`, `version`, `theme`, `translations`, `build`, `requires`), `describe` and `section` are
those of the [Unreal manifests](manifest.md).

## Limits

- The engine's functions are called by their exact C++ names: a game on an older version of the engine may lack some.
- A move far from where the game has loaded its surroundings shows them a little at a time.
