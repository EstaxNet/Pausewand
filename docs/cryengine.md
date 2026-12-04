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
show Money return math.floor(player.inventory:GetMoney())
hold Health player.soul:SetState("health", 9999)
hold "Never hungry" player.soul:SetState("hunger", 9999)
describe "Never hungry" Keeps the hero fed.
gold player.inventory:CreateItem("<money item>", 1, {count})
carried return mygame.carriedLines()
catalog return mygame.catalogLines()
give mygame.give("{key}", {count})
remove player.inventory:DeleteItemOfClass("{key}", {count})
icons ../../Data/GameData.pak Libs/UI/Textures/Icons/Items/ _icon.dds
```

A line starting with a space or a tab continues the line before it, so that longer Lua stays readable. A label with
spaces is quoted.

| Line | What it does |
|---|---|
| `game`, `exe`, `engine cryengine` | The game, its executable, and this format. |
| `script <dll>` | The DLL holding the engine (a CryEngine game often starts from a small executable). Its build is the game's: the `build` line records it, and the player is told when the game was updated since. |
| `version`, `theme`, `translations`, `build`, `requires` | As in an [Unreal manifest](manifest.md#game). |
| `define <Lua>` | Run before the lines below, once per Lua state: helpers they share, in a global table of their own (its `local`s are seen only by the functions it defines). |
| `ready <Lua>` | Returns true once a save is loaded; the other lines wait for it. |
| `hold <label> <Lua>` | A switch, "Infinite *label*" (a quoted label: its whole text). Its Lua runs four times a second while it is on. |
| `call <label> <Lua>` | A button. |
| `show <label> <Lua>` | A value read once a second, shown on the Player page (and pinnable). |
| `gold <Lua>` | Adds `{count}` money: the Player page's *Gold to add*. A negative count takes some away, when the Lua says how. |
| `describe <row> <text>` | The explanation under that row. |
| `carried <Lua>`, `catalog <Lua>` | What the player carries, and every item that can be added: one item per line, fields split by tabs: key, title, group, quantity, description, icon, weight, value. `\n` in a description is a line break. |
| `give <Lua>`, `remove <Lua>` | Add or remove `{count}` of the item `{key}`. The four inventory lines come together. |
| `icons <pak> <prefix> <suffix>` | Item pictures: the file *prefix* + icon + *suffix* of that zip archive, relative to the executable's folder. DDS in BC1, BC3, BC7 or 8-bit RGBA, read by the module (`src/cry/pak.cpp`) and given to the menu as pixels (SDK 1.5). |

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
