# REDengine 4 manifests

A REDengine 4 game describes its own classes and functions to its engine: a registry holds every class, every global
function and the game's systems (its transactions, its time, its quests...). The generic module `red4_values` builds a
game's menu from a **manifest** whose lines are calls of those functions, found by their names through the registry and
run on the game's own thread, between two frames. No code to build: a text file, sealed with the game's theme like an
[Unreal manifest](manifest.md).

The engine's own functions (how to call a function, the registry, the game's thread) are found through the address file
the game ships beside its executable: the manifest names it.

## How it works

```mermaid
sequenceDiagram
    participant P as Player
    participant M as red4_values (its thread)
    participant G as Game's thread
    P->>M: Enter on a row
    M->>G: the row's call, queued for the next frame
    G->>G: the receiver found (a system, the character), the function and its parameters read from the registry
    G->>G: the arguments made by their parameters' types, the function run
    G-->>M: worked, or why not
    M-->>P: a notification
```

## A manifest

The systems, functions and records below are examples: each game has its own, listed by its engine's registry.

```text
game My Game
exe MyGame.exe
engine redengine4
addresses mygame_addresses.json
version 1.0.0

gold gameTransactionSystem.GiveItemByTDBID(player, Items.money, {count})
button "Full health" player.Heal(100)
button world Midnight SetTime(0, 0)
switch Invincible gameGodSystem.Add(playerid, 0, Pausewand) / gameGodSystem.Clear(playerid, Pausewand)
amount Bullets default=100 gameTransactionSystem.GiveItemByTDBID(player, Ammo.HandgunAmmo, {count})
describe "Full health" Back to full health at once.
```

## Lines

