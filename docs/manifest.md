# Unreal manifests

The generic module `unreal_values` supports an Unreal Engine 4.27 or 5 game **without writing code**. You describe
the game in a **manifest**, a text file of one line per fact: which value to hold, which effect to remove, which
function to call. Each line names classes, fields and functions **by their names in the game's reflection**, never by
address, so the module finds them again after each load and each launch, and a manifest usually survives the game's
updates.

New to Unreal reflection, owners or gameplay effects? [Concepts](concepts.md) explains them in a few minutes.

## How the module uses a manifest

```mermaid
flowchart TB
    pak[("Pausewand.pak<br/>modules/")] --> pick{"Which manifest?"}
    pick -->|"sealed packs *.pwpack first,<br/>then *.manifest"| match["The one whose exe line<br/>names the running game"]
    match --> menu["Builds the pages:<br/>Player, Inventory, World"]
    menu --> wait["Waits for the player's character"]
    wait --> resolve["Finds each line's objects<br/>and fields by name"]
    resolve --> run["Holds values, removes effects,<br/>runs calls while switches are on"]
    run -->|"a save is loaded:<br/>new character"| resolve
```

What the module found, and every line it could not use (with a sealed pack, the game's names as short codes), goes to `Pausewand.log`, next to `Pausewand.asi`: read it
after each try.

## Tutorial: a first manifest

Say your game keeps the player's health and stamina in a Gameplay Ability System attribute set, puts a cooldown
effect on skills, and has an experience component.

### 1. Name the game

```
# My Game, version 1.0
game My Game
exe MyGame-Win64-Shipping.exe
engine unreal5
processevent 76
```

`exe` must be the executable that actually runs (for most Unreal games, the one in `<Game>\Binaries\Win64\`).
`processevent` is the slot of `UObject::ProcessEvent` in the object virtual table: every line that calls a game
function needs it. It depends on the engine version and build (68 to 79 seen so far).

### 2. Hold a value

```
hold Health HeroAttributeSet Health gas MaxHealth
```

Read it as: "the switch **Infinite Health** holds the `Health` field of the `HeroAttributeSet` the character owns,
a GAS attribute, at the value of `MaxHealth`."

```mermaid
flowchart LR
    pawn["Player character"] -->|"owns"| set["HeroAttributeSet"]
    set --> h["Health"]
    set --> m["MaxHealth"]
    m -->|"copied while the switch is on"| h
```

### 3. Remove an effect

```
hold "No skill cooldown" +effect AbilitySystemComponent GE_SkillCooldown_C
```

While the switch is on, the cooldown effect is removed from the character's ability system as soon as it is applied.
The label is quoted, so it is the switch's whole text; a one-word label would make "Infinite <label>".

### 4. Show and call

```
show Level ExperienceComponent GetLevel
button "Gain a level" ExperienceComponent GrantLevel
```

The Player page now shows the character's level, and a button that calls the game's own `GrantLevel`.

### 5. Install and try

```powershell
pwfs add "<game folder>\Pausewand.pak" modules MyGame.manifest
```

`unreal_values.dll` must be in the same `modules/` folder. Start the game, load a save, open the menu: the Player page
has your rows. If one is missing, `Pausewand.log` says which line, and why (a class not found, a field misspelt).

### 6. Grow it

Add one line at a time, and keep a comment above each saying how you found it: when the game updates, you will know
what to look for again. The rest of this page lists every line.

## Conventions

- `#` starts a comment line. Words are separated by spaces. A line starting with a space or a tab continues the line
  before it.
- The `button`, `hold` and `mark` lines follow the grammar every engine's manifest shares (the same as in
  [CryEngine](cryengine.md) and [REDengine 3](redengine3.md) manifests): `<kind> [world] <label> [options] <the rest>`,
  an option being `name=value` or `+flag` after the label (`::` ends them, for a rest that would start like one).
- A **label** is one word, or a phrase in double quotes. A held value's or effect's one-word label makes the switch
  "Infinite <label>"; a quoted label is the switch's whole text. Lines with the same switch text share one switch.
- An **owner** is a class: the object of that class the player's character owns (its Outer is the character). Or a
  path of object fields from the character, ending with the class: `AvatarActor/VitalityAttributeSet`.
- A **class** in a command is the first live object of that class, or its default object when none lives (for static
  functions of a function library). Or a path from the character, as for an owner.
- **Arguments** are words in parameter order: numbers, `true` or `false`, `-` for zero, objects as `class:Name`,
  structures as `hex:<bytes>`, strings as `text:<ASCII>` (`text:quest_done`: for a function that only reads its
  string; one that assigns to it would free memory the game does not own; `%20` for a space); `{pawn}` is the character, `{Field/Field}` an object reached through the character's
  fields, `{object:Class}` the first live object of a class (a subsystem a static function wants), `{object:Class>Field/List[2]}` an object reached
  through its fields, the last one possibly a list's by its place (from 0), `{=Function.Field}`
  what another function of the same object gives (called without arguments; a field of its result, or ReturnValue).
  `{rows:<table path>:<field>}` calls the function once per row of that DataTable, given that field of the row (each
  creature of a codex, say); `{rows:<table path>}` gives the row's name; `@<start>` at the end keeps the rows whose
  name starts so (`{rows:<table path>:PageTag@Creature_}`: a glossary's creatures, not its places). Several of them, of one table, give each
  their field of the same row; a field that is an array, where the parameter takes one of its elements, calls the
  function once per element (a bell's map, its layer, then each of its masks; one such field per line).
  `{each:<Function>}` calls it once per element of the array that function of the object returns (the ids of the
  weapons carried), `{each:hostiles}` once per enemy the `hostiles` line's function lists (made friendly). The
  parameter must be of the values' type (the field's, the array's elements'), checked; the other arguments are the same each time. `unless
  <Function>` at the end skips the values that function of the object says true for (`IsFoeKnown`: a creature
  already met is not registered again). Parameters not given are zero.
- Blueprint names with spaces are written with underscores (`Put_Item_In_Backpack`). A field of a structure made in the
  editor carries a generated suffix (`Quantity_76_AD4B...`): name it by its start.

## Game

| Line | Meaning |
|---|---|
| `game <name>` | The game's name, shown in the menu. |
| `exe <file>` | The executable this manifest is for. |
| `engine unreal5` or `engine unreal4` | The engine. Unreal 4.27 reads like 5. |
| `processevent <slot>` | `UObject::ProcessEvent`'s index in the object virtual table. It varies with the engine version and build (68 to 79 seen); every line that calls a game function needs it. |
| `build <id> [version]` | The executable's build the manifest was made on: when the game changed since, the player is told. The version its publisher gives that build (`1.0000001`, from its patch notes), after it, is shown as the game's while that build runs: for a game whose executable and screens give no such version. |
| `theme <file>` | A [theme](themes.md) file in `modules/`. |
| `currency <word>` | The money's name, in the game's words (`groschen`, `dust`): the gold line's row becomes *Groschen to add* and its notices *Added 50 groschen*, *Removed 5 groschen*. These texts go in the game's translations file. Without it, *Gold to add*. |
| `translations <file>` | The game's own texts in the player's languages (its places, its items' kinds, its switches' names): a file in `modules/`, sealed in the pack with the manifest. See below. |
| `movekeys inputsettings [+byplace]` | The free camera and flying read the player's movement, jump, crouch and sprint keys from the input settings' mappings (Unreal 4's input) when the game has no Enhanced Input mappings; a letter is the key that types it, or with `+byplace` the key at its place on a QWERTY keyboard (try it on another layout: games differ). Without this line, such a game's keys are taken by position (WASD, ZQSD on AZERTY). |
| `movekeys typed` | A letter in the game's Enhanced Input mappings is the key that types it; without this line, the key at its place on a QWERTY keyboard (try it on another layout: games differ). |

### Generated lines in a file of their own

`include <file>`, in a manifest's source: the lines of that file (beside the manifest) in its place, for lines a tool
writes from the game's data (thousands of map places). The creator tools put them in before sealing, and `pwcheck`
reads them so; the menu itself never meets this line (it refuses it).

### The game's translations

The menu translates its own words (Add items, Enemies, Chests and containers). What only one game says (its
currency, its weapons' kinds, a switch named after its powers) goes in the game's translations file: each English
text alone on a line, as the manifest or the game's data says it, then its translations indented, a language code
first (`en fr de es it pl ru ja ko zh pt cs hu uk sr tr ar th vi zh-Hant`); `\n` for a line break, `#` starts a
comment. The menu's own translation of a text comes first; a translation whose `{}` places differ from its English
text's, or with a brace outside a `{}` pair, is left out (the log says so).

```
# MyGame.lang
Reveal the codex
  fr Révéler le codex
  de Kodex aufdecken
Bolts: {}
  fr Carreaux : {}
```

A menu older than SDK 1.4 does not know the `translations` line and refuses the manifest: a `requires` line with the
menu version that reads it tells the player to update instead.

## Values and effects

```
hold <label> [regen=<percent>,...] [+clear] [off=<number>] <owner> <field> <kind> <hold> [by <function> <arguments>]
hold <label> +effect <owner> <gameplay effect class>
hold <label> +grant <owner> <gameplay effect class>
```

Lines that make the same switch text share one switch: "Infinite Health" can hold the health of the human form and of
another form at once, and a quoted `"Super damage"` can group several values.

A **value** (a `hold` line without `+effect` or `+grant`) is held while its switch is on. `kind` is `float`, `int32`, `gas` (a Gameplay Ability System attribute:
base and current values both held) or `flag` (`flag =4`: only those bits of a 4-byte field set, the others left to the
game, and given back as they were). `hold` is a field of the owner to copy (`MaxHealth`), two fields multiplied
(`PointsPerStep*GaugeStepCount`: a max made of segments; `float` or `gas`), or `=` and a number (`=0`, for a
"damage taken" counter). With a max field, `regen=<percent>` makes it a regeneration instead (`float` or
`gas`): the field is raised toward its max by that percent of it each second, never past it, and left alone at 0 (a
death stays the game's). Several percents, rising, make the row a choice instead of a switch: Off, then each rate
("1% a second"), Off at first:

```
hold "Health regeneration" regen=0.5,1,2 MainStatSet Health gas MaxHealth
```

What the field held before is given back when a switch held at a number (`=`) goes off. With `+clear` it is not: for a
state of the character (bleeding, radiation), which would otherwise come back with the switch off.

```
hold "No bleeding" +clear StatusAttributeSet Bleeding gas =0
```

With `off=<number>` (a `float` held at a number), that number is written instead: for a field the game keeps in its
saves, which may hold the switch's own number since the last session. It is written too when such a save is loaded with
the switch off.

```
hold "Unlimited carry weight" off=-1 - +0x230>+0x74 float =100000
```

A `scale ... float ... times` on a field the game saves takes `+saved`, before the owner: the menu remembers the numbers it
wrote there, from one session to the next, so that one read back from a save is given back at ×1 and never multiplied
again. A number it did not write is the game's and is left alone.

```
scale "Experience multiplier" +saved LevelComponent_C GainFactor float 1 10 1 times
```

A field the game keeps out of reflection is given by its offset: `+0x1A4` on the owner, `MaxHealth+0x54` in a field, or
`+0x230>+0x5C`, the place 0x5C in what the owner's native pointer at 0x230 points to. The owner may be `-`, the
character itself; several pointers may be followed (`+0x230>+0x98>+0x40>+0x24`). Offsets move with the game's updates:
the `build` line tells the player.

```
hold Health - +0x230>+0x5C float +0x230>+0x60
```

With `exe` for the owner, the place is reached from the executable's base, a pointer followed at each step but the last:
for a number the game keeps in its own tables, the same for everybody. It is held at a number (or, a `float`, at a factor
chosen: a `scale` line), needs the manifest's `build` line, and is left out on another build. Lines of one switch are written in their order, in one pass: here the
steps the load is compared with before the limit whose change makes the game compare again.

```
hold "Unlimited carry weight" exe +0x1234560>+0x40>+0x10>+0x8 float =100000
hold "Unlimited carry weight" off=-1 - +0x230>+0x74 float =100000
```

Better, when the game has its own function that heals: `by <function> <arguments>` calls it on the owner once a
second, `{amount}` among its arguments replaced by the health due, rather than writing the field: the game caps it,
updates what shows it and runs its own events.

```
hold "Health regeneration" regen=0.5,1,2 AC_Gauge_C Stats[4] float Stats[44] by Add_Gauge_Val 4 {amount}
```

```
scale <label> <owner> <field> <kind> <lowest> <highest> <step> [offset | times | less] [slider]
scale <label> <owner> <field> <kind> <factors> [offset | times | less]
```

A **scale** is a value held at a factor chosen rather than a fixed one: a choice on the Player page, among the
switches, of the factors from `lowest` to `highest` by `step` (shown "×2"), at ×1 at first, and the field held at the
factor plus `offset` (`float` or `gas`). At ×1 nothing is held: the game keeps its own number, and gets back the one it
had when the choice leaves ×1. Lines with the same label share one choice: a damage factor over every kind of damage.
With `times`, the field is held at its own value (read when the choice leaves ×1) times the factor instead: a multiplier
the character's skills already raise keeps their bonus. A `float` the game itself sets to other values for a moment (a
plunge's gravity) takes `times own=<its normal value>`: only that value is replaced, the others are left to the game. Ending with `slider`, the row is a slider instead, any number
of the range at hand (finer steps, many of them). A damage amplification that is the factor less 1 takes `-1`. With `less`, the field is a reduction: what it lets through, 1 less its own value, is held at that times the factor (×0.25 damage taken: 0 becomes 0.75, an armor's 0.2 becomes 0.8), its highest factor 1 at most. The
lowest factor (the range's, or a list's smallest) plus the offset may not be below 0: with `-1`, the lowest is 1 at
least. In place of the range, a list of factors, comma-separated, the first 1 (`1,1.5,2,3,5`: steps that grow), gives the choice those
options; the lines of a label give the same list. A list is never a slider:

```
scale "Damage dealt" CommonStatSet Boost_Blunt gas 1 20 0.25 -1
scale "Damage taken" CommonStatSet IncomingScale_Blunt gas 0 5 0.25
scale "Fast run" MovementAttributeSet RunSpeed gas 1,1.25,1.5,2,2.5 times
```

An **effect** is a gameplay effect removed from the owner, an `AbilitySystemComponent`, as soon as it is applied,
through the game's own function: cooldowns, a movement cost, a debuff.

A **grant** is the other way round: a gameplay effect of the game's own (an immunity) applied to the owner while the
switch is on, again when the game took it away (a death, a load: looked at every 2 s, through the owner's
`GetGameplayEffectCount`; an owner without it gets it once, again only on a new owner), and removed when it goes off.
Only the menu's own copy is removed: one the game gave is left alone. The effect class may be given by its path (`/Game/.../GE_X.GE_X_C`): one the game never loads by
itself (a debug effect) is then loaded while the switch is on.

```
enemies <class> <health path> [tagged <path> <name>] [kill <function> <arguments>]
```

**Super damage**: a switch under which any other character that loses health dies, through the game's own death.

```
hostiles <path from a character> <class> <function> [arguments]
```

"Kill nearby enemies", beside super damage, kills the enemies within 40 m: the ones the game itself lists as the
player's enemies, through a function returning (or giving out) an array of objects, each character matched by the
object a path of fields leads to from it (its AI, say). `{range}` among the arguments is how far to look: 40 m here, the
Overlay page's range there. Without a hostiles line, `tagged` says who is an enemy: an array
of names a path from the enemies line's object leads to holds the name (the character's own list of whom it fights).
With neither, the button is not offered: it would kill no one, so that townsfolk and quest characters are never caught.

A game whose health no field holds has a library of its own functions tell it: the health path is then that function
and its words, `Class>Function({this},<word>...)`, `{this}` the character, and `kill` is followed by one or more such
calls, made in order (`enemies Creature GameplayLibrary>GetStat({this},7) kill GameplayLibrary>Die({this})`): such a
health cannot be set to 0. A `mark` line's `bar` and `posture` take the same.
Every character has an object of the enemies line's class (an attribute set, a stats component), and its health is a
path from it: a GAS attribute, a float, or a map's entry (`Stats[1]`). When one that is still alive loses health, its
health is set to zero, and the game runs its death as it would after a normal blow. A game that does not (a character
at 0 stays up) is given `kill`: the character's own function that makes it die, called with those arguments, such as
a hit the game takes as mortal; `{pawn}` names the player.

```
enemies NpcStats_C Stats[1] tagged FoeTags Player kill TakeHit - 100000 {pawn}
```

`only`, before `kill`, keeps the line to listing the characters and their health (the Overlay page's bars and enemies,
summons removed): no Super damage switch, no Kill nearby enemies button, for a game whose scripted fights stay stuck
when the menu forces a death. A game that answers, character by character, whether one is the player's enemy is asked
so: the hostiles line's function is called for each character (`{character}` in its arguments, the object its path
leads to, `-` for the character itself), and an enemy is one for whom it returns the value after `=`.

A game whose reckoning no reflection names, but whose code has one function for it, gives that function's address:

```
hostiles <+0x offsets> exe:0x<address> enemies=<most> [friends=<least>]
```

It is called for every character around at each look of the Overlay page, with what the offsets lead to from the player's
character, then from the other (8 bytes each), and answers a whole number: an enemy up to `enemies=`, a friend from
`friends=`. The `+hostile` marks take the enemies only, the `+neutral` and `+friend` ones their own side alone, the others whoever is no enemy, and each marker its color: red for an
enemy, yellow for the others, green for a friend. An address holds for one build of the game: the `build` line is needed, and
on another build the function is not called. No "Kill nearby enemies" comes of it.

```
hostiles +0x120>+0x40 exe:0x1234560 enemies=-500 friends=300
```

`once`, before `kill`, says the kill function is the game's own death rather than a hit, which takes seconds and
starts over at each call (a game's took 10 to 21 s): a summon removed is called again only every 25 s while it is
still there (a call made while it was still arriving was ignored), 75 s in all. Without it, a summon removed is hit
again each second while it lives, 5 s at most (a game took one hit of three in a frame). `once` needs `kill`, and
`only` (Super damage would hit a dying enemy again each 300 ms).

```
enemies HeroAttributeSet Health only once kill Die 0
hostiles - FactionLibrary GetRelation {pawn} {character} = 2
```

## Commands

```
show <label> <class> <function or field>
button [world] <label> <class> <function> [arguments]
unavailable "<label>" "<reason>" <class> <function or field>
```

`show` displays what a function without arguments returns, or a field (the level, the experience);
`<function>.<field>` displays a field of what the function gives back (`GetPlan.HoursLeft`). `button` makes a
button, on the World page with `world`; `then <function> [arguments]` after its arguments calls a function of the object the first
one returned. Button lines with the same label make one button, which calls them in order (the first that fails stops the others);
`button <label> wait <milliseconds>` among them (1 to 10000) runs the next ones that much later, for a game function
that finishes its work after it returns (a save gathered, then written to a slot). A field of named entries in the
function's place (`button world "Unlock travel" StoryManager 0xD8[NorthGuide,SouthGuide/32].0xC:i8 1`, the form of a
[choice's](#a-choice-of-values)) is no call: the number is written there, once and for good, when every entry is found. With `pick=time`, `pick=weather` or `pick=season` after its label, the button is one option of a choice row instead ("Time of day", "Weather", "Season", the options in the order of their lines): the option is done once the choice has stayed on it a moment or the menu closes, so going past options does none of them, and a choice the menu restores from the player's settings is not done. The weather's first option is always Natural weather, the game's own (what the button of that label does, else nothing: the game changes it back by itself); any other is given again after each load, travel and start of the game.

A game that draws another weather by itself while playing: `drawn=<class>.<field>[+<byte>]:<first>-<last>` on one of these buttons (`button world Rain pick=weather drawn=SkyManager.Today+1:0-6 SkyManager SetSky 5`) names the byte that tells the weather drawn, and the numbers that are one; when it is another than the option's (its last argument), the option is given again. A number out of these, a storm the story brings, is left alone.

`unavailable`
greys out a row of the menu while a game function or field is true, with the reason, and turns its switch off:
`unavailable "Free camera" "In combat" CombatComponent IsFighting`.

The class is the first live object of that class (its default object for a function library), or a path of object
fields from the character (`AvatarActor/ExperienceAttributeSet`), or a class then object fields from its object after
`>`: `button world Noon Sky_C>DayTimeline SetPlaybackPosition 1200 false true`, a function of the sky's timeline.

Both wait 10 s after a character appears (a save loaded): a game function called into a character still being set up
could crash the game. Until then, a `show` value not read yet reads "...".

On the Player page, what `show` lines read comes first, then the buttons, then the switches.

## Calling a function on many objects

```
each <label> <class> <function> [arguments] [/ arguments] [off=<function>] [near <metres> [ahead]] [if|unless <function> [arguments] [<number]]...
each ... [if=|unless=<Class>><Function>(<argument>,<argument>...)] [<number]
```

While the switch is on, the function is called once on every object of that class (that class exactly, or with a last
`+`, `Pickup_Base_C+`, every class deriving from it too, the closest named by a line of the label deciding), and on the
ones that appear later; lines of one label may name several classes (two kinds of bell), under one switch and one
walk; the first line of a class gives the condition for its objects (on one object, `Class>`, each line asks its own).
After `/`, the arguments of a call made when the switch goes off; `off=` names another function for it (one stops what
the other starts), given the same arguments without a `/`. After `if`, a function of the object, with its arguments,
that returns true for the objects to act on (false after `unless`); an object for which that changes is left, and
acted on again when it changes back (looked at every 2 s). So a flag the game clears is set again. The condition may
name a Bool field of the object instead of a function (a flag no function tells). After `near`, only the objects
within that many metres of the character, the others once it comes close: items picked up as the character walks by
(`ahead`: and in front of it, 60 degrees on each side, for a call that takes what the character faces). Several conditions,
one after the other, must all hold. A condition `<Class>><Function>` asks another object (as a line's own class with `>`), and a last word `<number` makes
it a count: the function returns a number, held while below that one (`0<120`: and above 0, so that only the kinds
carried are topped up). `{pawn}`, among any arguments, is the player's character; `{pawn>+0x230>+0x90>+0x44}`, the whole number kept out of
reflection there, each step but the last a pointer followed (the number of the item worn; -1 is none, and the call is not made);
`{this>+0x310>+0x8}`, the same from the object acted on, and `if|unless {this>+0x310>+0x41}&2`, whether that number has one of
those bits.

What no reflected function does may be done by the game's own code: `exe:0x<address>` for the function is the one at that
address of the executable, called on the game thread. Its arguments, in one word `with=<a>,<b>`, 8 at most: whole numbers, `true` or `false`, `{pawn}`,
the numbers above, `exe:0x<address>` the pointer kept there, `out` a place for an answer nobody reads; they are read right
before the call. Such an address holds for one build: the manifest needs its `build` line, and on another build the row is not
shown. Try the call with a probe of your own first: wrong arguments crash the game.

```
each "Auto loot" BP_Item_C exe:0x123450 with=exe:0xABCD10,out,{pawn>+0x230>+0x8},{this>+0x310>+0x40>+0x0},true near 5 unless {this>+0x310>+0x41}&2
```

With `loot=<ground|bodies|plants|chests>`, the lines go under the Auto loot page instead of a switch: what the player chose there is asked
before each call. `near` is the distance until they say otherwise. When the object is itself an item:

```
each "Auto loot" BP_Item_C+ PickUp {pawn} loot=ground item=RowName types=Weapons,Raw_food owned=Stolen? grades=Rarity:Common,Rare combat=InFight? near 5
each "Auto loot" BP_Coins_C+ PickUp {pawn} loot=ground type=Money near 5
```

- `item=`: its field naming it in the catalog (a table's row), which gives its type, and by the `detail` lines `Weight` and `"Base price"`
  the limits. `types=`: the types the page lists (`_` for a space); an item of another is always taken. Or `type=`: one for all the line's.
- `quest=always`, in place of both: the line's things are a quest's, taken only when the player asks for them, then whatever the limits.
- `owned=`: a bool of its own, true when taking it is a theft.
- `grades=`: the byte field of the item's definition telling its quality, and the names of its values from 1, the lowest first.
- `combat=`: from the character, a bool true during a fight, or a number or an array not empty then; `Class>field` for a class's object (a line of either kind).

When it holds items the engine describes (a chest, a body), a function of the character's is called for each row let through, the last
first; `Field>Function`, the field holding the character's inventory:

```
each "Auto loot" BP_Crate_C+ Pack>Move_Item {item} - 0 {bag} false loot=chests items=Inside/Slots item=Kind grades=Rarity:Common,Rare money=Sort:7 leave=Locked?,OnOpened at=Lid near 5
```

- `items=`: the object's field holding its inventory, then the list there; `{bag}` is that inventory, `{item}` the row (a structure). The
  function's answer, or its first bool given back, tells whether the item was taken.
- `item=`: the row's field with the item's class, which the catalog knows; one it leaves out is a quest's.
- `money=`: a byte field of the item's definition and its value for coins, which no limit holds back.
- `quest=<field>:<value>`: the same for a quest's items (an `item=` line may say it too, its field then holding the item's definition).
- `leave=`: bools, numbers and lists of the object: one true, not 0, or holding something, and it is left alone (a lock, what its opening
  sets off).
- `owned=`, `combat=`: as above; `full=` a bool of the character's, true while they carry too much.
- `load=`, `limit=`: with `full=`, the weight the character carries and the most without that: numbers of theirs (`Pack/Held`), what a function
  without arguments of an object of theirs returns (`Pack/Get_Weight()`), or read
  natively (`{pawn>+0x230>+0x1A8}`, or `{exe>+0xABCD40>+0x18}` from the executable's base, both floats).
- `count=`: how many a row stands for, a number of its own (without a bag, a number of the object's); below the most of each item, a
  stack is taken whole.
- `at=`: the object that lies there when the things are kept apart from it (a body); without one there, nothing is taken.

The list may be the answer of a function of the inventory's, and the function a class's (a subsystem's); `with=` then keeps its
arguments in one word:

```
each "Auto loot" BP_Cask_C+ Stores>Move with=1,{bag},{pawn/Pack},{item>Find},{item/Count} loot=chests items=Inside/Listed() open=Draw,2 item=Kind near 5 if Hook/Enabled
```

- `open=`: a function of the inventory's called first with its arguments, for a game that draws what a chest holds as it is opened.
- `{item>Find}`: what that function of the inventory's answers for the item (the number the game knows it by); `{item/Count}`: a number of
  its row; `{pawn/Pack}`: an object of the character's.
- `if Hook/Enabled`: a function, or a bool, of the object that field holds.

When it holds items the game keeps natively, the call is made for each one let through, `{item}` its number:

```
each "Auto loot" BP_Hunter_C exe:0x123450 with=exe:0xABCD10,out,{pawn>+0x230>+0x8},{item},true loot=bodies items={this>+0x310>+0x90}/24 entries=0xABCD20&0xFFFFFF[1024/96].0x8 id=+0x28@0xABCD30/32 needs=+0x30&4 quest=+0x31&8 full={pawn>+0x230>+0x1A4} near 5 unless IsAlive
```

- `items=`: the bag's list (its pointer, its count) and the bytes from one number to the next.
- `entries=`: the game's table of items in the executable, the bits of a number that are its place, how many entries a block holds and the
  bytes of each, and where the first one is in it (a block's first field is the next one's address).
- `id=`: in an entry, the number of the item's id in the game's table of texts (as a `mark` line's title). The listed catalog gives its
  type, and its `detail` lines `Weight` and `"Base price"` the limits; an id it does not list is Miscellaneous.
- `needs=`, `quest=`: bits of an entry, only an item with one of the first; one with one of the second is a quest's.
- `full=`: a number kept there (not -1) while the character carries too much; `load=`, `limit=` as above.
- `count=`: in an entry, how many it stands for.

So a stock is kept topped up, one added every 2 s while fewer are carried:

```
each "Infinite medkits" Console> AddItem text:Medkit 1 if ItemLibrary>CountOf {pawn} text:Medkit <10
```

```
each "Travel from anywhere" Quests_C SetFlag text:map_open true unless HasFlag text:map_open
each "Auto loot" BP_Debris_C Pickup near 5 unless bGone
each "Auto loot" BP_Herb_C+ KeyLibrary>Interact {pawn} near 3 ahead if bStanding unless=KeyLibrary>IsFighting({pawn})
```

The function may be another class's, `<Class>><Function>` (the last line: the game's own interact key, pressed
while a herb still standing is near, in front of the character, and no fight goes on).

A class with `>`, as a button line's (`Sky_C>DayTimeline`), names one object instead of every object of a class: the
call is made on it while the switch is on (on the new one after a load), the call after `/` when it goes off. With
nothing after the `>` it is the object of that class itself, the default one for a library of static functions; the
call is made again every 2 s, which keeps a stock full when the function refuses what is too much:

```
each "Infinite potions" InventoryLibrary> AddItem name:Potion 99
```

With `amounts=<the game's own>,<another>...` among its arguments, the line is a choice of those instead of a switch,
`{amount}` standing for the one chosen: the game's own function given 0, 100 or 200, and the first again when the choice
comes back to it (no `/` then). The options read `+100`, or `×1.5` when the first amount is 1 (a
multiplier; the lines of one label then give the same amounts):

```
each "Camera distance" HeroCameraComponent AddDistance name:Distance {amount} 0.5 amounts=0,100,200,300
```

A function that only adds to a number the game counts in units (10000 for ×1) takes `{add*<unit>}`: what the factor chosen
adds, less what the line added before, so the number comes back exact at ×1 and nothing builds up in saves. A negative
unit lessens it (damage taken as a resistance); without `amounts=`, a switch adds the unit and takes it back. Such a line
names one object (`StatLibrary>`), not every one of a class.

```
each "Maximum health" StatLibrary> AddStat {pawn} 12 {add*10000} amounts=1,1.5,2
```

Another way to name one object, a field of it:

```
each "Freeze time" Sky_C>DayTimeline SetPlayRate 0 / 0.5
```

```
tag <label> <class> <gameplay tag>[,<gameplay tag>...]
```

A switch that gives every object of that class (the character's own class: the player) the game's gameplay tags as
loose tags while it is on, through the ability system's `AddLooseGameplayTags`, again for the new character after a
load, and takes them off (`RemoveLooseGameplayTags`) when it goes off: a debug state the game reads, such as
`tag "Always perfect parry" BP_Hero_C BodyState.Debug.Guard.AlwaysGood`. A tag the game does not know is
said in the log.

## Describing a row

```
describe <switch or button text> <its line>
```

The line shown under a switch or a button, by the text the player reads in English: a quoted label as written,
"Infinite Health" for `hold Health ...`, a button's label. Without one, the row keeps its default line. The menu
translates the line into the player's language when its translations have it.

```
describe "Unlimited item use" "Items used are not consumed."
```

## Ordering the Player page

```
order <row text> [row text...]
```

The Player page shows the character's values first, then the buttons and typed amounts, then the switches. Within
each, the rows named by order lines come first, in the order the lines name them (one line or several, read one after
the other), the others after in the order they came. Rows are named by the text the player reads in English, as for
describe lines.

```
order "Gain a level" "Gold to add"
order "Infinite Health" Invincible "Damage ×5"
```

```
set world "Travel from anywhere" AtlasWidget QuickTravelOn true
```

A row whose lines say `world` right after their kind shows on the World page instead (`set`, `each`, `choice`,
`scale`, `show`, `block`, `answer`, `tag`, `literal`, `stop`, `weights`, `tablescale`, `hold` with a quoted label, and `button world`): the values
shown at its top, the others after its buttons
(positions, the map's marker) and before its switches, in the order the order lines give them. For what concerns the world rather than the character, such as
revealing the map.

## Sections

```
section <title> <row text> [row text...]
```

A long page in sections: the rows a section line names show under a heading with its title, which the player opens and
closes (Enter or a click on it, Right opens, Left closes; Left on a row closes its section, but on a slider or a choice,
which Left steps back). The heading says how many rows it holds and how many of its switches are on. A section belongs
to the page its rows are on: the Player page, or the World page for rows whose lines say `world`. Its rows show by kind,
values first, then sliders and choices, then buttons, amounts and pages, then switches, in the order its lines name
them within a kind; several lines with the same title add to it. On a page in sections, the rows no section
names show in a last one, "Other"; a page that no section line names a row of shows no headings, as before. Rows are
named by the text the player reads in English, as for order lines; the title is a game text too, translated in the
game's translations file. Which sections are closed is kept per game; every section is open the first time, and the
Pausewand page offers "One section open at a time". A section line without a title or without a row, or whose title
holds ` | ` (kept between the closed sections' titles), is refused (a `section` line alone, with nothing after it, is
the inventory's: see below).

```
section Character Level Experience "Gain a level"
section Survival "Infinite Health" "No fall damage"
section Combat "Damage dealt" "Kill nearby enemies"
```

## Setting a field everywhere

```
set <label> <class> <field> <true, false or a number>
```

The label and the field are quoted when they have spaces (a blueprint's `"Perfect Window Frames"`). The
field may be inside a structure the object holds, its names joined by dots (`Config.RunScale`). The
class may name one object of it, after a colon (`MovementProfile:PlayerRunProfile`): only that object is set, so that
a definition shared with other characters is left alone; one line per object. The name may be a list of patterns,
comma-separated, `*` standing for any run of characters but `_` and `**` for any run (`AnimMontage:Hero_*_A**,Hero_*_Dash**`:
the hero's blows, whatever the weapon).

While the switch is on, the field of every live object of that class (or deriving from it) holds the value, the
objects loaded later too; when it goes off, each object gets back the value it had. The field is a bool (one of a bit
field changes its own bit only), an int, a float, a double, a byte or an enum (by its number), or an object or class reference:
`none` takes it away (an effect a configuration names, for instance). It suits flags kept on definitions, such as
whether an item is used up:

```
set "Unlimited item use" ThingDataAsset ConsumedOnUse false
```

The field may also lead through containers: `Name[]` for each element of an array, `Name{}` for each value of a map,
the last name the field itself in each of them. After the value (after `times` on a choice's line, see below),
`where <field>=<name>[,<name>...]` keeps to the elements whose field of that name, beside the last one, is an object of
one of those names, or holds such a name or gameplay tag; `where key=...` keeps to a map's values whose key is. A
store's money held in its stock, among its items:

```
choice "Rich merchants" factors=1,2,5 StoreAsset Sets[].Groups[].Items[].MostHeld where Item=ITM_Coin
set "Fewer shouts" ReactionsConfig Overrides{}.Limit 0 where key=VoiceSet.Danger.Base
```

New objects of the class are looked for every 15 s (definitions load rarely); with `watch` after the value, every
second, for objects the game makes again and again, such as a menu's widgets at each opening:

```
set "Travel from anywhere" MapScreen TravelEnabled true watch
```

## A choice of values

```
choice <label> <option> <class> <field> <number>
choice <label> factors=<factors> <class> <field> [where ...]
choice <label> factors=<factors> exe <table>[/<entry size>].<pointer>><place>:half
```

The lines with the same label make one choice row, its options in the order the lines give them. The first option is
the game's own: while it is chosen nothing is set, and every field gets back the value it had. Another option sets its
lines as `set` lines do (every object of the class, those loaded later too), and its fields go back to the game's when
the row leaves it. An option may set several fields: one the game reads, and the copies it made of it at start.

A field the game keeps out of reflection is given by its offset and size, `0x1E8:i64` (`i8`, `i32` or `i64`): it is
written only while it holds one of the numbers the label's lines give it (the game's own option lists its values), so
that after a game update that moved it, it is left alone and the log says so. The class's default object is left
alone: it holds none of what the game copies at start. In a table kept out of reflection, the entry is named:
`0xD8[Backpack/32].0xC:i32` is the field at `0xC` of the entry `Backpack` of the table at `0xD8` (its data pointer, then its
count), whose entries are 32 bytes each and start with their name (an FName); several names, `[Backpack,Pouch/32]`, take
each of these entries.

```
choice "Segments per phase" 8 TimeSettings SegmentsPer12H 8
choice "Segments per phase" 8 TimeSystem 0x1E8:i64 5400000
choice "Segments per phase" 12 TimeSettings SegmentsPer12H 12
choice "Segments per phase" 12 TimeSystem 0x1E8:i64 3600000
choice "Main quest deadline" "Game's own" TaskSettings HoursToWait 31
choice "Main quest deadline" 60 TaskSettings HoursToWait 60
```

With `factors=`, the line is a choice of factors instead, comma-separated, the first 1 (`1,1.25,1.5,2,3`, shown
×1, ×1.25...). As in every row of factors, those listed are the steps of Left and Right, and the player types any
other number between the least and the most of them: choose these two as its bounds. ×1 is the game's own, and another factor gives the field (an int, a float or a double, by name) of
every object of the class (its default object left alone: objects made from it later would be multiplied twice) its
own value times it, rounded for an int; each object gets its own value back at ×1. For objects that read the field
once, as they are made (an effect's duration), name the default objects instead (`Effect_C:Default__**`: those of the
class and of the classes deriving from it): what is made from them copies the product. Every line of the label is of
this form, with the same factors: one line per object or field the choice multiplies.

```
choice "Fast run" factors=1,1.25,1.5,2,3 MovementProfile:DA_Run_Profile WalkConfig.BaseSpeedScale
choice "Easy parry" factors=1,1.5,2,3,5 CombatConfig "Perfect Window Frames"
choice "Effects last longer" factors=1,2,3,5 Effect_C:Default__** Duration
```

A factor may be 0 (`1,0.5,0.1,0`: down to nothing). On a field through containers (`[]`, `{}`), only where the game never
rebuilds them, such as a curve's keys: in one rebuilt, an element holding 0 would pass for one of ours.

A factor the game keeps in a table of its executable (its difficulties' prices, say) is reached with `exe` for the class:
`0x1234560[/24].0x8>0x80:half` is, in the table at `0x1234560` from the executable's base (its data pointer, then its
count), whose entries are 24 bytes each, the half float (2 bytes) at `0x80` in what each entry's pointer at `0x8` leads
to. Every entry is multiplied (with `[35,84-149/24]`, these only, counted from 0), and gets its own value back at ×1.
Such an address holds for one build: the manifest needs its `build` line, and on another build the row is not shown;
nothing is written either where the values are no factors (0 to 100,000).

```
choice "Shop prices" factors=1,0.5,0.1,0 exe 0x1234560[/24].0x8>0x80:half
```

`:i32` is an int instead, `:float` a float, and `:1/float` a float the game divides by, so that the factor multiplies what
comes of it: a kick that is a distance's inverse is halved by doubling that distance. More pointers may follow the entry's
own: `0x1234560[/24].0x8>0xC0>0x4:float`. Lists may lead to the number, past the pointer: in `0x1234560[/24].0x8>0x18[0x4=1,5/96].0x8[/48].0x0:i32`,
the list (its data pointer, then its count) at `0x18`, the elements of 96 bytes whose int at `0x4` is 1 or 5 (`[/96]`: every
one), the list at `0x8` in each, and the int its elements of 48 bytes start with.

What the game drew once from a value (a HUD's bar of segments, a quest's days left) stays as drawn: a refresh line
names a function, without arguments, that the menu calls on every live object of a class (that class exactly) each
time the label's row changes option, once its fields are set.

```
refresh <label> <class> <function>
refresh "Segments per phase" HudTimer "Setup Segment Display"
```

## Weighing chances

```
weights <label> <owner> <path> tilt <lowest> <highest> <step>
weights <label> <owner> <path> unlock <key>=<chance>...
```

Chances kept in maps of ranked keys, such as a loot table's rarities (Common to Unique), are reweighed while the line is
on, and the game's own given back when it goes off. The owner is a class (its first live object) or a path from the
character, as for a command. The path leads from it to the maps: its fields joined by dots, `{}` after a map's name for
each of its values, `[]` after an array's for each of its elements, the last a map of byte or int keys (an enum) to
floats, a row; its keys are ranked from the lowest, 0.

A **tilt** line is a choice of factors, as a scale's, at ×1 at first (the game's own): each chance a row allows is
weighed by the factor to the power of its rank, the row's total kept. An **unlock** line is a switch: a key a row leaves
at 0 (kept for higher levels) gets its chance, a share of the row's total, the others sharing what is left; together at most 95 % of the row. Lines of
one owner and path work together, on the game's own values as first read:

```
weights "Rarer loot" DropTiersDataAsset Pools{}.ZoneTierPools{}.TierSettings[].TierChances tilt 1 3 0.25
weights "Locked rarities unlocked" DropTiersDataAsset Pools{}.ZoneTierPools{}.TierSettings[].TierChances unlock 4=0.13 5=0.07 6=0.04
```

## Scaling a field of a table

```
tablescale <label> <table path> <field> <lowest> <highest> <step>
```

A choice of factors, as a scale's, at ×1 at first (the game's own), multiplying an int or float field of every row of a
DataTable, loaded by its path: each row's own value, read the first time, times the factor (an int rounded), given back
at ×1. Lines of one label share one choice, and give the same range; a table's field is named by one line at most:

```
tablescale "Experience multiplier" /Game/Combat/DT_FightPrizes.DT_FightPrizes XP 1 10 0.5
tablescale "Experience multiplier" /Game/Quests/DT_QuestRewards.DT_QuestRewards Normal 1 10 0.5
```

## The field of view of a camera mode

```
fov <class> <float field>
```

The Pausewand page's field of view adds its degrees to the view the camera manager gives, every frame. A camera that
moves each frame towards its target from the view of the frame before takes those degrees in again, and its view goes
back and forth. For such a game, name the float field where each camera mode keeps its own view: the degrees are added
to it on every object of the class (the objects loaded later too), and nothing is added to the view given. Back to +0,
each object gets its own value back. The field may be inside a structure, and the class may name one object after a
colon, as a set line's (`CameraComponent:FollowCamera`: the cameras of that name only, such as the player's, not every
camera of the game nor the template `FollowCamera_GEN_VARIABLE`; another character built with the same camera gets the
degrees too). A value the game writes there itself (its own zoom, its settings) becomes the
field's own: the degrees go on top of it.

```
fov CameraModeAsset Settings.ViewSettings.ViewAngle
```

A camera mode may copy its reflected view into a float of its own when it starts, and use only that: the field is then
given by its hex offset in the object, a multiple of 4 (an offset changes with the game's updates; record the build).
The class's default object is never changed, so that a mode made later starts from the game's value; new objects are
looked for every second. An offset past the end of an object's class, or holding no value between 5 and 170 degrees (a
game update moved the field), is left alone and said once in the log; so is a walk that finds no object at all.

```
fov ThirdPersonCameraMode 0x9D4
```

Needs Pausewand 0.2.2 (`requires 0.2.2`).

## First person in a game seen from behind

```
hold pausewand <label> view=<slot> [+projection] eyes=<bone>,<cm ahead>,<cm up> [+headless] [hide=<part>,...] [facing=<part>,<function>,<arguments>,<function>] [with=<bool>,!<bool>,...] [unless=<bool>,...]
```

A choice on the Pausewand page between third person, the game's own and the first shown, and first person: the world drawn from
the character's eyes. Once in a manifest. The engine asks the local player for the point
of view just before each picture (`ULocalPlayer::GetViewPoint`, a virtual function): `view` is its slot in the vtable, 400 at
most, to read in the executable (it changes with the engine's version). In a build where the picture's own function
(`ULocalPlayer::GetProjectionData`) holds a copy of that one instead of calling it, changing the first moves nothing: `view`
is then the slot of the second, with `+projection`. Only the place drawn from is changed: the camera,
the aim and the rest of the game still work from behind the character, and the overlay follows the view drawn.

`eyes` names the bone of the character's `Mesh` to look from, then how far ahead along the look and how far up, 50 cm at most
each way. The bone's own swing is softened. The view is the game's again whenever it looks at something else than the
character (a dialogue, a cutscene, a free camera).

`hide` names components of the character (a head of its own, a helmet), hidden from the player's view with everything hung
on them, their shadow kept; shown again in third person.

`+headless` is for a body of one piece, whose head is no component of its own: the bone `eyes` names is hidden, with
everything that follows it (the head, its hair, a helmet), its shadow too; shown again in third person.

`facing` is for a character who turns to where they walk rather than to where the player looks: a part of theirs (a path
from the character, or `pawn`, the character), the function called on it as the view goes to the eyes with its arguments,
and the one called with what the first answered (0 when it answers nothing) as the view goes back.

`with` does the same through fields: bools, paths from the character, held true (false after a `!`) while the view is at
the eyes, and given their own value back after. The engine's `with=bUseControllerRotationYaw` turns many characters with
the look. One whose animation then keeps the feet where they were (a root offset) needs that turned off too, in its
animation instance: `Mesh/LinkedInstances[0]/<bool>`.

`unless` is for a game that films a dialogue while still looking at the character: the fields, paths from the character, that are
true meanwhile, or functions of the character without arguments that answer so (`IsTalking()`). The view is the game's while
one of them is.

```
hold pausewand "View" view=60 eyes=head,12,8 hide="Long Hair,Helmet" facing=Movement,PushTurn,2,1,PopTurn
```

## Third person in a game seen from the eyes

```
hold pausewand <label> view=<slot> [+projection] behind=<cm back>,<cm right>,<cm up> [shades=<collection>.<name>:<number>,...] [wears="<mesh>[:<body>|<body>...],..."] [bends=<most degrees>,<the eyes' bone>,<back bone>|...,<head bone>,<carried bone>|...] [shrinks=<widget class>:<scale>,...] [with=<bool>,!<bool>,...] [unless=<bool or Function()>,...]
```

The same choice the other way round, first person the game's own: the world drawn from behind the character. `behind` says how
far behind their eyes along the look, to the right and up, 1000 cm at most each way. The view comes closer when a wall stands
there (a sphere traced on what stops the engine's cameras), and back to the eyes when less than 60 cm is left. `view`, `with`
and `unless` are as above; `unless` is where aiming down the sights goes (`IsSighting()`).

The body such a game gives its player is made to be seen from their eyes only. `shades` sets numbers of a material parameter
collection (its name, then the number's) while the view is outside, and gives the game's own back after: many games draw the
arms and the weapon with a field of view of their own, by a distortion these numbers hold. `wears` puts meshes on the body
meanwhile, following its moves (the same skeleton): the head it has not got. A mesh is its path in the game's files
(`/Game/Hats/Cap`), for the meshes of the body named after it, or for any. One may be written on each line.

`bends` makes the body bend by a few degrees only meanwhile. Made to carry the camera, it has the top of its back turned about
the eyes by all the look goes up or down: seen from a side, folded in two. The bones about to be drawn are posed again: the
whole back bends, by no more than those degrees, the head turns half of the rest, and what is carried keeps the look, moved
along with the shoulders. Name the bone the camera is on, those of the back from the lowest (the game turns the last), the
head, then each arm and the bone of what they hold when it is not under them. Nothing of the game's look, aim or camera is
changed.

`shrinks` draws widgets of the game's smaller meanwhile, each by its class and its scale, 1 at most: a crosshair made for a
view without a character in the way.

```
hold pausewand "View" view=60 behind=380,40,-20 shades=Arms.Bend:0 wears="/Game/Hats/Cap:Coat_A|Coat_B,
  /Game/Hats/Mask" bends=20,lens,low|middle|high,skull,arm_l|arm_r|held shrinks=Reticle_C:0.5 unless=IsSighting(),IsTalking()
```

## Changing a constant a blueprint passes

```
literal <label> <blueprint class>[.<function>] <Class.Function> <parameter> <true, false, a number or factors=<factors>> [with <text>]
literal <label> <blueprint class>[.<function>] let <variable> <true, false, a number or factors=<factors>>
literal <label> <blueprint class>[.<function>] let <variable> none with <name>
```

While the switch is on, every call to that function in the blueprint class's functions passes the given bool for that
parameter, instead of the constant written there; when it goes off, each call gets its own back. For a game function
that already knows how to do what the switch wants, when a screen always asks it otherwise: a crafting screen that
passes `false` for "free". Only a constant is changed (not a variable), and only where what follows it in the call
is read with certainty; the log names each call changed, and each one where it found no constant. The class is looked
for every 5 s until it is loaded: a screen's blueprint may load the first time the screen opens.

```
literal "Free crafting" CraftingScreen_C WorkshopSystem.MakeItem bFree true
```

The value may be a number instead, for a float or an int constant: a timer's time, a quantity. A function called from
many places (the
engine's `K2_SetTimer`) is narrowed by `with <text>`: only the calls that also pass that text as a constant (the timer's
function name) are changed:

```
literal "Easy parry" CombatModule_C KismetSystemLibrary.K2_SetTimer Time 0.3 with ParryWindowOff
```

The blueprint class may name one of its functions, whose calls alone are changed: do so when the blueprint also calls
another class's function of the same name, as a call made by name does not say whose it is. With `let`, the constants
changed are those a function gives a variable (`Factor`: `Factor_1` and the others too; a difficulty's factors, one of which it
picks). In a function's, a parameter's or a variable's name, `_` stands for a space too. With `factors=`, the row is a
choice of factors (the first 1, 0 allowed), each constant its own times the one chosen:

```
literal "Infinite potions" Belt_C.UsePotion Inventory_C.RemoveItem Quantity 0
literal "Damage taken" CombatModule_C.TakeDamage let Factor factors=1,0.5,0.25,0
```

`none with <name>` takes a name away: where the function gives the variable that name, it is given none, so that a tag it
looks for in a list is never found. A character who looks for the hero's tag among its enemies no longer sees one:

```
literal "Make friendly" CombatModule_C.SeeSomeone let Tag none with Hero
each "Make friendly" CombatModule_C ForgetEnemy {pawn}
```

`literal`, `each`, `set`, `block` and `stop` lines of one label share one switch, as here: the name for those met from
now on, the call for those already fighting.

The functions a blueprint calls and the constants it passes: `ue bp` and `ue bpat`, in the discovery module.

## Marking what is around the player

```
mark <label> [icon=<name>] [+hostile|+neutral|+friend] [+treasure] [+map] [+held] <class> [state <path> <min>-<max>|<names>]... [named <path> <name>]...
     [tagged <path> <name>]... [own <path>]... [value <path>] [title <path>] [rarity <path>] [lowest <value>] [quest <value>]
     [highest <value>] [stolen <path>] [locked <path>] [bar <path> <max path> [posture <path> <max path>]]
```

The Overlay page (a page of its own, menu closed, SDK 1.2) marks the live objects of the class within its range that
pass every condition, one switch per label: a circle where the camera sees them, with their distance; an arrow at the
screen's edge for the closest one out of view. The class may be a component's: its actor gives the place. Several
classes separated by `|` make one line (`ShopPin|SmithPin`: every kind of merchant under one switch).

- `state`: a byte reached by a path of fields from the object, and the values it must have (an interaction available,
  not used up; a rarity). When the path ends on an array, its number of elements is tested instead: a container is
  marked only while it still holds something (`state Inventory/Items 1-255`), so a looted one drops off the map.
  Or the names (`*` any run of characters but `_`, `**` any run, a comma between several) of the object the path leads to until it is
  used up: a chest whose pose alone tells it is shut (`state Lid/Anim/Pose Crate_*_shut`).
- `named`: the object such a path leads to, by name (a chest's loot table), or of that class, or one of several separated by
  `|`: a spawner by whom it made (`named MadeActor Smith_C|Tailor_C`).
- `tagged`: the name (a gameplay tag) or the array of names such a path leads to is or holds that name, or one of several
  separated by `|`: a character's own list of whom it fights (`tagged Stats/FoeTags Player`), its rank
  (`tagged Sheet/Rank Rank.Chief|Rank.Lord`).
- `own`: the field such a path leads to (an object, a name, a text) has a value of its own, not its class's default: the
  name only a boss is given (`own ChiefName`). `own title`, with a title by its key: the game has that text (a table that
  names its bosses only). A line of bosses goes before the enemies', on the same class: a thing is
  marked by the first line it passes (a `+hostile` line switched off leaves it to the next ones).
- `value`: a number reached the same way (an item's price), for the page's minimum value.
- `+treasure`: the page's treasure detector beeps for these, faster and higher as the player nears the closest one.
- `+map`: the Map tab shows these as places of their own kind (the line's label and icon), each met in the world
  remembered with its place and title, and whether it is used up (its `state` conditions no longer hold: a chest
  opened, an item picked up), counted in the kind's progress. A line without `state` nor `+held` marks what stays: remembered
  once met, never used up, no progress. An actor made while playing has another name each session, and is not remembered:
  mark what made it.
- `title`: the item definition a path leads to; its title in the inventory's catalog names the point (with its value,
  when the line has one), for the near points and the closest of each line.
- `loot <path> <table>` with one or more `lootitem <path>`: when `title` names nothing, what the object holds names it:
  the name (FName) at that path is a row of that DataTable (its object path, `/Game/...DT_Loot.DT_Loot`); each
  `lootitem` path walks the row field by field (an array's first element at each step) to an item's name, looked up
  in the catalog: the first found titles the point (a chest by its first item).
  `lootmoney <path> <name>`: a row holding no item but money at that path (an array not empty) titles it with that
  name, a game text its `.lang` translates (`lootmoney RowParts/DropDusts Dust`).
- `rarity`: a byte whose value colors the point, from junk (0) through common, superior, master, epic, unique, mythic.
  `lowest` gives junk's value when the game's scale starts higher (a "None" before it): `lowest 1` colors 1 as junk.
  `quest` gives the value of quest items, drawn in their own color (yellow) rather than as the top rarity.
  `highest` gives the scale's top: a higher value (a kind of item, not a rarity) colors nothing.
- `title` may lead to a name (FName) instead of an object: the catalog's item of that id (a pickup naming its table
  row). A `value`, `rarity` or `state` path starting with `@` is then read on that item (its class's defaults).
- `title +0x2B8>+0x0>+0x20@0x1234560/32`: for a game whose items are out of reflection, the item's number found from the
  object, each step but the last a pointer followed; it is an entry of the game's own table of texts, whose data pointer
  and count are at that address of the executable, each entry (32 bytes here) starting with its text's pointer and count:
  the catalog's item of that id. It needs a `build` line: on another build of the game the points keep their label only.
  `named` takes such a path too, with one or more names (`named +0x2B8>+0x20@0x1234560/32 Ann|Bob`): the characters whose
  own id is one of these; on another build the whole line is left out.
- `title Config.PlaceId@ST_Game:place_{}_name`: the text of that localization key in that namespace, in the game's language,
  `{}` standing for the whole number at the path before the `@` (a place to rest named as the game names it).
- `+held`, with a title of the game's own table: marked only while that number is there: a chest emptied leaves the overlay. With `loot`: marked
  only when a `lootitem` path names something (unless its title is such a number), for a line of its own before the general one (what holds a weapon:
  `+held Chest_C|Pickup_C state bTaken|bOpened 0-0 loot Row /Game/DT_Loot.DT_Loot lootitem Parts/Weapons/Id`).
- `stolen`, `locked`: a bool that, set, marks the point as theft (red) or locked (a padlock).
- `bar`: a value and its maximum (attributes of the Gameplay Ability System, or numbers) drawn as a bar over the
  point; a point whose value is 0 (dead) is left out.
- `posture`, after a `bar`: a second value and its maximum, a thinner bar under it: what is left before an enemy
  staggers. None for a point whose maximum is 0.
- `+hostile`: the line's points are enemies. With a `hostiles` line (read with an `enemies` line), only the characters
  the game lists as the player's enemies, the object's actor tested; without one, the line's own conditions say who is an enemy (a `tagged` line).
  With such a line, the page has a Threat alert switch: an enemy within 20 m sets off two low beeps and a red warning
  at the top of the screen.
- `+neutral`: characters neither for nor against the player, in yellow; its switch is off at first (a town is full of them).
  It takes neither the player's character, nor one a `+hostile` line may mark (switched on or not), nor one another line
  marks by one of their parts (a merchant, by their trade); a `bar` only leaves out the dead. `+friend`: allies, in green,
  neither the player's character nor one a `+hostile` line may mark either. One of the three flags at most.
- `icon=`: what the marker shows, in the line's color: `chest`, `gem` (a treasure), `sword`, `swords` (an enemy),
  `leaf`, `bag`, `scales` (a merchant), `flame` (a place to rest), `pin`, `bottle`, `drop`, `stone`, `rune`, `key`,
  `spirit`, `scroll`, `coin` (money) (another name is refused); a ring without. The map's marker is a pin.

Paths go through objects with `/` and into structures with `.` (`Config.Item`); the last step may be an entry of a map
whose keys are a byte or an int, read as a float (`Stats/Stats[1]`, a character's health in its stats map), or a float the game keeps out of
reflection, by its offset (`StateInfo/+0x1A4`). A path from the object may be several, separated by `|`: the first the object has
(`state bTaken|bOpened 0-0`, for the classes of one line, each with its own field); not the `lootitem` and `lootmoney` ones.

An object goes to the first line it passes: write the narrower lines first (rare items before items).

The page also has a radar (a small map at the screen's edge, the view's direction up, the page's range at its rim)
and a session summary: per line, what was used up before the player or killed while the overlay was on (a point that
stops passing its line's conditions, or whose bar empties), and how far the player walked.

What the page asks the game itself (the `hostiles` list, the recipes, the map's marker) waits 10 s after a character
appears, as `show` lines do: until then, `+hostile` lines mark nothing.

```
mark Caches icon=gem +treasure ChestActor state Interaction/State 2-4 named Loot/Table HiddenLoot
mark "Rare items" icon=sword +treasure PickupComponent state State 4-4 state Item/Rarity 6-7
mark Items icon=bag PickupComponent state State 4-4 value Item/Price
```

## Recipes for the herbalist

```
recipes <class> <function> <table field> <ingredients field>
```

The Overlay page's Herbalist switch circles in gold the plants and items the player's known recipes lack; it needs
the `inventory` section too, for what the player carries. The function, called on the first live object of the class, returns the known recipes as row indices (int32) into the
DataTable the object holds in `<table field>`; each row's `<ingredients field>` is a map from an item definition to how
many the recipe needs. An ingredient is missing when one recipe needs more of it than the player carries; a point is
circled when its `title` path leads to a missing definition. The recipes are asked again every 30 seconds.

```
recipes WorkshopSystem GetKnownRecipes RecipeTable Ingredients
```

## Summoning creatures

```
summoner <class> <function> <arguments> [then <class or {made}> <function> <arguments>]...
summon <group> </class/path.Class_C> ["title"] [row <name>]
summoner table </table/path.Table> <picture field> <name field>
summoner table - </texture/path with {}> <namespace>:<key with {}>
```

Summon lines without a summoner line are refused. The Summon page, after the inventory pages, is a grid of the summon lines' creatures, filed by group. Enter makes the
chosen quantity (at most 10) side by side, 4 m in front of the player; Remove takes that many of the ones summoned away
again, the last first: through the game's own death when the manifest has an `enemies` line (their health set to 0),
else destroyed, which leaves the game's AI pointing at them (a game crashed so). With an `enemies` line, one killed is
hit again once a second until its health is at 0 (5 s at most: a game took one hit of three in a frame), and one whose
body stays there dead is no longer counted. The summoner is the game's own function
that makes a character from a definition (an asynchronous action, say), called as a button line's: on the first live
object of the class, or its default object. Its arguments are words as a call's, and four more: `{definition}` (the
definition's class, loaded through the engine, as a soft class reference), `{default:Field}` (that field of the
definition's default object, copied as it is: the AI it names), `{place}` (the point in front of the player) and `{yaw}`
(the player's facing, in degrees). When the function returns an object with an `Activate` function, that is called too.
A summon line without a title shows the asset's name, without a type prefix (one ending in `Def`, or in capitals) and
the `_C`: `CreatureDef_Wolf_Alpha` shows "Wolf Alpha".

```
summoner SpawnAction Spawn {pawn} {definition} {default:FoeDefinition} {place} {yaw}
summon Beasts /Game/Creatures/Wolf/CreatureDef_Wolf.CreatureDef_Wolf_C "Grey wolf"
```
A game that makes its characters in several steps gets them after `then`: each step calls a function of a class's object,
or of the object the step before gave back (`{made}`, followed by object fields: `{made}/SpawnedActor`); `{made}` is
also a word for that object, `{class}` the definition's class itself, `{x}`, `{y}` and `{z}` the place a number at a time, `{transform}` the place and a facing toward the player
as a transform, `{rotation}` a rotator facing the player (a creature made looking away does not see them), `{facing}` its yaw alone. A single step that gives back an object with an `Activate` function gets it called, as above.
A `summoner remove <path from the creature> <function> [arguments]` line calls that function on an object reached from a
creature once it is dead or gone (Remove, or killed in the game): its spawner, destroyed, so that the game neither keeps
nor saves it (`summoner remove Stats/Spawner K2_DestroyActor`).

Each step runs about a tenth of a second after the one before, as the game finishes what it started over the next frames; a
step on a field of `{made}` still empty (a character the game loads first) waits for it, 15 s at most.

```
summoner GameplayStatics BeginDeferredActorSpawnFromClass {pawn} {class} {transform} 1 - then GameplayStatics FinishSpawningActor {made} {transform} then {made} MakeCharacter then {made}/SpawnedActor K2_SetActorLocation {place} false - true
```

When the last step is called on a character (`{made}`, or a field of it), that character is the creature summoned;
others the game brings with it (a dog tamer's dog) are not counted. Otherwise, the creatures counted as summoned are the
characters that appear within 15 m of the place asked, in the 15 s after: one arriving there by itself at that moment is
counted too. Several tiles are summoned one after the other, each once the
last one's creatures have appeared (15 s at most): loading a definition while the game still loads the last ones crashed
a game, and what appears near the place asked is then that tile's.

Pictures and names: a `summoner table` line names a DataTable of the game whose rows give a creature a picture (a soft
reference to a texture) and a name in the game's language (an FText), such as a bestiary the game shows in its journal.
A summon line takes them from the row it names after `row`; the name replaces its title only when the line has none, so
a variant keeps its own title with its base's picture. The pictures need the inventory's `icon` line (its offsets lead
from a texture to the Direct3D one) and load in the background, twenty a second; a creature without a row keeps its letter.
`row Wolf=WolfPicture` takes the picture from another row. Instead of a name field, the table line may give a static
function (`Class.Function`, a string in, a string out): given a line's row, it gives its name in the game's language.
A game without such a table gives `-`, its textures' path and the localization key of its names, `{}` standing for the
line's row (for the picture after its `=`, in the path): `summoner table - /Game/UI/Beast_{} ST_Game:beast_{}_name`.
There, `row 12=-` is a creature without a picture.

A game that makes a character by an id of its own takes it from the line's row, `text:{row}` among the summoner's words,
with `{world}`, the character's world. Two kinds of creatures each made by a function of its own: both steps, the one that
does not know the id giving nothing. The character a step gives back is the creature summoned.

```
summoner NpcManager Spawn {world} {transform} text:{row} then BeastManager Spawn {world} {transform} text:{row}
summoner table /Game/UI/DT_Icons.DT_Icons Icon TextLibrary.Translate
summon Beasts /Game/Creatures/Wolf/BP_Wolf.BP_Toad_C row Wolf
```

Groups are shown through the menu's translations when it has them (Beasts, Monsters, Undead, Humans, Bosses), or the
game's translations file.

```
summoner table /Game/Codex/DT_Codex.DT_Codex Image Name
summon Beasts /Game/Creatures/Wolf/CreatureDef_Wolf.CreatureDef_Wolf_C row Wolf
```

## The map's marker on the Overlay page

When the manifest has a `marker` line, the Overlay page also has a Map marker switch: the marker's distance, and an
arrow toward it when it is out of view. On the radar it is a larger dot, held at the edge when it is beyond the range.

## A game that drives its own time

```
speed pin
```

Some games set the world's time themselves, for their slow motions, and so undo the World page's game speed at once.
With this line, the menu pins it: the world's own bounds (`MinGlobalTimeDilation` and `MaxGlobalTimeDilation` of its
`WorldSettings`) are set to the speed asked, so that the engine keeps the world at it whatever the game asks; they are
given back at ×1. The game's own slow motions do not play meanwhile.

## Stopping a C++ function

```
stop <label> <class> <hex offset in its virtual functions>
```

While the switch is on, one of the class's own C++ functions does nothing: the one at that place in the class's table
of virtual functions (a pointer's place, a multiple of 8), whose first bytes become "return 0". When the switch goes
off, its own bytes are written back. For what a game does natively, out of every blueprint's reach: the clock that
activities move forward, say. The place is found by reading the native code of a function the class shows
(`ue impl` in the creators' tools: a `call [rax+0x...]`). The menu's own buttons still get the function: a button
that needs it works while the switch is on.

The function is stopped for everything in the game, its scripted scenes too: a cutscene that moves the clock forward
waits for it while the switch is on. So the switch starts every session off, whatever it was when the game closed:
loading a save never runs into it.

```
stop "Freeze the clock" ClockSystem 0x2A8
```

## Blocking and answering

```
block <label> <function> <parameter or location> [path from the character]
answer <label> <function> <true, false or a number>
```

A **block** line drops the game's own calls of a function, in every class that has one, when they are about the
player: when the named object parameter holds the player's character, or the object reached through a path of fields
from it (`AgentComponent.Agent`). Where no parameter names the player (it is inside a structure, or behind a pointer),
give its location: `+0x20` is the pointer-sized word at that offset of the parameters, `+0x10>+0x8` the word at 0x8
in what the word at 0x10 points to. Only calls made through `ProcessEvent` are seen: events and functions called from
blueprints or delegates. Nothing of the game's state changes, so nothing has to be given back when the switch goes off
or a save is loaded.

An **answer** line makes a native function without parameters, in every class that has one, answer a fixed value
while the switch is on, to blueprints and `ProcessEvent` callers: a check the game makes in native code ("is the
player at risk of punishment?"). Its reflection's native pointer is swapped; the game's code is untouched, and it
answers for itself again when the switch is off. Native code that calls it directly is not affected.

How the two differ:

```mermaid
flowchart TB
    subgraph blockLine["block: a call about the player is dropped"]
        direction LR
        ai["AI blueprint"] -->|"OnSomeoneNoticed(Actor = player)"| pe["ProcessEvent"]
        pe -->|"switch on: dropped"| x["never arrives"]
        pe -->|"switch off, or not about the player"| fn["the game's function"]
    end
    subgraph answerLine["answer: a check gets a fixed reply"]
        direction LR
        ui["Looting panel blueprint"] -->|"IsWatchedByGuards()"| ptr["the function's<br/>native pointer"]
        ptr -->|"switch on"| ours["false"]
        ptr -->|"switch off"| native["the game's own code"]
    end
```

How to choose: a `block` line fits when the game **tells** something about the player through an event (an AI saw
them, a hit landed). An `answer` line fits when the game **asks** a yes-or-no question in native code and acts on the
reply. A trace of `ProcessEvent` calls shows which calls carry the player, and where in their parameters.

Block and answer lines with the same label share one switch:

```
block Invisibility OnSomeoneNoticed Actor
answer Invisibility IsWatchedByGuards false
```

## Inventory

The inventory pages let the player add and remove the game's items, with their pictures, through the game's own
functions, so that its interface, quests and saves follow. Games keep items in one of three ways, each with its lines:

```mermaid
flowchart LR
    q{"How does the game<br/>keep a carried item?"}
    q -->|"an object, with components<br/>for its definition and count"| obj["Objects model:<br/>inventory + itemdefinition + itemcount"]
    q -->|"an entry the game makes<br/>from a definition (a handle)"| hnd["Handles model:<br/>inventory + items + handle"]
    q -->|"a copy of a DataTable row,<br/>often in a blueprint inventory"| row["Rows model:<br/>inventory + catalog + rows + slots"]
```

The module tells the models apart from the lines given, and refuses an inventory that lacks one of its model's lines
(the log says which).

Every model:

```
catalog <definition class> <tag field> <title field> [description field]
exclude <tag prefix, title or category>          (repeatable)
gold <class> <function> [arguments]              (optional: "Add gold"; {count} the amount)
detail <label> <field> [<field>]                 (optional, repeatable: a number shown with an item)
icon <field> <hex offsets>                       (optional: the item's picture)
```

`catalog` lists every item definition the game has, with its title in the player's language and its description.
`detail` lines show numbers from the definition (`detail Weight ItemMass`; two fields for a range,
`detail "Base damage" DamageMin DamageMax`). A field `Stats[10]` is the value of key 10 in an array of
(key, value) pairs, the definition's stats; a line whose values are all 0 is not shown. With a catalog of named rows (`catalog <row structure> - ...`), the fields are the row's. `icon` names the definition's texture field, then the offsets from the
texture object to its Direct3D texture (`UTexture` resource, its RHI texture, its native object), which depend on the
engine version.

**Objects** carried by the character:

```
inventory <owner> <array field>
itemdefinition <owned class> <field>
itemcount <owned class> <field>
create <class> <function> [arguments]
give <function> [arguments]
remove <function> [arguments]
consume <function> [arguments]                   (optional: removes part of a stack)
```

**Handles**, entries the game makes from a definition:

```
inventory <owner>
items <function> <entry size> <definition offset> <quantity offset>
handle <class> <function> [arguments]
give <function> [arguments]
remove <function> [arguments]
locked <class> <function> [arguments]            (optional: true for an item never removed)
```

**Rows**, copies of DataTable rows:

```
inventory <owner>
catalog <row structure> <id field> <title field> [description field]
rows <definition class field> <quantity field>
slots <array field>...
give <function> [arguments]
remove <function> [arguments]
```

**Names**, item objects a backpack owns, each with the name of its catalog row:

```
inventory <owner>
catalog <row structure> <id field or -> <title field> [description field] [category field]
carried <item class> <id field> <quantity field>
unique <enum field> <value>...                                               (optional)
give <function> [arguments]
remove <function> [arguments]
section                                                                      (optional, repeated)
catalog <row structure> <id field or -> <title field> [description field] [category field]
icon <row icon field>
carried <function>
unique ...
give <function> [arguments]
remove <function> [arguments]
```

**Listed**, a game that keeps its items out of reflection (in a database): the manifest lists their ids:

```
inventory <owner>
catalog <row structure of the pictures> - title=<class>.<function> [describe=<suffix>]
catalog +kind <kind> <id>[:<texts' id>][=<picture's row>],...                (repeatable: lines of one kind add up)
detail <label> <id>=<number>,...                                             (optional; lines of one label add up)
icon <row icon field> <hex offsets>
carried <class> <function> <arguments>                                       (optional: no page of the items carried without it)
give <function> <arguments>
remove <function> <arguments>                                                (optional; needs carried)
```

`title=` names a static function giving the text of a key in the game's language: an item's id gives its name, the id and
`describe=`'s suffix its description; an id without a text takes the one of the id after its `:`, for a game that keeps an
item's texts under another name (`Cola:pack_Cola`), else of its picture's row (a recipe named after what it makes), and is
left out without either. An item's picture is the row of its id in the DataTables of that structure, or the row after `=`. `carried` is the function telling how many are carried (an int).
Arguments may use `{tag}` (the id as a name), `text:{id}` (as a string; within a text too, for a game's console command:
`text:additem%20{id}%20{count}`), `{count}` and `-{count}` (the quantity taken
away, for a function that adds a negative one). All the items are asked in a few passes of the game's thread. Such items
have no definition to read numbers from: a `detail` line gives them, item by item (`detail Weight Bread=0.2,Medkit=0.1`),
best written by a tool from the game's data into an included file.

```
inventory BagManager
catalog IconRow - title=TextLibrary.Translate describe=_desc
catalog +kind Potions HealingPotion,StrengthPotion=Potion_Red
icon Icon 0xA8 0x10 0xC0 0x20
carried BagLibrary GetCount name:Player {tag}
give AddItem text:{id} {count}
remove AddItem text:{id} -{count}
```

A game that names its items by localization keys gives `title=<namespace>:<key>` instead, `{}` standing for the id: the
engine's text of that key, in the player's language (`title=ST_Game:txt_goods_{}_title describe=txt_goods_{}_desc`).
Items named under different keys: several, separated by `|` (`title=ST_Game:txt_goods_{}_title|txt_plans_{}_title`), an
item without a text under one taking the next one's.
A game without a table of pictures gives `-` for the row structure and `pictures=<path>`: each item's `=` then names its
texture's path after it (`Food/T_bread`, its object's name added when left out; a whole path when it starts with
`/`). With `{}` in `pictures=`, an item's texture is the one of its id, or of what follows its `=` (`pictures=/Game/UI/Icon_{}`). A listed catalog may have no `remove` line: its items are then only added.

```
inventory Console
catalog - - title=ST_Game:txt_goods_{}_title describe=txt_goods_{}_desc pictures=/Game/UI/Inventory/
catalog +kind Food Bread=Food/T_bread,Sausage=Food/T_sausage
icon - 0x110 0x10 0xB8 0x20
carried Mediator CountCarried {pawn} text:{id}
give CreateItem text:{id} 0 {count} 1
```

The owner may be a world subsystem, the first live object of its class when the character does not lead to it. An
item's id is its row's name (`-`); its category the fifth word, a text field or an enum field of the row (its values'
names, "Book", "Letter"). Texts kept as localization keys (a structure with `Namespace` and `Key`) are read through the
engine. A game whose rows are named otherwise (in another language) adds by ids of its own: the catalog line names the
row's field that holds them (`catalog ItemRow ItemId ItemName`); a row without an id is left out.

`unique` makes the rows whose enum field holds one of those values (by name: `unique ItemType Book Letter`) items one
carries once at most: added one at a time, shown as owned and not added again once carried.

A `section` line opens another catalog added the same way (a game's weapons), whose lines follow: its own `catalog`,
`icon` (the field only: the main `icon` line's offsets serve), `unique`, `give` and `remove`; `carried` names
the owner's function returning the ids carried (an array of names), each carried once, and every section item is
unique. A section's rows of one title are one item in its variants (a weapon's copies for a scene): the shortest id is
added, the others are known as it when carried. Without a `remove` line, its items are shown as owned and cannot be taken back.

`give`, `remove`, `consume` and `items` are functions of the inventory owner; `create`, `handle`, `locked` and `gold`
of the first live object of their class. Their arguments may use `{count}` (the quantity chosen), `{tag}` (the
definition's tag), `{definition}`, `{item}` (the item object), `{handle}`, `{owner}`, `{row}` (a copy of the catalog
row, its quantity set to `{count}`), `{entry}` (the carried row), `{field:Name}` (an object field of the owner) and `{pawn}`
(the character).

## The map's marker

```
map marker <class> at=<hex offset> [check=<class>.<function> [arguments]]
map marker <class> at=<ids>[/<stride>].<id>=<places>[/<stride>].<pointer>><id>:<place> [check=<class>.<function> [arguments]]
```

Where the game keeps the marker the player sets on its map, when no function gives it: the first live object of that
class, and the offset (`at=`, written `0x...`) of an FVector in it. The World page then gets "Go to the map marker":
the character is placed far above the marker, then moved straight down until it meets the ground there (a map click
gives no altitude); a ground not there yet is waited for, 15 s at most, then the character goes back where it was.
A game that keeps the player's marker among its map's places, each its own record, is told by
`at=0x2A0[/16].0x4=0x240[/64].0x8>0x8:0x20`: the ids of the player's markers (a table at `0x2A0`, 16 bytes an entry, the
id at `0x4`), then the places (a table at `0x240`, 64 bytes an entry, at `0x8` the pointer to the record, whose id is at
`0x8` and X, Y, Z, three floats, at `0x20`). `check=`, when there is one, names a call returning true while a marker is set, with its
arguments after it: a game may keep the place of one taken away.

## Overlay hidden in the game's menus

```
overlayhide cursor
overlayhide IsTalking()
```

The Overlay page's marks are not drawn while the game shows its mouse cursor: its map, its inventory, its menus,
where they would cover the game's own. It reads the game's own setting instead of Windows' cursor, which the page
follows without the line: a game that keeps Windows' cursor shown while it is played needs it, or nothing of the page
is drawn or heard there. For a game whose own cursor shows while playing (a tactics game), leave it out.

`overlayhide <Function>()` hides them while that function of the player's character, without arguments, answers true: a
talk the game keeps in first person. It is asked once a second; as many lines as there are such functions. A cutscene
seen through a cinematic camera (`CineCameraActor`) needs no line.

## Versions

Three versions, each its own: the menu's (Pausewand, its changelog), the game's, and the game's support, which is
this manifest with its theme and pack. The support's grows with each fix after a game update, while the menu's may
stay the same for months.

```
version <major.minor.patch>
requires <the menu's oldest version>
gameversion <class>[:<object name>] <text or string field>
```

`version` is the support's: a patch for a fix (a field or a class the game moved), a minor for an addition (an option,
a page), a major when it needs a newer menu. It names the section of the game's changelog and shows at the bottom
right of the menu, beside the menu's and the game's.

`requires` is the oldest menu the support works with: an older one refuses the manifest and says which menu it needs,
rather than stopping at a line it does not know. Add it when a line is used that an older menu lacks.

The menu shows the game's version: its project's (`ProjectVersion`), unless the game left it as made ("1.0.0.0") and
shows its own elsewhere. `gameversion` names where: the field of the object of that class (and that name, after `:`),
a text or a string; the menu keeps its last word with a digit (a text without one is passed over). It is looked for
every 3 s for two minutes after the game starts (a main menu's text is made a moment later):

```
version 1.0.0
gameversion TextBlock:VersionLabel Text
```

## The game's first screens

```
base FirstFilms +code 48 89 5C 24 10 55 56 57 48 8D 6C 24 90 48 81 EC 70 01 00 00
patch pausewand "Skip the start screens" FirstFilms C3
```

- `base <name> +code <signature>`: a place in the game's own code, found by its bytes (`??` for any): the signature's first match.
- `patch pausewand <label> <base>[+<hex>] <hex byte>...`: a switch of the Pausewand page writing those bytes there while on, the code's
  own given back when off. Several lines of one label make one switch.

For what the game does before any save: here the films an Unreal game plays as it starts (`C3` returns at once). The function left out must
leave behind what its caller reads: an answer it would have filled is emptied, or the game closes.

These films are often asked for before the first picture, thus before the modules run. The menu keeps the places found in the player's
settings (`start/<exe>.txt`) and writes the switches left on as soon as the game's code is loaded, in the very same build only: a switch
just turned on, or a game just updated, may show its screens once more. The signature must reach the bytes replaced (and better, where a
jump written there lands): found in an updated game, it then tells that they are still the same. The same lines and the same file serve
the [REDengine 3](redengine3.md), [REDengine 4](redengine4.md) and [CryEngine](cryengine.md) kits.

## Another build of the game

```
base Prices exe=0x1234560 disp=1 next=5 then=17 E8 ?? ?? ?? ?? 33 C0 8B 4A 60
base Take exe=0x234560 +code 40 55 53 48 83 EC 60 8B 51 1C 4C 8D 05 ?? ?? ?? ?? 45 33 C9
```

- `base <name> exe=0x<address> [then=<n>] [disp=<n>] [next=<n>] [+code] <signature>`: how to find again an address of the executable that other
  lines name (`exe:0x...`, `exe +0x...`, `exe 0x...`, `{exe>+0x...}`, `@0x...`, `entries=0x...`).

Such an address holds for the `build` line's build alone: an update moves it, and the executable another store sells is another build of the
same version. When the one running is not that build, the signatures are looked for as the game starts, and the manifest is read with the
addresses found; a line whose address is not found is left out, as all of them are without these base lines. Nothing is looked for on the
build line's build.

`+code`: the match itself (a function). Without it, the address the instruction there reads: its displacement `disp` bytes in (3), its end
`next` bytes in (7). `then=<n>`: that address is code too, which reads the one wanted by a displacement `n` bytes in: for a table read only by
a small function the compiler repeats for each table, told from the others by who calls it. The signature must be there once only: put `??` on
calls and displacements, which change from one build to the next, and keep the offsets read near, which tell that it is the right place.
Once a manifest has one of these lines, each address it names needs its own: one forgotten is refused as the manifest is read.

## The title screen

```
title <world name>
```

The game's title screen is the world (map) of that name, the one the engine's game viewport shows: its own map in
most games ("MainMenu"), the save's map once one is loaded. There, menu closed, Pausewand's logo shows in the screen's
top right corner, and neither the menu nor the rows' shortcuts work (a notice says to load a save first). The world's name is read in memory
once a second (GameEngine, its GameViewport, its World), no game function called. Without the line, neither is done:

```
title MainMenu
```

## Artwork

```
artwork <texture path> <hex offsets>
```

A game texture, by its asset path (`/Game/UI/T_Loading.T_Loading`), drawn at the top of the right panel, loaded
through the engine when it is not in memory; the offsets as for `icon`. A theme's own `artwork` image comes first.

## Map

```
worldmap <label> grid=<columns>x<rows> tile=<pixels> right=<+|-><X|Y> up=<+|-><X|Y> origin=<left>,<bottom> scale=<pixels per unit> <texture path> <hex offsets>
```

A Map tab, below the Overlay's: the game's own map pictures, loaded through the engine. The path names one texture,
or a grid of them with `{x}` (the column from the left) and `{y}` (the row from the top); each `tile` pixels square.
The world axis to the picture's right and the one up, each with its sign; `origin` the signed values of those axes at
the picture's left and bottom edges, `scale` the pixels per world unit. The character shows on it. The offsets as for
`icon`. Calibrated from two far apart places: their world positions and where the game's own map shows them.

A building the game draws floor by floor takes `floors=` before the path: the height each floor starts at, rising, with
`{floor}` in the path (`01` the first). The picture shown is the floor the character stands on; they are on this map only
within its picture, so its line comes before the world's.

```
worldmap Castle grid=1x1 tile=1024 right=+X up=-Y origin=0,0 scale=0.02 floors=-500,0,450 /Game/UI/T_Castle_{floor}.T_Castle_{floor} 0xA8 0x10 0xC0 0x20
```

Several maps the game draws of one place, one above the other (a cave's depths), each to look at: a line each, with
`heights=<lowest>,<highest>` before the path. What is at another height is on another of them. `world=<name>`, before the
path too: the map of one level only, by its world's name (as for `title`; several with commas, a
level's variants), in a game whose levels share their coordinates.
The character and what is around show on it only there.

```
worldmap 12 grid=1x1 tile=4096 right=+X up=-Y origin=-5000,-8000 scale=0.02 world=Cave_Main heights=-300,900 /Game/UI/T_Cave_1.T_Cave_1 0xA8 0x10 0xC0 0x20
```

A map the game draws from a virtual texture has no texture to load whole: its path is then `chunk:` and the id (24 hex
digits) of the file holding its tiles in the game's IoStore containers (a `.ubulk`), without offsets. The menu reads the
file itself: tiles of 128 pixels with a border of 4, BC3 or BC1, each packed with zlib (Unreal 4) or as they are, each level after 4 bytes (Unreal 5: the level
of the picture's size is read, the most detailed first otherwise), in Morton order;
`tile=` is a multiple of 128. Only containers that are not encrypted are read; their Oodle blocks are unpacked by the
game's own function, found in its executable.

```
worldmap Land grid=16x16 tile=512 right=+X up=-Y origin=0,-98437 scale=0.0102 chunk:00112233445566778899aabb
```

```
map places <DataTable path> field=<a row's place field> [names=<its name's text field>]
map place <row name> "<label>"
map place "<label>" at=<x>,<y>,<z> [type=<a map pin line's type> [id=<32 hex digits>]]
map travel <actor class> field=<its string field>
map project <object class>.<function> maps=<map id>[,<map id>...]
map regions <object class>.<function> table=<DataTable path> text=<its text field> [visited=<function>]
map regions outlines:<actor class> key=<its name's key field> names=<class>.<function>
map pins <DataTable path> place=<field> type=<field> system=<object class> map=<hex offset> stride=<element size> library=<class> placeof=<function> stateof=<function> done=<state> known=<state>[,<state>...]
map pin "<label>" types=<type>[,<type>...] icon=<icon>
map pins sqlite:<path in the game's .pak files> [state=<class>.<function>|sqlite:<save's property>/<table> [slots=<class>.<function>[,...]] done=<state> known=<state>[,<state>...]]
map pins same
map pins inline [state=saves:<folder>]
map pin "<label>" types=<table>[:<prefix>][?<column>],... icon=<icon> [names=<class>.<function>] [travel=<class>.<function>] [state=none]
map label <DataTable path> row=<row> text=<its text field>
map label <namespace>:<key>
map places <namespace>:<key with {}>
map place <number> at=<x>,<y>,<z>
map travel <class>.<function> field=<its int field>
```

Every line about the map is `map <aspect>`: what it acts on first, the rest named. A value holding spaces is quoted
(`field="Trigger ID"`), and so is a label.

`map places`, after the `worldmap` line: its places, the rows of a DataTable whose `field` (its full name, as
reflection gives it) holds a place, an FTransform or an FVector. Each `map place` line shows one row, by name (`*`:
every row not named, for rows only ids tell apart), with its label (translated through the game's translations); rows
without one are left out, unless `names=` gives the rows' own name (an FText, or a structure holding a localization
key), read in the game's language for every row no `map place` line names. A place clicked twice moves the character
there; with `map travel`, the game's own travel takes it there instead, as its map's buttons do: an actor of that class
(its name, or its path `/Game/.../X.X_C`) spawned with its string field set to the row's name, which loads the place's
levels before moving the character (a direct move can leave the world there half loaded).

For a game that numbers its places and keeps no table of them: `map places <namespace>:<key with {}>`, then each place as
`map place <number> at=<x>,<y>,<z>`, named in the game's language by that localization key with its number in it. Their
`map travel` names a class and its function: an object of that class is made, its int field set to the place's number, and
the function called with its one parameter, a structure whose `World` and `Owner` are the level and the character. Such a
travel goes to any level. Written before the first `worldmap`, these two lines and `map label <namespace>:<key>` are every
map's; the key's `{}` is then the number each map's label begins with (`12.2`: 12). Maps the game gives one name are
numbered in their order.

`map place "<label>" at=<x>,<y>,<z>`, after the `worldmap` line, with no table: a place of its own at that world
location (Unreal units), for a game that keeps its places out of DataTables. Its label is translated the same way;
clicked twice, the character is moved there. `map pins inline`, after the `worldmap` line: the map's pins are written
in the manifest itself, each a `map place "<label>" at=<x>,<y>,<z> type=<n>` line, of the kind of the `map pin` line
(`types=<n> icon=<icon>`, before them) holding that type: shown and filtered as that kind, never taken (no state to
read), clicked twice gone to. For a game whose things to find are in its data files rather than in reflection.
With `state=saves:<folder>` (under the game's Saved folder), a pin with `id=` (its spawn's id, 32 hex digits) is shown
only while the newest `.sav` there holds that id, as a GUID (four little-endian ints), the file being its unpacked size
then an Oodle stream: gone once taken, and not yet shown while the game has not made it; read again each time the game
writes a save. Its kind counts them (taken of all); a kind whose pins have no id says `state=none` (no progress).

`map project`, after the `worldmap` line: where the character (and each place) is drawn, asked of the game rather than
found by the axes, origin and scale: a live object of that class (a subsystem) and its function taking a world
location and the map's id (`maps=`) (an FName; several, comma-separated, for maps that share the picture: the first that has
the place), which gives the place on the picture in fractions from its top left (0, 0:
not on that map). For a map the game draws out of true, through anchors only it knows.

`map regions`, after the `worldmap` line: the region each place of the map lies in, asked of the game: a live object of
that class, its function (`Class.Function`) taking a world location and giving a region's number (its own regions' subsystem); that
number is a row of the `table=` (in its order, row 0 meaning none), named by its `text=` field in the game's language.
Shown on each place's card, with the region's progress at the map's top left; a place in no region keeps the layer's
name. A few dozen places are asked each second, those the map knows first. With `visited=`, that object's function taking a region's
number and saying whether the player went there: the places of a region not visited yet are not uncovered, hidden
by the map's "Hide what is not uncovered yet". With `outlines:`, for a game whose regions are actors drawing their edge
with a spline: the menu reads the points of each and finds the smallest one around a place; `key=` is the actor's text
field (an FString) holding its name's key, `names=` a static function giving the name (an actor without one is left out).

`map pins`, after the `worldmap` line: the game's own map pins. Each row of the DataTable is one, at its `place=` field
(an FVector) and of its `type=` field's type (one byte); the `map pin` lines after it show the types they list as a
kind of the map, with an icon of the overlay's and a label (a game text: its translations in the game's `.lang`).
Their state is asked of the game every 10 seconds while the map is shown: a live object of the `system=` class keeps
its pins in a TMap at `map=` (out of reflection: a 64-bit id first in each element, `stride=` bytes apart), and the
`library=`'s two functions (`placeof=`, `stateof=`) take that object and an id and give the pin's world place and its
state. A row takes the state of the game's pin at its place. In state `done=` it is taken (counted, not drawn); in one
of the `known=` states it is uncovered; else not yet.

`map pins sqlite:...`: the places of a SQLite database the game ships in a `.pak` (`MyGame/Content/Data/Game.sqlite`),
read by the menu and opened by the SQLite Windows carries (`winsqlite3.dll`). A kind lists its tables: their rows with a
place (columns `XPos`, `YPos`, `ZPos` or `LocationX`, `LocationY`, `LocationZ`), those whose name (the first column)
starts with the prefix, and whose column after `?` is not 0; a row at 0, 0, 0 was never placed and is left out. `state=` is a
function of a live object giving the state of a row by its name (a number): `done=` is taken (counted, not drawn), those
of `known=` uncovered, the others not yet; without it, no progress is shown. Or `state=sqlite:<property>/<table>`
with `slots=<class>.<function>[,<function>...]`: the state as the player's save has it, for a game that keeps it in a
database packed in its saves. The functions list the character's slots (arrays of entries starting with a slot's name);
the newest of their files is read, again each time the game writes one: the table's rows are a name and a number.
`names=` is a static function giving a row's name in the game's language; `travel=` the game's own travel, a function
of a live object taking the row's name, when such a place is clicked twice. `state=none` is for
places the game keeps no state of (shops): always shown, no progress counted. `map pins same`, after another
`worldmap` line of the same world (a town inside it), gives it the pins of the one before, without writing them again.

```
map pins sqlite:MyGame/Content/Data/Game.sqlite
map pin "Travel points" types=TravelPlaces?ShowOnMap icon=flame names=TextLibrary.Translate travel=TravelManager.TravelTo
map pin "Treasure chests" types=MiscPlaces:Chest_ icon=chest
```

`map label`, after the `worldmap` line: the layer's name as the game gives it, a DataTable row's `text=` field (an FText
or a structure holding a localization key) read in the game's language; the line's label until it is read.

## Finding names

Everything a manifest names comes from the game's reflection: class, field and function names, as an object browser
for Unreal (an SDK dump, or the live object tree of a scripting mod) shows them. A way to work:

1. **Find the owner.** List the objects the player's character owns: attribute sets, components. Their class names are
   the owners of your lines.
2. **Find the field.** List the owner's fields, and watch which one moves when you take a hit, sprint or spend money.
3. **Find the function.** For an action (gain a level, add money), look at the owner's functions and their
   parameters; most games have the ones their own interface uses.
4. **Write one line, try it, read the log.** Then the next.

Back up your saves before testing, and test in single-player only.

A manifest can ship sealed, unreadable and unchangeable in a text editor: see [Building](building.md#sealed-packs).