| Line | What it does |
|---|---|
| `game`, `exe`, `engine redengine4` | The game, its executable, and this format. |
| `addresses <file>` | The game's address file, beside its executable: the engine's functions, by id. |
| `version`, `theme`, `translations`, `build`, `requires` | As in every manifest ([Unreal manifests](manifest.md)). |
| `button [world] <label> <call>` | A button on the Player page, or the World page. Several calls separated by `; ` run one after the other. With `pick=time`, `pick=weather` or `pick=season` after its label, the row is one option of a choice row instead ("Time of day", "Weather", "Season", the options in the order of their lines): the option is done once the choice has stayed on it a moment or the menu closes, so going past options does none of them, and a choice the menu restores from the player's settings is never done. |
| `button [world] <label> +place <calls>` | A button that moves the character to the place its last call gives (x, y and z first; all 0: none now), as a saved position does: Back to the last point returns. Needs `position` and `teleport`. |
| `button [world] <label> items=<group> <calls>` | A button whose calls run for every record of a group of the Add items page (its `group` lines), `{key}` each one's: every garment put in the wardrobe. Not with `+place`; refused until the page's catalog is read. |
| `switch [world] <label> <on calls> / <off calls>` | A switch on the Player page, or the World page: its on calls at each turn on, and again after a load or a pause (the game may have remade what they changed); its off calls at each turn off. |
| `hold [world] <label> [every=<ms>] <calls> [/ <off calls>]` | A switch on the Player page, or the World page, whose calls run again and again while it is on (twice a second, or every `<ms>`, 50 at least): what they set is kept, "Infinite health" keeping the health pool at its most. Its off calls, if any, run once when it is turned off. Its calls wait while the game is paused (the menu open over it). |
| `choice [world] <label> <options> <on calls> / <off calls>` | A choice on the Player page, or the World page, among factors (`1,1.5,2,3`, shown ×1, ×1.5..., the first 1) or amounts added (`+0,50,100`, shown +0, +50..., the first 0). The first is the game's own: its off calls. Another runs the on calls with `{factor}` (the factor chosen) and `{bonus}` (the factor less 1: an additive bonus, ×3 adds 2; its factors 1 at least, a bonus never below 0) and `{inverse}` (1 / the factor, ×2 gives 0.5: a time where smaller is faster, a reload's, a shot's cycle) and `{inverse100}` (100 / the factor: a discount in percent, own value included, becomes the factor's with `{inverse100}` and `-100` added and a Multiplier `{factor}`), or `{amount}`, when it is chosen and again after a load or a pause, as a switch's: they take off what the row kept before adding it again (`?S.RemoveModifier(playerid, $m); $m = CreateStatModifier(MaxSpeed, Multiplier, {factor}); S.AddModifier(playerid, $m)`). Refused, the row shows the option the game has. |
| `choice [world] <label> +hold [every=<ms>] <options> <on calls> / <off calls>` | A held choice: the same options and placeholders, its on calls (the option chosen filled in) run again and again, as a hold's, while an option past the first is chosen (twice a second, or every `<ms>`, 50 at least), waiting while the game is paused; its off calls once when the first is chosen again. For what the game remakes, the weapon in hand's stats: `?S.RemoveModifier($id, $m); $w = T.GetWeapon(player); $id = $w.GetEntityID(); $m = CreateStatModifier(CycleTime, Multiplier, {inverse}); S.AddModifier($id, $m)`, the kept modifier taken off the weapon it was added to (the kept `$id`, before the weapon in hand is read again) before the new one is added, never stacked on a weapon put away and taken again. |
| `hold pausewand <label> view=<back>,<right>,<up> <calls> / <calls> / <calls>` | Optional, once, with `freecamera`. On the menu's own page, a choice between first person, the game's own and the first shown, and third person: the view goes out of the character's eyes, that far from them in metres along its look, closer in front of a wall (five rays of the engine's own, against what does not move), back in the eyes when less than half a metre is left or an `inmenu` line says so. The module moves `$camera` by its local transform at each of the game's ticks; the first calls run as the view goes out, the second again and again (20 times a second) while it is out, the third as it is back: what the game must show of a character it never draws from outside. `$camera` is kept for them. |
| `choice pausewand <label> +view <factors>` | Optional, beside it: how far back the view stands, times the factor chosen (`1,0.7,1.5`). |
| `hold [world] <label> near=<metres> [every=<ms>] [each=<words>] <query> [<Class>,...] [if <Getter>] [unless <Getter>] <calls>` | A hold whose calls run for each thing found that close to the character, named as in a `mark` line: `$each` in them is the thing (`hold "Auto loot" near=4 TSQ_ALL gameItemDropObject unless IsQuest S.Take($each, player)`). They run again and again while it is on: name only things there is still something to do with. One thing's calls refused do not stop the others'. No off calls, nothing kept from one run to the next. |
| `hold <label> near=<metres> loot=<ground\|bodies\|plants\|chests> [owned=<Getter>] [quest=<Getter>] <query> [<Class>,...] [if <Getter>] [unless <Getter>] <calls>` | A line of the Auto loot page ([the same in every kit](redengine3.md#the-auto-loot-page)) instead of a switch: its calls run for each item the player's choices let through of what each thing found (`$each`) holds, `{item}` and `{count}` the item. `near=` is the distance at first, `owned=` the getter true when taking is stealing, `quest=` the one true when a quest's item is in it (the thing then left whole unless the player asks for quest items). Needs the `give`, `group` and `remove` lines; an item's weight and quality are its own `Weight` and `Quality` stats. A `group` line may name one record (`group Items.x Money`): auto loot files it so, Add items does not list it. |
| `hold`, `choice +hold`: `each=<word>,<word>` | Their calls for each of these words, `{each}` in them standing for the word, what they keep (`$names`) apart: one line for the weapon of each hand, `each=WeaponRight,WeaponLeft` and `AttachmentSlots.{each}`. |
| `show <label> <calls>` | A value at the top of the Player page: the last call's result, a number, read once a second. |
| `title <calls>` | True (its last value not 0) while the game shows its title screen (`$h = inkMenuScenario.GetSystemRequestsHandler(); ?$h.IsPreGame()`), asked once a second. There, menu closed, Pausewand's logo shows in the screen's top right corner, and neither the menu nor the rows' shortcuts work. Nothing is given to the game (switches, choices, its speed) until it says the title screen is left. |
| `inmenu [+view] [from=<n>\|under=<n>] <calls>` | True (its last value not 0; with `from=`, that number or more: a scene's tier; with `under=`, less than it) while one of the game's menus shows over play, its time still running (a stash, an inventory: `$defs = GetAllBlackboardDefs(); $ui = $defs.get(UI_System); $bb = gameBlackboardSystem.Get($ui); $id = $ui.get(IsInMenu); ?$bb.GetBool($id)`) or a scene plays: the overlay is hidden then, as in the game's pauses. As many lines as there are such questions, each keeping its own values. The view of a `view=` hold goes back to the character's eyes too; `+view`: the view only, the overlay stays (a weapon in hand, a vehicle). |
| `speed <calls>` | The World page's Game speed: `{speed}` is the factor chosen, x0.25 to x4. With it comes *Pause while the menu is open*, a switch (off at first) stopping the game for as long as the menu is open. |
| `freecamera <calls>` | The World page's Free camera: its calls keep `$camera`, the character's camera component (`$camera = player.GetFPPCameraComponent()`); the module moves it by its local transform (`SetLocalTransform`) from the keyboard and mouse, the game getting neither, and puts it back when turned off. A load turns it off. |
| `facing <calls>` | Where the character faces: the last call's result, a Vector4 (`player.GetWorldForward()`); with `position`, what `fly` and `summoner character` start from. |
| `fly <calls>` | The World page's Fly, with `position` and `facing`: these calls move the character to `{x} {y} {z}`, keeping its orientation in the same tick (`$q = player.GetWorldOrientation(); $e = Quaternion.ToEulerAngles($q); ...Teleport(player, {x} {y} {z} 1, $e)`): a mouse turn is never undone. The module holds the character in the air and moves it where the player's keys take it (movement keys along where it faces, jump up, crouch down, sprint faster), about 60 times a second. The mouse stays the game's; the free camera and flying exclude each other. |
| `summoner <calls>` | The Summon page: the garage's vehicles (`gameVehicleSystem.GetPlayerVehicles`, named from TweakDB's vehicle records in the game's language), filed as cars and motorcycles; a tile runs these calls with the vehicle's record `{key}` (its TweakDBID in hex) and its `{type}` (Bike 0, Car 1), as the game's own call key does (`$q = player.GetQuickSlotsManager(); $q.SummonVehicle(true, {type}, {key}, false)`); `describe Summon` replaces the tiles' line. |
| `summoner character <calls>` | The Summon page's characters, with `position` and `facing`: TweakDB's named characters (`gamedataCharacter_Record`, named and filed by their affiliation in the game's language, one tile per name); these calls bring the record `{key}` (its TweakDBID in hex) to `{x} {y} {z}`, a few metres behind the character (the game brings no one where the camera looks), spread out when several are asked (a `WorldTransform` argument takes `{x} {y} {z}`: `RequestUnitSpawn({key}, {x} {y} {z})`); `describe "Summon a character"` replaces the tiles' line. |
| `summon <group> <label> <calls>` | A tile of its own on the Summon page, filed under `<group>`: these calls run when it is picked (a companion, a vehicle the garage does not hold); `describe <label>` gives its line. |
| `bindings <file>` | The free camera's keys: the player's own movement keys (forward, back, left, right, jump up, crouch down, sprint faster), read from the game's user settings file under `%LOCALAPPDATA%` each time the camera is turned on; without it, or when the file holds none, keys by position. |
| `give <calls>`, `group <item type> <group>` | Together, the Add items page: TweakDB's item records, named and described in the game's language, filed by their item type (`group Wea_AssaultRifle Weapons`; a type no line names is left out), one tile per name, the best quality, with the picture the game's inventory shows (the icon its icon resolver gives, cut from its atlas's texture in the game's archives: `archive\pc\content` and `ep1`). `give` gives `{count}` of the record `{key}` (its TweakDBID in hex). |
| `remove [quest=<tags>] [graded=<groups>] [value=<call>] [combat=<calls>] [full=<calls> [limit=<calls>]] <calls>` | With `give`, the Inventory page: what the character carries (`gameTransactionSystem.GetItemList`), `remove` taking `{count}` of the carried item `{item}` (its `gameItemID` in hex, in memory order). Its options are auto loot's: the tags of a quest's items, the groups the least quality holds for, the call saying what `$item` (its `gameItemData`) sells for, and calls true (not 0) in a fight, or while too much is carried (written without spaces); `limit`, the most weight without that. |
| `fov <calls>`, `setfov <calls>` | Together, the Pausewand page's Field of view, degrees added to the game's own view (as in the other kits): `fov`'s last call gives the view's degrees (a float), `setfov` sets them to `{degrees}`. |
| `position <calls>`, `teleport <calls>` | Together, the World page's saved positions: `position`'s last call gives where the character stands (a Vector4's x, y, z), `teleport` moves it to `{x} {y} {z}`. |
| `gold <call>` | The Player page's Gold to add: the call run with `{count}`, the amount typed. |
| `amount [world] <label> default=<amount> <calls>` | An amount typed on the Player page, or the World page, run with `{count}` at each Enter. |
| `base <name> +code <signature>`, `patch pausewand <label> <base>[+<hex>] <hex byte>...` | A place in the game's own code, found by its bytes, and a switch of the Pausewand page writing others there while on: [the game's first screens](manifest.md#the-games-first-screens). |
| `describe <row text> <line>` | An explanation under that row. |
| `section <title> <row text>...` | Those rows under a heading the player opens and closes, on the page they are on (several lines with the same title add to it; on a page in sections, the rows none names show under "Other"). The title is translated like a row's text. See [sections](manifest.md#sections). |
| `mark <label> icon=<icon> [+treasure] pins` | One switch of the Overlay page: the points of the `map pin` lines with `+done` not done yet, within the page's range, each by its kind's name. Needs `map pins`. |
| `mark <label> icon=<icon> [+hostile\|+neutral\|+friend] [+treasure] <query> [<Class>,...] [if <Getter>] [unless <Getter>]` | One switch of the Overlay page (markers over the game, an arrow at the screen's edge, a radar, a threat alert, a treasure detector, as in the other kits): what the game's targeting system finds within the page's range around the character, seen or not (`GetTargetParts` with a search query of the game's, a `TSQ_` function: `TSQ_EnemyNPC`, `TSQ_NPC`, `TSQ_ALL`; the last stops at about a hundred things, people dropped first: ask people by `TSQ_NPC`), maybe only the entities of those classes or their children (`gameLootContainerBase`), and not those whose Bool getter answers true (`unless IsEmpty`: a container emptied, `unless IsDead`; its `()` may be written); seen through the game's active camera. `+neutral` (yellow, its switch off at first: a town is full of them) and `+friend` (green): the others. `+hostile`: an enemy (red, the threat alert, its health bar: its Health stat pool, and a thinner one under it: its Poise, for one that has it); `+treasure`: a treasure (the detector). `if <Getter>` keeps only what answers true to it (a Bool function without arguments, `if IsBoss`). What two lines find is marked once, by the first of them. |
| `worldmap <label> from=<x>,<y> size=<metres> detail=<pixels a metre> levels=<count> tile=<pixels>` | The Map tab, below the Overlay's. This engine's games keep no picture of their map: their map screen draws a model of the city, read here from the archives and drawn from above, in the colours of its own materials (`src/red4/city_map.cpp`). The square of the world whose south-west corner is `from`, cut in tiles (1024 pixels at most), each level half as detailed as the one before and a whole number of tiles. The character is shown on it, and the fast travel points the player knows, named by the game; a place clicked twice is gone to by the teleport line, the route's stops are guided to by the overlay. |
| `map mesh <path> part=<terrain\|water\|edges\|roads\|rails> [at=<x>,<y>] [+turned]` | After it: a mesh of that model, in world metres; `+turned` half a turn round the world's origin, then moved by `at`, as the model's entity places it. |
| `map blocks <path> least=<x>,<y>,<z> most=<x>,<y>,<z> size=<metres>` | After it: a district's buildings, a texture of three squares side by side (16 bits a channel): each block's place between `least` and `most`, its turn (a quaternion), its sides as parts of `size`. |
| `map pins <file> journal=<file>[,<file>...]` | After it: the game's points of interest (a `.poimappins` file), each tied by its journal entry's hash to its type in the journals. What the journal says of each (known, done) is asked every 10 seconds while the map is shown. |
| `map pin <label> types=<variant>,... icon=<icon> [+done]` | After it: the points of these types (a `gamedataMappinVariant` without its `Variant`: `GangWatch`), as one kind of the map's filters. `+done`: they leave the map once done, and count in the kind's progress. Icons as the Unreal kit's `map pin`. |

Rows follow the grammar every engine shares: `<kind> [world] <label> [options] <call>`. A label with spaces is quoted.
Lines starting with `#` are comments; one starting with a space continues the line before.

## Calls

A call is `[<receiver>.]<Function>(<argument>, ...)`:

- **receiver**: none for a global function; `player` for the character; `weather` for the world's weather
  (`weather.Set(<state>, <blend seconds>, <priority>)`, `weather.Reset(<blend seconds>)`: the engine's own weather
  functions, from the address file); any other name is a game system's class (`gameTransactionSystem`), its instance
  asked of the game, or a class whose static function is called; a native function of a class that is no system
  (`inkMenuScenario.GetSystemRequestsHandler()`) runs on a stand-in (the time system), as Cyber Engine Tweaks runs its
  aliases on a dummy entity: for a native that ignores its object only.
- **`set`**: the kit's own `<object>.set(<property>, <value>)` writes one of the object's properties, its class's or a
  parent's, a script's private one too, named as the registry has it, without the decompiled scripts' m_ (`$travel.set(isFastTravelEnabledOnMap, true)`), when it holds a plain value:
  `true` or `false`, a number, a name, an enum's value; or a handle, strong or weak, copied with its reference counted
  (`$cmd.set(target, player)`).
- **`swap`**: the kit's own `<object>.swap($held, $other)` finds, in the object, the weak handle it holds on `$held` and
  makes it one on `$other`, the references counted; done already, it does nothing (a component that measures a distance
  to the camera made to measure it to the character's body).
- **`get`**: the kit's own `<object>.get(<property>)` reads one of its properties the same way, its value kept as a call's
  result (16 bytes at most: a handle, a number, a small struct): `$ft = $defs.get(FastTRavelSystem)`.
- **arguments**, read by their parameter's type: `true` or `false`, whole numbers, decimals, names and texts (quoted or
  not; quoted when they hold a comma), a TweakDB record's name (`Items.money`) for a `TweakDBID` or a stackable item's `gameItemID`, an enum's value by
  its name (`Health`) or its number, numbers separated by spaces for a struct of floats, its fields in order
  (`{x} {y} {z} 1` a `Vector4`, `0 0 0` an `EulerAngles`), `<Type>:<value>` for a `Variant` (`TweakDBID:FastTravelPoints.x`; a handle type the registry does not give, such as `whandle:gameObject:player`, once a call of the row taking one has run: `$role.SetFollowTarget(player)` before it), and a whole number for any other type. `player` gives the character's handle, `playerid` its entity id, `game` the game
  instance and `none` zeros (an id or a direction left empty), whatever the type. `new <Class>` makes an object of
  that class for the call (an event to queue: `$stash.QueueEvent(new OpenStash)`), given back after it; an entity id
  is its whole number. `$role = New(AIFollowerRole)` makes one kept for the row's next calls, which can set it up
  (`$role.SetFollowTarget(player)`) before handing it on.

A function that returns a Bool false refuses the row: a switch's calls that may find nothing to undo are best ones that
return nothing.

A row's calls run one after the other within one frame, and a call's result can be kept for the next ones:
`$w = gameTransactionSystem.GetItemInSlot(player, AttachmentSlots.WeaponRight)` keeps the weapon in hand, then
`$w.StartReload(0)` calls a function on it, or `F($w)` passes it. A call on a kept result that holds no object (no weapon
in hand) does nothing.

A switch's and a hold's kept results stay from one run to the next: `$m = ...` in the on calls is still there for the off
calls, holding the object alive until it is replaced or the switch is turned off. `$x ?= <call>` runs only while `$x`
holds nothing (kept once), and a call whose argument names nothing kept yet is not run. `?<call>` does not refuse the
row when it returns false (a removal that may find nothing to remove).

A call may carry a condition: `<call> if <getter call> <op> <number>` runs the call only when the getter's result (a
number, or a Bool as 1 or 0) compares so with the number (`<`, `<=`, `>`, `>=`, `==`, `!=`). A hold that tops something up
gives only what is missing that way, and the game shows nothing while it is full:
`hold "Infinite ammo" T.GiveItemByTDBID(player, Ammo.X, 999) if T.GetItemQuantity(player, Ammo.X) < 999`.

A call that cannot run is refused with its reason in the log: no such system or function, a wrong number of arguments,
a type not handled, or the game not running (its main menu, a load).
