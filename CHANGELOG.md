# Changelog

What changes in the menu: `Pausewand.asi`, the SDK (`sdk/pausewand.h`) and the player module for Unreal games
(`unreal_values`). Each game's own changes (its manifest, theme and pack) are in the changelog of its folder in the
games repository, with the game version they were made on.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). A published version gets its number and
date; until then, everything is under "Unreleased".

## [Unreleased]

### Added

- Unreal kit: a game whose health no field holds: a function of its own library can tell it, and kill (`enemies`, and a
  `mark` line's `bar` and `posture`: `Class>Function({this},<word>...)`), all the characters near asked at once.
- Unreal kit: an `each` line's condition asked of another class can be one word (`if=`, `unless=`); `text:` takes `%20` for a space, and `{id}` and `{count}` within it.
- Unreal kit: a choice of factors through a function of the game that adds (`each` with `{add*<unit>}`): what the menu adds
  is taken back exactly, and nothing builds up in saves.
- Unreal kit: a game without tables of creatures or items names them by localization key and gives their pictures by path,
  `{}` standing for the line's own (`summoner table -`, `pictures=` of a listed catalog); a catalog the game cannot count
  has the page to add items only.
- Unreal kit: a `mark` line's points can be named by a localization key with their own number in it (`title <path>@<namespace>:<key>`).
- Unreal kit: a game with a map for each of its levels (`worldmap` with `world=`) and for each depth of a place (`heights=`),
  its maps and its numbered travel points named by localization key, and its own travel to a number (`map travel
  <class>.<function>`), to another level too.
- Unreal kit: Fly and the free camera follow the keys of a game that has one action per axis of movement.
- Unreal kit: a `mark` line can take only what the game has a name for (`own title`): a boss among its enemies.
- Unreal kit: a map can be that of several levels (`world=` with commas).
- Unreal kit: an `each` line may call another class's function for the objects near (`Class>Function`), only for those in
  front of the character (`near <metres> ahead`), under several conditions; and a `mark` line's `state` be told by the name of what an object shows (the pose of a chest still shut).

### Changed

- The log never holds a Steam account number: some games put the player's in the names of what they make.
- Unreal kit: where a function of the game tells the characters' health, the options that call its functions on the player's
  character wait until it tells theirs: called while a level loads, one could end the game.
- A manifest with two `worldmap` lines of one label is refused: what was seen on a map is kept by its label.

### Fixed

- Fly and the free camera, in a game that has no crouch key: with the jump key moved to Q, going up did nothing, Q being
  also the key down. Ctrl goes down then; and Space goes up where there is no jump and E moves the character.
- A page of pictures far larger than their tiles drew them as scattered dots: they are made smaller first.

## [0.11.5] - 2027-01-02

### Added

- View, a choice between first and third person on the Pausewand tab, the game's own at first, for the games whose manifest gives the other one.
- A choice between two options takes a shortcut, as a switch does: the key goes from one to the other, the menu closed.
- Chrome kit: a third person the game has and does not offer can be given (`hold pausewand` with `call=` and `shown=`): its values kept and its own function asked while it is chosen.
- CryEngine kit: the view can go out of the character's eyes, behind them (`hold` with `view=` and `head=`): closer in front of a wall, following softly, the crosshair still on what the character looks at; the game's own view wherever the manifest says so.
- CryEngine kit: a `choice` can be on the Pausewand tab (`choice pausewand`).
- REDengine 4 kit: the same view behind the character (`hold pausewand` with `view=`, and `choice pausewand` with `+view` for how far back), the game's own calls made as it goes out, while it is out and as it is back. `inmenu` takes `under=`, and `+view` for what only brings the view back (a weapon in hand, a vehicle).
- Unreal kit: the world can be drawn from the character's eyes in a game seen from behind them (`hold pausewand` with `view=` and `eyes=`), their head hidden (`hide=`, or `+headless` for a body of one piece) and their body facing where they look (`facing=`, or `with=` for fields given a value meanwhile); dialogues and cutscenes keep the game's view, with `unless=` for a game that films them while still looking at the character.
- Unreal kit: the other way round too, in a game seen from the character's eyes: the view goes behind them (`hold pausewand` with `view=` and `behind=`), closer in front of a wall, the head their body lacks put on it (`wears=`), the distortion of the arms taken off (`shades=`), the body bent less (`bends=`) and the crosshair drawn smaller (`shrinks=`) meanwhile.
- REDengine 3 kit: the world can be seen from the character's eyes in a game seen from behind them (`hold pausewand` with `eyes=`), what they wear on the head not drawn (`hide=`) and their body following the look once still (`still=` and `turn=`).
- Memory kit: the world can be seen from the character's eyes in a game seen from behind them (`hold pausewand` with `shown=` and `eyes=`), their head not drawn (`hide=`, `masks=`), their body facing the look (`turn=`), the camera no longer trailing behind them (`follow=`) nor making what is near fade (`fades=`).
- REDengine 4 kit: `<object>.swap($held, $other)` in a row's calls puts another object where one is held.
- Unreal kit: `base` lines with `exe=` find again the addresses of the executable a manifest names when the game runs
  as another build than its own, an update or another store's executable: the lines that were left out there work, and
  nothing is said of an update when all are found.

## [0.11.4] - 2026-12-31

### Fixed

- Unreal kit: a `block` line reading behind a parameter shorter than it expects no longer leaves an access violation in the log (it was caught, and the call let through).
- Chrome kit: a `mark` line can tell what is emptied by what is left in it (`class=<class>/<hex>`, or `:byte`), for a game that puts an object's state back once the player is far: its mark came back. One whose byte was seen set stays unmarked from afar, until the next load.

## [0.11.3] - 2026-12-31

### Added

- Overlay, every kit: a line can mark who is neither for nor against the player in yellow (`+neutral`, off at first) or their allies in green (`+friend`). Neither an enemy nor an ally is ever shown as a passer-by, their own lines switched off or not.
- Memory kit: `characters` takes `friends=`, another list the `+friend` marks read, for a game whose first one leaves out those the player summons.
- Auto loot has a tab of its own, for the games whose kit gives it: where to take from, theft, quest items, each item type (never, within the limits, always), the least value, the most weight, the least value for the weight, the least quality and the one always taken, the most of each item, the distance, combat and overload (what would overload the character is left too), a "Loot around me" button, and a message saying how many items were picked up. Its switch, shortcut and pin follow from the Player tab.
- REDengine 3 kit: auto loot takes item by item (`holdeach` with `loot=`, the `inventory` and `items` lines' options).
- REDengine 4 kit: auto loot takes item by item (`hold` with `loot=`, the `remove` line's options).
- Chrome kit: a game's own auto loot follows the tab's choices (`hold` with `loot=` or `type=`).
- Unreal kit: auto loot takes item by item (`each` with `loot=`), things lying around as well as what chests, bodies and bags hold, their list kept in a field or answered by a function (`open=`, `with=`, `{item>...}`).
- Unreal, REDengine 3, REDengine 4 and CryEngine kits: a switch of the Pausewand tab can skip a game's first screens (`base` and `patch pausewand`, as in the memory and Chrome kits). It works from the next start on.
- CryEngine kit: auto loot takes item by item (`hold` with `loot=`).
- Memory kit: auto loot takes what lies around and what can be gathered (`hold` with `near=` and `loot=`).

### Changed

- The same option has the same name in every game; its value, shortcut and pin follow.
- Manifests: a weight limit of the Auto loot tab may be asked of the game (`load=` and `limit=` with a function's name).
- Manifests: a `patch` line is refused when its base's signature stops before the bytes replaced. Nothing could tell, in an updated game, that they were still the same.
- Unreal kit: the overlay can color the characters by how they stand with the player, red, yellow or green, from a function of the game's code (`hostiles` with `exe:0x`).
- Unreal kit, manifests: a number in the executable's tables may be behind several pointers (`.0x8>0xC0>0x4:float`) and as high as 100,000; a listed catalog's names may be under several keys (`title=<namespace>:<key>|<key>`); a `choice` factor of 0 is allowed through containers the game never rebuilds.
- Saved positions: a hundred are kept, instead of twenty, before the oldest goes.

### Fixed

- Unreal kit: the overlay asks a game for its enemies as far as the page's range (`{range}` in the `hostiles` line), instead of 40 m whatever it is.
- Every kit: the overlay's markers follow the characters at each frame. They were half a second to a second behind, metres away from someone running.
- Inventory: with two items of the same name, checking one no longer checks the other, and the selection stays on the one chosen.
- Saved positions, settings: a settings file that cannot be read is said on screen, once at each opening of the menu, when something would be saved, and in place of "Position saved" or "Forgotten".
- Settings and saved positions: a file held by another program at the start is waited for; a damaged one is put aside and the copy made at the previous start is used.
- Settings and saved positions: a game that lingers after it was closed no longer writes over those of the game started again.
- Item grid: a long search stays inside its box.
- Unreal kit: held values and the inventory no longer stay off for the whole session when the game is slow to start.
- Map tab: a click made while the map loads no longer moves the view afterwards.
- Memory kit: the Map tab says "Not available" when the game's archives cannot be opened, instead of loading for ever.
- Memory kit: things placed on a map's larger tiles are at their right place on the overlay, instead of missing.
- Memory kit: a `hold ... max=` line takes the switch of a `hold` line of the same label, so that one switch does both.
- Log: a drawing error that lasts, or a value that cannot be read, is written once instead of at each try.
- The menu no longer fails with a program that copies the graphics library's functions after the menu has hooked them.
- CryEngine kit: flying and the free camera no longer bring the character or the view back where they were before a load within the same region.
- CryEngine kit: a `ready`, `playing` or `level` line the game refuses is said in the log, once.
- Unreal kit: "Kill nearby enemies" no longer misses characters when the game creates some at that moment.
- Unreal kit: an item is removed only if it is still the one shown at its place.
- Unreal kit: a function stopped by a switch and in use when the switch goes off is given back a moment later, instead of staying stopped.
- Unreal kit: the game speed asked for before the game's functions can be called is given once they can.
- Unreal kit: the field of view is greyed out in a game that takes no camera modifier, as it was meant to be.
- REDengine 3 kit: the texts of a small text file (4,096 to 8,191 entries) are read.
- Manifests: mistakes accepted without a word are refused: a quote inside a call's argument, a `worldmap` with only part of its pins, a `timerhold` option given twice, `call=0`, a held whole number with decimals.

## [0.11.2] - 2026-12-28

### Added

- CryEngine kit: a `hold` line can go to the Pausewand page (`hold pausewand`), and the overlay can also hide while an object of the engine's holds something, a film playing (`overlayhide object=<class>+<hex>`).
- REDengine 4 kit: several `inmenu` lines, and a number from which one hides the overlay (`from=`). Chrome kit: several `overlayhide` lines, and `+byte` for a bool. Unreal kit: `overlayhide <Function>()`, a yes or no the character answers.

### Fixed

- Unreal kit: the overlay, the radar and the minimap no longer show during cutscenes (a view through a cinematic camera).

## [0.11.1] - 2026-12-27

### Changed

- C-Engine kit: the Map tab draws the level's relief, its buildings with their shadows and its water, in place of the ground's flat picture, and can be turned by half to lie as the game's own map (`worldmap`: `{x}` and `{y}`, `water=`).

### Fixed

- Map tab: a route's stops kept from an earlier version follow a map that is drawn differently since.

## [0.11.0] - 2026-12-27

### Added

- A sixth kit, for Techland's C-Engine (Chrome): switches, multipliers (of a list's rows too), saved positions, characters summoned, the overlay, the time of day and the weather, the game speed, the field of view, the free camera, the nearby enemies killed, every item to add with its picture, the items carried, amounts of money and experience to add, the skills bought reset, bytes of the game's code changed (`patch`), values shown, the map with its places and the minimap, the logo at the title screen, from a manifest (`engine chrome`, `docs/chrome.md`).
- CryEngine kit: a `switch` can raise a flag the game's Lua can only ask about (`+flag <class> <ask>/<set> <Lua>`).
- Unreal kit: a button's argument can be one object of a list, by its place (`{object:Class>List[2]}`).
- Unreal kit: an `each` line can call the game's own code by its address in the executable (`exe:0x...`), with numbers kept in the object acted on (`{this>+0x...}`).
- Unreal kit: a choice of factors on a table of the executable reads floats too (`:float`), and those the game divides by (`:1/float`); a `scale` line can hold a number the executable leads to (`exe +0x...`), and a `hold` row can go to the World page (`hold world`).
- C-Engine kit: an item's picture found where its kind keeps it, a blueprint shown by what it makes (`icon=`), those kept together in a larger one (`atlas=`).
- C-Engine kit: summons with their pictures (`picture=`).
- Items' and creatures' pictures keep their proportions.
- Memory kit: the items of a game's paid add-on, offered only to the players who own it and have it installed (`give ... addon=`).
- Memory kit: the Map tab shows more of a game: a table's rows listed one by one, gone once done (`rows=`: the foes to defeat), its places by name (`+landmark`, their own family in the filters), the items its scripts give where a creature stands (`treasures ... entity= given=`), and a paid add-on's land for who has it installed (`archives ... addon=`, `worldmap ... +addon`).
- Memory kit: a choice can multiply a bonus the game adds to 1 (`+bonus`).
- REDengine 3 kit: under the enemies' health on the overlay, a second bar for another of their stats (`health ... posture=<kind>@<property>`).
- REDengine 4 kit: under the enemies' health on the overlay, what is left of their poise before they stagger.

### Fixed

- The keyboard no longer reaches the game behind the open menu or the free camera where an overlay wraps DirectInput (Epic's), or where the game's engine, in a library of its own, reads it.
- Unreal kit: a multiplier turned off last could stay in the game; one kept on while the character changed could be multiplied again.
- Unreal kit: a switch that stops several of the game's functions gives them all back when only some were found.
- Unreal kit: a very large whole number multiplied past what the game can hold stays at the most instead of turning negative.
- The Map tab no longer offers to teleport to a place it cannot reach.
- Unreal kit: the speed chosen is given again when the character changes in the same world.
- Unreal kit: after a load, objects of the world left are no longer taken for the new one's.
- REDengine 4 kit: a bonus given just before a long pause of the game is no longer added twice.
- CryEngine kit: a level's slider moved in the main menu is no longer given to the next save loaded.
- CryEngine and REDengine 4 kits: the normal speed is given back once, then the game's own slow motion is left alone.
- Memory kit: a move from the map is refused while in a dungeon, whose floor it unloaded.
- Memory kit: a summoned foe's own data always goes back to its owner, after a load too.
- Memory kit: the bosses' list is right with the health multiplier on; event lengths all go back to the game's own at ×1.
- "Back to the last point" also comes back from a move made on the Map tab, in every kit.
- Memory kit: a load turns the free camera off, as in the other kits, instead of leaving the view at the old place.
- REDengine kits: the free camera no longer leaps after a long pause of the game.
- The gamepad no longer reaches the game behind the open menu in games that load it at its first use (Unreal Engine 5).
- The key or button that closes the menu no longer reaches the game as a fresh press.
- The menu's pointer follows a mouse that sends places instead of motion (a remote desktop, a tablet).
- A settings file Windows refuses to show for a moment is no longer taken for a missing one, then written over.
- Unreal kit: a switch and a multiplier on the same number no longer undo each other, nor leave their number in the game once off: the switch wins while it is on.
- Unreal kit: a teleport made while flying is no longer taken back by the next step; a saved position far away holds the character until its ground is there, as the map does.
- Unreal kit: the map's places, pins and name, the item catalog and the menu's picture are asked again when the game was too busy to give them.
- Unreal kit: "Kill nearby enemies" no longer misses those who have just arrived; the free camera and flight fall back to keys by position when one of the game's four directions is on a key they cannot read.
- REDengine 4 kit: a switch the game refuses for a moment (just after a load) is tried again before its row goes back; turning a held one off is too. The marks no longer use a little more memory at each look.
- REDengine 3 kit: the free camera follows keys changed in the game's options without a restart.
- CryEngine and REDengine 3 kits: the map's names follow the menu's language without a restart.
- CryEngine, REDengine 3 and memory kits: a mark's own description is shown on the Overlay page.
- A switch whose name holds a "#" keeps its state between sessions.
- The bug report no longer fails on a Windows without its time zone data.
- Unreal kit: a game too busy to take a call no longer loses what a switch gives back: the free camera's keys, the hidden interface, the end of flight and the game's speed are asked again.
- Unreal kit: a function stopped by a switch runs again once the character is gone, so that the next load does not wait for it.
- Unreal kit: a button works on an object that came after it was first looked for, without another load; a `set` line refused once is tried again when switched off and on.
- Memory kit: `off=` on a `hold` line, the number given back when the game held the line's already (a setting it saved so); `open=` on the `area` line, open worlds no `worldmap` line draws, where a character may be moved.
- REDengine 3 kit: a free camera left on no longer takes the keyboard and mouse at the title screen.
- CryEngine and REDengine 3 kits: a move asked on the Map tab just before a load is no longer made in the next save's level.
- REDengine 4 kit: a damaged archive is left out at once, instead of filling the memory.
- A long text (What happened, in Report a bug) no longer runs over the rest of the menu; its end shows while you type.
- In a larger text size, an item's long description no longer covers the buttons, and a long message shows whole.
- The minimap shows the places uncovered and done, travel points and chests without the Map tab being opened first.
- The route's stops follow the menu's language.
- Unreal kit: a multiplier on a number the game saves (`scale ... +saved`) no longer stays in the save, nor multiplies itself again after a load.
- CryEngine kit: the switches left on, the items carried and the levels follow a save loaded within the same region.
- Two places of the map with the same x and height are no longer taken for one another, on the route or when clicked.
- The map no longer loads for ever on a screen that shows more tiles than are kept in memory.
- A key or a click held as the game comes back in front no longer acts in the menu.
- A number below 0 can be typed on a slider that goes below 0.
- An explanation given to a dynamic page goes to its own row in a menu whose pages are ordered.
- A function of the game Windows keeps read-only is left alone, instead of closing the game.
- Memory and REDengine 3 kits: a damaged or modified archive's oversized file is refused, instead of filling the memory.
- A mark the game has not placed yet no longer disturbs the overlay's other marks.
- The map no longer keeps in memory the tiles scrolled past before they were shown.

## [0.10.2] - 2026-12-25

### Added

- Unreal kit: a listed item can take the name and description of another id (`catalog +kind Food Cola:pack_Cola=...`).
- Ten more languages: Portuguese, Czech, Hungarian, Ukrainian, Serbian, Turkish, Arabic, Thai, Vietnamese and traditional Chinese. "Auto" follows Windows' language, for these too. Arabic texts read from right to left; the menu's layout stays the same.

### Changed

- Search and sorting ignore accents and capitals in every language ("reka" finds "Řeka").
- Titles in capitals keep their accents in every language.

### Fixed

- REDengine 4 kit: the menu's actions work with RED4ext installed. They were all refused ("not installed"): RED4ext takes the place in the game where the menu ran them.

## [0.10.1] - 2026-12-24

### Added

- Unreal kit: the call after a button's `then` takes arguments of its own.
- Unreal kit: an `each` line can act on every class deriving from its own (`Pickup_Base_C+`).
- REDengine 3 kit: a `choice` of factors can multiply what an ability's definition gives to an attribute (`ability:<ability>.<attribute>.min`), for every character having it at once.
- REDengine 3 kit: a `mark` can keep the containers holding an item with a given tag (`if inv#tag:<tag>`).
- REDengine 3 kit: a path can name a float in an entity's component (`component(<class>):<hex>`).
- REDengine 3 kit: a `holdeach` line can call the game's own script methods on each thing around the character (`near=5 MyPlant unless isEmpty Gather()`).
- REDengine 3 kit: an `if` condition can name an object the entity holds: true while there is one.
- Unreal kit: a `hold` line can hold a number the game keeps in its own tables (`exe +0x...>+0x...`).
- Unreal kit: a `hold` line can say the number written when it goes off (`off=-1`), for a field the game keeps in its saves.
- Free camera and Fly, Unreal games: the player's keys are read again each time they start, so a key changed in the game's settings counts at once.
- Field of view, Unreal games: the view no longer trembles, and the degrees chosen are the degrees added. They were added once for each of the game's own camera effects.
- Remove black bars, Unreal games: also in cutscenes that ask for their bars again at each frame. A cutscene that is a video keeps the bars of its picture.
- Unreal kit: a `literal` line can take a name away from a variable (`let Tag none with Hero`), and lines of different kinds (`literal`, `each`, `set`, `block`, `stop`) with one label share one switch.
- CryEngine kit: a `mark` can give each enemy's health and what is left before it staggers, drawn as bars.
- REDengine 4 kit: a `hold` can run its calls for each thing around the character (`near=<metres>`, `$each` the thing).
- REDengine 4 kit: a `mark` can show the map's points not done yet on the overlay (`mark <label> icon=<icon> pins`).
- CryEngine kit: a `mark` can show the map's places not discovered yet on the overlay (`mark <label> icon=<icon> pins <map pin label>,...`).

### Changed

- Unreal kit: the item pages are ready sooner after a load (16 s in place of 26 in a large game, 10 of them a wait on purpose), and open with their first pictures already there. Finding an object of the game reads its table in blocks and asks each class once; the results are the same.

## [0.10.0] - 2026-12-24

### Added

- Every game: a multiplier takes any number. Left and Right go through its steps as before; Enter (or a click on its value) types your own, `1.33` or `1,33`, between the least and the most of the steps. The last ten you typed stay among the steps, from one launch to the next. The sliders (damage, a level) take a typed number too, and Game speed is one of these rows.
- Every game with a weather choice: the weather chosen stays after a fast travel, a death, a load and a restart of the game, until Natural weather, the first option now (a weather left as it was before is not taken for a choice).
- Quitting a game with the menu open (Alt+F4) closes the menu first: a game the menu paused could stay running without a window.
- Unreal kit: a mark line's `posture <path> <max path>`, a thinner bar under an enemy's health on the overlay: what is left before it staggers.
- Unreal kit: a button calls a function once per enemy around, `{each:hostiles}` (those the `hostiles` line lists).
- Unreal kit: a mark line's `+held` goes with a `loot` too (only what holds a weapon...), and its paths from the object take several fields, `a|b`: the first it has.
- Unreal kit: a mark line's `named` takes classes, one of several (a spawner by whom it made), and a `+map` line without a state marks what stays: remembered once met, no progress.
- SDK 1.11: `factor`, a multiplier's row bound to a float.
- Unreal kit: a `literal` line may change whole numbers, the calls a blueprint makes by name, those of one of its functions only (`Class.Function`), the constants given to a variable (`let`), and by a choice of factors (`factors=`).
- Unreal kit: a choice of factors may name the classes' default objects (`Effect_C:Default__**`), for what is read once as an object is made: an effect's duration.
- Unreal kit: `drawn=` on a pick=weather button: the weather chosen is given again when the game draws another by itself while playing.
- CryEngine kit: the playing line may give a number instead of true; another one gives the weather chosen again (a game drawing its own every few hours).
- REDengine 4 kit: a mark's `if` and `unless` take a Bool property as well as a getter, and its `describe` shows on the Overlay page.
- REDengine 4 kit: a button may run its calls for every item of a group (`items=<group>`), and a choice's calls take 100 / the factor (`{inverse100}`), for prices the game keeps as a discount.
- Memory kit: going to a place on the map or a saved position takes the mount ridden along (`position ... mount=`), and the character sent far is held at the place's height until the ground there is loaded, the game kept from saving meanwhile (`nosave=`).
- Memory kit: the things to gather around the player (plants, ores: `mark ... +gather`), on the overlay, each named by what it gives.
- Memory kit: the markers the player set on the game's map (`map marker`), on the overlay, and Go to the map marker: to the known place nearest it.
- Every game: the radar and the minimap may also sit at the middle of the screen's left or right side (Position, on the Overlay page).
- Unreal kit: a held value may be behind a native pointer (`+0x230>+0x5C`), and on the character itself (owner `-`).
- Unreal kit: listed items named by localization keys (`title=<namespace>:<key>`), their pictures given by path
  (`pictures=`), and a listed catalog that only adds (no `remove` line).
- Unreal kit: a map from a virtual texture whose tiles are not packed (Unreal 5), read from its file as they are.
- Unreal kit: an each line's condition may ask another object (`Class>Function`) for a count, held while below a number (`<10`), with `{pawn}` the player's character: a stock kept topped up; `0<120` tops up only what is carried.
- Unreal kit: a map place of the manifest's own, clicked twice, sets the character down on the floor under it once the ground is in, rather than letting it fall from the data's altitude (a shelter's is its volume's middle).
- Unreal kit: an each line's argument may be a number kept natively in the character (`{pawn>+0x230>+0x44}`: the item worn).
- Unreal kit: the overlay names an item the engine does not describe, by its number in the game's own table of texts (`title +0x2B8>...@0x1234560/32`), and `+held` leaves out the chests that hold nothing; `named` takes such a path too, with several names (`Ann|Bob`).
- Unreal kit: a choice of factors in a table of the executable may go through lists (`...0x8>0x18[0x4=1,5/96].0x8[/48].0x0:i32`), and multiply ints.
- Every kit with a game speed: Pause while the menu is open, a switch of the World page (off at first): the game stopped for as long as the menu is open.
- Overlay: what two lines find is marked once, by the first of them (a boss among the enemies).
- REDengine 3 kit: the marker the player placed on the game's map, on the overlay with its distance (`map pins ... placed=`), and a switch that follows the game's own state (`switch ... state=<path>&<bits>`): a command that flips is no longer sent when the save already holds it.
- Unreal kit: a mark may keep only what has a value of its own in a field (`mark ... own ChiefName`): bosses apart from the enemies.
- Unreal kit: a mark's `tagged` also reads a single name (a gameplay tag), and takes several names separated by `|`.
- REDengine 3 kit: the game's own speed is given back by taking the menu's time scale off (`speed ... / <Method>(<name>)`), no longer by one of 1 left over the game's slow motion.
- REDengine 3 kit: a switch may give its on command again every few seconds (`switch ... +again`), for a state the game itself undoes.
- REDengine 4 kit: a mark may keep only what a getter tells (`mark ... if IsBoss`).
- CryEngine kit: a button that takes the character to a place its Lua gives (`button world ... +place`); Back to the last point returns.
- CryEngine kit: a choice of factors may run a Lua with the factor (`choice ... +lua`), for what no parameter of the game tells.
- Unreal kit: the map's marker may be one of the map's own places, found by the ids of the player's (`map marker <class> at=0x2A0[/16].0x4=0x240[/64].0x8>0x8:0x20`), and Go to the map marker waits for a ground not loaded yet instead of leaving the character under it.
- Unreal kit: a button may write a number once in named entries of a table kept out of reflection (`button "Unlock travel" StoryManager 0xD8[NorthGuide,SouthGuide/32].0xC:i8 1`).
- Unreal kit: a choice on a table of the executable may take some of its entries only (`exe 0x1234560[35,84-149/24]...`): the player's weapons, not the others'.
- Unreal kit: a choice of factors may go down to 0, and multiply half floats in a table of the game's executable (`exe 0x...[/24].0x8>0x80:half`), offered only on the build the manifest names.
- Unreal kit: a value may be held as a flag (`hold ... flag =4`): only those bits set, the field's others left to the game.
- Unreal kit: a listed catalog's items show numbers too (weight, price), given by the manifest (`detail Weight Bread=0.2,Medkit=0.1`).
- Unreal kit: an each line may call another function when its switch goes off (`off=<function>`).
- Unreal kit: a summoner's words `{x}`, `{y}`, `{z}` and `{facing}`, for a function taking the place and the facing as numbers.
- pwcheck: a manifest's `include <file>` lines (generated lines kept in a file of their own) read in place, as the creator tools seal them.
- Unreal kit: map places given by their world location (`map place "<label>" at=<x>,<y>,<z>`), for a game whose places are in no DataTable; clicked twice, the character goes there. With `map pins inline` and `type=`, the map's pins written the same way, each of its `map pin` line's kind; with `state=saves:<folder>` and `id=`, a pin is shown only while the newest save there holds its spawn (taken ones gone).
- Unreal kit: a held number with `+clear` does not give back what the field held before (bleeding, radiation), and a choice of amounts whose first is 1 reads ×1.5, not +1.5.

### Changed

- Unreal kit: the map's page is always named Map, so that it stays at its place among the tabs; a `worldmap` line's label names that map in the choice between several.
- Log: the menu's key pressed while another program is in front names that window's class, no longer its title (a report carries the log's end, and a title may be private).

### Fixed

- Unreal kit: with the overlay on, or the field of view changed, every switch let its value go for up to 2.5 s out of 3 in a game of many objects (invincible, one could die of a fall): the player was looked for anew each time among all the game's objects.
- Unreal kit: a switch turned off just as the game rebuilt what holds its value no longer writes the old number where the value was before.
- Unreal kit: a summon, or the first use of a game command after a load, no longer makes the switches let their values go meanwhile (1.6 s at each summon in a game of many objects).
- Unreal kit: a creature's title on the Summon page is shown in the player's language when the game's translations have it.
- Unreal kit: "Kill nearby enemies" is no longer offered in a game that cannot tell who is an enemy (it killed no one).
- Unreal kit: super damage on characters whose health is kept on themselves spares the player.
- Unreal kit: a game whose object table has all its chunks allocated from the start is read.
- Unreal kit: flying and the free camera follow the game's own keys (jump to rise, crouch to sink) in a game whose movement is one locomotion action, and take its letters as the keys that type them when the manifest says so (`movekeys typed`).
- A shortcut given to an amount row (gold to add) is kept from one launch to the next, as a switch's or an action's.
- A failed save of the settings no longer ends the game when the Windows user's folder is named in another script than the system's own.
- An item page's buttons are in capitals whole in every Latin language (HINZUFÜGEN, AÑADIR), accented letters too.
- Unreal kit: the overlay, the Summon page and the shown values no longer stay silent for the session when the game was busy at the moment its functions are first hooked; what was asked meanwhile is done once they are.
- REDengine 4 kit: an address file written another way than expected is said in the log instead of ending the game at its start.
- Unreal kit: a character lost while the free camera is on (a death, another party member taken) gives the keyboard and mouse back to the game at once; they stayed held once the camera was turned off. The view goes back to the character of now, never to one that is gone, and a character left while flying lands.
- REDengine 4 kit: back at the title screen with the free camera on, the keyboard and mouse are given back.
- Memory kit: the Map tab's pictures are kept within a fixed amount of graphics memory, as in the other kits, and the names of its places are read from the game once instead of at each look.
- Map tab: the kinds' names follow the menu's language when it is changed during a session, in every kit; a damaged map file leaves its tile empty instead of ending the game.
- SDK: a null label given to `text` or `info`, or a null function given to a grid, is taken as empty, as the other rows' are.

## [0.9.5] - 2026-12-21

### Added

- World page: the time of day, the weather and the season are each one choice instead of a button per option (a button's `pick=` in every engine's manifest); the option is applied once the choice stays on it a moment or the menu closes, never one gone past on the way.
- CryEngine kit: a Free camera and Fly on the World page (`freecamera` and `fly` lines), moved with the player's own movement keys as the game binds them, on any keyboard layout.
- Overlay: a **Minimap** — the game's own map (the Map tab's tiles and places, its filters) in a screen corner, centred on the character and following it, with a zoom (×1 shows about 200 m across, the same ground in every game; ×0.5 and ×2) and the enemies as red dots. Shown for every game that has a Map tab, hidden where the character is on none of its maps.
- SDK: `drawImage` takes a game texture in an overlay's draw too (the menu closed), not only in a drawing page's.

### Changed

- Overlay: one set of rules for every game. Nothing of it shows or sounds before a save is loaded, at the title screen or over the game's menus; Unreal games had their own rules (the minimap could show before the game's main menu). Their enemies' marks are red there too.
- Overlay: the radar and the minimap are one **"Radar / minimap"** choice now (none, radar, or minimap — they show the same surroundings, so one at a time), in the screen corner you pick, both from the same lines and range, and both work with the full overlay off. Off by default, no cost until turned on.

## [0.9.4] - 2026-12-18

### Security

- Player modules: more thorough checks before a sealed support is opened, so it is harder to read one out of a running module.

## [0.9.3] - 2026-12-17

### Added

- CryEngine kit: `switch ... +object <class> <hex>=<n>`, a number of one of the engine's own objects held while on (a table emptied).
- Memory kit: `patch ... +fullwidth`, for a game whose black bands are removed: the overlay follows the wider picture.
- Memory kit: `characters ... posture=`, a thinner bar under an enemy's health on the overlay: what is left before it staggers.
- Memory kit: `patch world ... +menuopen`, written only while the menu is open (a pause); `choice ... events=`, how long animation events last; `raise ... bit:<n>@<hex>=`, one bit of every row; choice lines of one label make one choice.
- Memory kit: `title <place>`, the game's title screen told to the menu, which shows Pausewand's logo there.
- Unreal kit: `each ... amounts=0,100,200`, a choice giving a function the amount chosen; names by pattern in `set` and `choice` lines (`AnimMontage:Hero_*_A**`); `scale ... times own=<value>` for a field the game sets to other values for a moment.
- REDengine 4 kit: `each=<word>,<word>` on a hold or a held choice, its calls for each word: one line for the weapon of each hand.
- Unreal kit, listed items: for a game that keeps its items in a database, the manifest lists their ids by kind (`catalog +kind`); their names and descriptions come from the game's own function (`catalog ... title=... describe=...`), their pictures from its table, how many are carried from its count (`carried <class> <function> ...`). `text:{id}` and `-{count}` in the calls.
- Unreal kit: a map drawn from a virtual texture (`worldmap ... chunk:<id>`) and places kept in a SQLite database (`map pins sqlite:...`, `map pin ... types=<tables> names=... travel=...`), both read from the game's own files, never encrypted ones.
- Unreal kit, maps: a building by floors, the one the character stands on shown (`worldmap ... floors=...`, `{floor}` in the path); the places of a database with the state of each, asked of the game or read in the player's save (`map pins sqlite:... state=... slots=... done=... known=...`): what is done leaves the map and counts in its kind's progress, what is not found yet can be hidden.
- Unreal kit, summons: creatures made by the game's own id (`text:{row}`, `{world}` in the summoner's words), named by a function of the game (`summoner table ... <Class.Function>`), their picture from another row (`row Wolf=WolfPicture`).
- Unreal kit, maps: virtual textures made of BC1 blocks are read too; `map pin ... state=none` for places the game keeps no state of (shops): always shown, not counted; `map pins same` for another map of the same world.
- Unreal kit, maps: a town's own map inside the world's, shown when the character is there; the regions of a game that outlines them with splines (`map regions outlines:<class> key=... names=...`).
- Unreal kit: `each <label> <class>>` calls a library's function again and again (a stock kept full), and a choice's field may be in a named entry of a table the game keeps out of reflection (`0xD8[Backpack/32].0xC:i32`).

### Changed

- `Pausewand.log`: with a sealed pack, the game's own names are written as short codes and its addresses left out. What was found, what failed and why stay readable; a plain manifest's log is as before.

### Fixed

- Unreal kit: pictures, maps and tables are loaded in the background. The game was made to wait for each load, and one asked while it was making an object froze it for good.
- Unreal kit: item and creature pictures load when their page is open, those on screen first; they were all loaded as a save came in, hundreds at once, each slowing the others. SDK 1.10: `tilesShown`, the tiles of a grid the player sees.
- Unreal kit: the map's tiles are asked of the game together, on a thread of their own; they came one after the other, behind all the menu does for its options.
- Unreal kit: the free camera fills a wide screen; it showed black bars at the sides, keeping 16:9.
- Unreal kit: the free camera and flying find the keys of a game whose axes are named `Move_X` and `Move_Y`, take its jump key to go up, and read letters by their place on the keyboard when the manifest says so (`movekeys inputsettings +byplace`).
- Unreal kit: a map tile the game is slow to make (in the background, or streaming a world) is waited for up to a minute; it was given up after a second and a half and stayed grey until the next start.
- Unreal kit: an object attached to another (a chest placed in a camp) is marked where it is: its place relative to its parent was read as the world's, so it was never near.

## [0.9.2] - 2026-12-15

### Added

- Games started through me3 (ModEngine 3): the menu reads the mod's files in place of the game's (memory kit: pictures, maps, treasures, characters), and can be one of its DLLs. With online play on, or the Seamless Coop mod loaded, it stays off, as with an anti-cheat.
- Memory kit: `foes summon` takes several ashes (the first the game has) and scales the health a boss starts at (`life=...:<row>:<n>`), for mods that change them; zlib files are read; the colour tags of the game's texts are left out.
- REDengine 4 kit: a Map tab (`worldmap`, `map mesh`, `map blocks`, `map pins`, `map pin`): the city drawn from above from the model of the game's own map screen, the fast travel points the player knows, the points of interest by kinds with their progress, the route guided in the game.
- CryEngine and REDengine 3 kits: the Map tab's route is guided in the game, as in the other kits: the overlay points to its next stop with the distance, also with the overlay off or a route kept from before, and the stop leaves once reached.
- CryEngine and REDengine 3 kits: `map pins` and `map pin` lines after the worldmap lines: the game's other map places, read in its files, shown by kinds in the filters. REDengine 3: those done leave the map and count in their kind's progress, and the map can hide what the player does not know yet.
- REDengine 4 kit: `button ... +place`: a button that moves the character to the place its calls give, Back to the last point returning from it.
- CryEngine kit: a `map states` line after the map pins line: which places the player knows, so that the map can hide the others.
- CryEngine kit: `map things` lines after the worldmap lines: things the game itself lists in its level (its chests), on the map with their progress.
- CryEngine kit: a worldmap line's `places=` and `texts=` take several files, a name ending in `*` standing for every one starting so.
- Unreal kit: `map regions <class>.<function> table=<DataTable> text=<text field>` after a worldmap line: each place's region asked of the game (a few dozen a second), named by the table's row in the game's language: on the cards, the search and the region's progress chip. With `visited=<function>`, the places of regions the player has not been to yet count as not uncovered: the map's "Hide what is not uncovered yet" hides them.
- Unreal kit: `map pins` and `map pin` lines after a worldmap line: the game's own map pins (a DataTable's places and types) shown by kinds, each with its icon; taken once the game says them done, uncovered once it shows them, their state asked of the game every 10 seconds.
- Unreal kit: the Map tab's route guided in game (the overlay's goal, with the overlay off too, reached by the character), and `mark ... +map` lines: the things met (a chest, an item, a flower) remembered by layer in the player's store and shown on the map with their kind's icon, used up or not (its progress), as the character goes. A path's `_` finds a blueprint field with a space in its name too ("Item ID"). Mark lines' `loot <path> <table>` and `lootitem <path>`: what an object holds names and pictures it (a chest by its first item, through its loot table's row), on the overlay and the map; `lootmoney <path> <name>` names one holding money only. Each Unreal map a region of its own (its progress chip). A thing's map kind: the first +map line it passes, used up the first whose named and tagged conditions it passes.
- Map tab: a layer picker at the top left, the layers listed to choose one directly (the character's marked); Tab still changes it.

### Changed

- Unreal kit, items by name: the catalog line names the row's field holding the item's id (`catalog ItemRow ItemId ItemName`). The `ids` line, which guessed it by the item's picture, is no longer read: it left out many items.
- CryEngine kit: the map shows where the character is even while the world's time stands still (a quest's scene).
- Manifests: in every kit, a creature to summon is a `summon` line and the way the game summons a `summoner` line: REDengine 3's and CryEngine's `creature` are `summon`, REDengine 3's `summon <command>` is `summoner`, REDengine 4's `summon`, `summoncharacter` and `summonrow` are `summoner`, `summoner character` and `summon`, the memory kit's `summon`, `summonkeep` and `unsummon` are `summoner`, `summoner keep` and `summoner remove`, its `foesummon` and `foepictures` are `foes summon` and `foes pictures`, the Unreal kit's `summontable` and `unsummon` are `summoner table` and `summoner remove`.
- Manifests (memory kit): the map's frames are `map frames <Table> ...`, as the Unreal kit's map lines; `mapframes` is no longer read.
- Manifests (REDengine 3 kit): items left out by a tag are `exclude <tag>`, as in the Unreal kit; `hide` is no longer read.
- Manifests (memory kit): the free camera's lines are `freecamera move|actions|hold <place> ...`; `freecameramove`, `freecameraactions` and `freecamerahold` are no longer read.
- Manifests: a regeneration is `hold <label> regen=<percents> ...` in every kit (the Unreal kit's trailing `regen <percent>...` and the memory kit's `regen` line are no longer read); the memory kit's `holdmax` is `hold <label> max=<hex> count=<n> <place>`.
- Manifests: conditions say `if` or `unless`: the Unreal kit's `each ... when [not]` and the memory kit's `summonkeep ... while` are no longer read (an `each` line holding `when` is refused rather than read as an argument).
- Manifests (Unreal kit): a row goes on the World page by `world` right after its kind, on its lines (`set world "Travel from anywhere" ...`), as every other kit says it; the `world <rows>` line is no longer read.
- Manifests: a choice of factors is one kind in every engine, `choice <label> factors=<1,2,5> ...`: the memory kit's and REDengine 3's `multiplier`, REDengine 3's `factor` (now `choice ... factors=... base=...`), CryEngine's `parammultiplier` and the Unreal kit's `choice ... times` are no longer read.
- Manifests: the map's lines are one kind, `map <aspect>`, with named options: `map places`, `map place`, `map travel`, `map project`, `map label`, `map marker` (and the new `map regions`, `map pins`, `map pin`) replace `mapplaces`, `mapplace`, `maptravel`, `mapproject`, `maplabel` and `marker`, which are no longer read. A value or a label with spaces is quoted (`field="Trigger ID"`).
- Unreal kit, things on the map: an actor made while playing (a body's loot bag, its name's number near an int's top) is never remembered, those saved by an older version left out.

### Fixed

- Unreal kit, Map: tiles no longer turn blurred, vanish or stay blurred: the engine streams a map texture's detail again and again; each tile keeps the most detailed picture seen. A texture's detail is asked only of what is truly a Direct3D texture: a pointer read before the engine made it could crash the game.

## [0.9.1] - 2026-12-14

### Added

- Memory kit: `foes` and `foesummon` lines, the bosses and enemies the map files place on the Summon page, in their groups, named by the game; summoned through a spirit's own summon with their own AI, hostile, or allies with the World page's switch (a spirit's ash always its own, a friend); `foepictures` lines, a foe shown with the icon of a game item showing it (its spirit's ash, its remembrance). While they are read, the Summon page shows its spirits with a loading line.

## [0.9.0] - 2026-12-14

### Added

- Menu scripts (creator tools): `@x,y` points the menu's pointer at a pixel of the game's screen, `@x,y!` clicks there (a map's places), `@x,y?` right-clicks there, `@x,y[` and `@x,y]` press and let go the left button (a drag), held until the real mouse moves.
- Map tab, a route: a place right-clicked is a stop (a numbered pin, a line from the character through the stops, a card line saying it), right-clicked again or on its pin taken off, the whole cleared from a button at the top left; kept per game. With the kit's guide (`Source::guide`, the memory kit's so far), the overlay guides to the first stop even when it is off: its pin ringed in orange in view, else an arrow of its own (a disc, a bold arrowhead, the distance), the stop taken off once reached and the next one named.
- Memory kit: `camera ... widest=16:9`, the game's picture never wider: on a wider screen the overlay keeps its arrows inside the picture, not in the black bands.
- Memory kit: `items ... mapicon=<name>`, the group's things drawn on the Map tab with that icon; seven new drawn icons for markers and places: `bottle`, `drop`, `stone`, `rune`, `key`, `spirit`, `scroll`.
- Map tab: a kind may count its progress (`Kind::progress`, a place `taken`: never drawn, counted): the filters say "taken/all" for it and its family.
- Map tab: a place's region (`Place::region`) on its card, and a chip at the top left naming the region under the map's middle with its progress ("taken/all"). Memory kit: `mark ... +table region=<hex>:<category>`, the region each row lies in; every other place takes the nearest row's (in a dungeon, one of that dungeon).
- SDK 1.9: `canvasText`, what the player types on a drawing page (UTF-8, their layout; `typing` makes + and - typed), and `PW_NAV_ERASE` (Backspace: on a drawing page the page's own, no longer Back; Esc still leaves it). Map tab: a search, letters typed look for places by name on the layer shown (without case or accents), a list of names with their count and region; Enter or a click goes to the nearest one.
- Map tab: layers only shown while the character is on them (`Layer::onlyThere`, Tab passes them) and a layer's first zoom (`Layer::zoom`); on such a layer, a World / its name switch at the top left (Tab too), the world's view centred on the character there. Memory kit: a dungeon's plan, a layer past the worldmap lines' shown while the character is in a dungeon: its places seen from above in its own frame, the character among them, named after its site of grace; no teleport there (the game takes a place written in a dungeon for the open world's tile).
- SDK 1.8: drawing pages (`canvasPage`), whose whole content a module draws, a map for instance, with `drawImage` (a game texture or a picture from the module's own pixels, `picture`) `canvasPointer` (the pointer, its clicks, the left button held for a drag, and the wheel) `drawLoading` (the menu's own loading view) and `forgetPicture` (a picture given back, its memory freed); the keys pressed on the page (arrows, Enter, Space, Tab, + and -) go to the module. An example, `examples/map_page`.
- Memory kit: `worldmap` lines, a Map page drawing the game's own map from its archives, as much of it as the player has uncovered, with the character and the sites of grace on it, named when pointed at, a place clicked twice gone to; `+table` marks' `name=` (a text id in a text category); several worldmap lines as layers of one Map tab (`only=`), and `mapframes` lines turning a dungeon's places into the map's frame; the coarser levels' tiles beyond the map left out; `treasurefiles` lines (and the treasures line's `position=`), every map's treasures read from the archives and shown on the map until taken, named after their lot's first item (`names=`); the map's places by kind (a kit's kinds: their colour, a legend whose lines hide or show them, the kinds on the layer only; travel points drawn larger and outlined; a catch-all treasure mark's treasures by their item's items line); a place's name on a dark plate. Places as icons (the Overlay's), gathered by kind into a counted icon when close on screen, every kind into one bag zoomed out (travel points apart, on top); a group clicked zooms in on it; the wheel zooms toward the pointer. The filters: a button (how many kinds hidden) opening a panel (Space too): all, none, travel only; the kinds by family, a family checked or folded as a whole; what is hidden kept per game. Zoomed in, a place alone shows its own picture (an item's, from the Add items page's), and pointed at, a card: its picture, name, kind, and whether a double click takes you there. The character an arrowhead the way it last moved; the keys in a line at the bottom. A spoiler-free filter: only the places the player's map shows already (Source::uncovers; the memory kit's: a tile its pieces draw).
- Unreal kit: `worldmap` lines (a layer each), the same Map tab for Unreal games: the game's own map pictures (one texture or a grid of them) loaded through the engine, the character on them; a place clicked twice reached with the character held in the air (no gravity) while its ground streams in; `mapplaces` and `mapplace` lines (`mapplace *`: every row not named; `mapplaces`' third word, the rows' names read from the game in its language), its places from a DataTable's rows, gone to by a double click; `maptravel`, the game's own travel there (an actor spawned with the row's name, which loads the place first); `mapproject`, the character placed on the map by the game's own projection (a map drawn out of true); `maplabel`, a layer named as the game names it.
- CryEngine kit: `worldmap` lines, the Map tab for CryEngine games: the map's tiles read from the game's paks, placed by an affine (a map turned from the world's axes), numbered from `first=` (a region whose tile 0 is an inset), the level's fast travel points on it, named in the game's language, gone to by a double click.
- REDengine 3 kit: `worldmap` lines, the Map tab for REDengine 3 games: each world's map tiles read from the texture cache, the character on them, a layer per world; with `pins`, the world's fast travel points read from its map pins, named in the game's language, gone to by a double click.

### Fixed

- The menu no longer keeps a game from starting where the d3d12.dll in place lacks two functions under the numbers the menu asked for (Windows' "Ordinal Not Found"): it asks for them by name, once the game has loaded d3d12.dll.

## [0.8.0] - 2026-12-13

### Added

- Pausewand stays off in a game that loads an anti-cheat into its process (Easy Anti-Cheat, BattlEye, EA anticheat), looked at when it starts (then nothing is hooked) and again once the game draws (then no menu and no module start; the drawing hook made before stays until the game closes): such a game can be online, and Pausewand is for single-player play only. The log says which.
- Memory kit (`memory_values`, [memory manifests](docs/memory.md)): a game with no names to read gets its menu from values found by signatures in its executable, then followed through pointers: `base`, `hold`, `multiplier`, `show` and `amount` lines, `raise` for a switch raising a field of a whole table (an item's most carried;  lines of one label make one switch over several tables), or lowering it with `+lower` (prices, weights), over bytes, 16 bits, ints or floats; `multiplier` over a table's fields too (the runes each foe gives, the damage of every attack), or only the rows another table names with `from=` (the effects of the consumables), and `position` with `area` (and `located` when they are in another frame) for the World page's saved positions; `messages`, `params`, `items` and `give` for an Add items page read from the game's own tables and texts in memory (with each item's weight and value beside its tile), and `inventory` with `inventorycount` for an Inventory page (`storage` with `storagecount` tell a give the game refused from one it took); `freecamera`, `freecameramove`, `freecameraactions` and `freecamerahold` for a Free camera turned with the game's own camera and moved by its own movement input and action requests (the player's keys: up, down, faster); `camera`, `characters` and `mark` for the Overlay page's markers over the characters around the player (health bars, threat alert, radar, their names; `+named` and `+unnamed` apart, filters with `!=`), and `assets` with `mark +asset` for the objects placed on the maps (chests, map steles), `mark +table` for places a table lists (the sites of grace, a flame icon), `treasures` and `eventflags` with `mark +treasure` for the treasures not taken yet (the items lying on the ground, the chests not opened; filtered by their lot: equipment), `kill` for Kill nearby enemies, `fov` for the Field of view over a table of camera settings; `overlayhide` keeping the overlay off the game's map and menus; `patch` for a switch writing bytes into the game's code while on (its own given back when off; `patch pausewand` on the Pausewand page: skip the game's logos); `write` for a button writing numbers once (the hour of the day), and `hold world` for a switch on the World page, `hold ... bit:0,1` for several bits of one byte; `holdmax` for a switch keeping ints in a row at their most (gauges kept full); `regen` for a choice raising an int toward its most each second (health coming back); `flags` for buttons setting event flags through the game's function; `talk` for buttons sending the game a talk event (the chest opened anywhere; `talkhandle` and `+player` for those the player's talk needs, selling); `amount ... with` adding the same amount to a second int (a level); `summon`, `summonkeep` and `unsummon` for a Summon page writing the game's own request (kept after the game's function that would undo it); `tick` runs the gives on the game's own thread (one it has not taken within 5 seconds is dropped, never given to a later save); `archives`, `pictures` and `icon=` show the items' pictures, read from the game's own archives.

### Changed

- Summon page: where the game makes the creatures seconds after the call, a notice says when they are there.
- Unreal kit: a `{rows:...}` argument ending in `@<start>` calls the function only for the rows whose name starts so (a glossary's creatures).
- Unreal kit: a `scale` line ending in `less` scales what a reduction lets through by the factor chosen (×0.25 damage taken, the armor's own reduction kept).
- Unreal kit: `detail` lines also show with a catalog of named rows, read from the row (an item's sell price).
- Unreal kit: `button <label> wait <milliseconds>` between a button's lines runs the next ones that much later (a game's save gathered, then written to a slot).
- RED3 kit: a `hold` line's path may end in `<name>:<hex>`, a value inside the array a property holds, or `<name>@<size>[<at>=<n>]:<hex>`, inside the item picked by a field (a stat by its type).
- CryEngine kit: the Summon page's creatures face the player as they appear (made facing the way he looks, they had their back to him and did not see him).
- Sealed packs are sealed for one version of the menu: a pack opens with the menu it was made for only, and each new
  menu needs its packs sealed again (`pwpack` seals for the menu it is built with), so that a copied pack goes stale.

### Fixed

- The descriptions the menu gives a held switch with none of its own ("Kept while on, after each load too") are
  translated; they showed in English.
- REDengine 3: a `hold` switch turned on while the game already had its value gives the game's own back when turned off, once the game changed it meanwhile (it was kept at the held value).

## [0.7.1] - 2026-12-11

### Added

- Themes: `text.scale` makes running text larger (0.8 to 1.5 times), for a narrow or small font.
- Unreal: `set` and `choice ... times` reach a field through arrays and maps (`Sets[].Items[].MostHeld`, `Overrides{}.Limit`), and `where <field>=<names>` keeps to the elements whose object, name or gameplay tag there (or map key, `where key=`) is one of them: a store's coins among its stock. A path may end on the elements themselves (`Cooldowns{}`, a map of numbers), and `where key=` reads text keys too.
- Unreal: `literal` changes a float constant too (a number in place of true or false: a timer's time), and `with <text>` keeps to the calls that also pass that text (the timer's function name).

## [0.7.0] - 2026-12-10

### Added

- CryEngine: `crosshair <label> <Lua>`, a switch drawing a dot at the screen's centre while the Lua is true (a bow drawn).
- CryEngine: `timerhold`, a switch keeping native timed effects (a potion's) from running out: a static pointer to their manager, its map's offsets, the owner's id from Lua.
- REDengine 4: `set` writes handle properties too (a command's target), and a Variant names a handle type the registry does not (`whandle:gameObject:player`).
- REDengine 4: `$name = New(<Class>)`, an object made and kept for a row's next calls (set up, then handed on).
- REDengine 3: `holdeach <label> <array> [if <bool>] <field>=<field>`, a switch keeping a float property of each object of an array at another of its own (an effect's time left at its duration).
- Unreal: `tag <label> <class> <gameplay tags>`, a switch giving the game's gameplay tags to the character as loose tags while on (a debug state the game reads). Call arguments take `tags:<tag>[,<tag>]` for a gameplay tag container.
- Unreal: a `+grant` effect given by its path (`/Game/.../GE_X.GE_X_C`) is loaded while its switch is on: a debug effect the game never loads by itself.
- CryEngine and Unreal: `currency <word>` names the money: *Groschen to add*, *Added 50 groschen*, in place of gold.

- `Pausewand.ini`'s `[keys] menu=F8` (or `Ctrl+F8`, `Page Up`, `Alt+M`...): another key opens the menu in place of Insert, for a player whose Insert is kept by another program. Any case, modifiers in any order; a key that types needs Ctrl or Alt; the key is no row's shortcut. The close reminder names it; the log says which key it read.
- Unreal: objects made from a template a `set` line changed (a class's default object, a blueprint's component template) get the template's own value back when the switch goes off, not the one set; degrees, factors and fields by offset skip those templates, as they skipped default objects.

- REDengine 3: `factor [world] <label> base=<number> [+divide] <factors> <command>`, a choice of factors running a console command with `{value}`, the game's own value times the factor chosen (or divided by it), given again after each load.
- Unreal: `set` and `choice ... times` lines write double fields too (a game's combat settings kept as doubles).
- CryEngine: `switch [world] <label> +console <on command> / <off command>`, a switch running the game's console commands with the engine's dev mode on (cheat-protected settings); `parammultiplier` factors may go down to 0 (no key divided).
- Sections on list pages: a manifest's `section <title> <row text>...` lines (every kit) group a page's rows under
  headings the player opens and closes (Enter, a click, Right and Left; Left on a row closes its section, except on a
  slider or a choice). Inside a section, values come first, then sliders and choices, then buttons, then switches. A heading shows how many rows it holds and how many of its switches are on; rows no section
  names go under "Other"; a page without section lines is drawn as before. Which sections are closed is kept with the
  player's settings. The Pausewand page: "One section open at a time".
- SDK 1.7: `section`, through which a module files a page's rows under a section.
- Themes: how section headings are drawn: `section.style` (card, the default; band, rule, tab or plate), `section.fill`,
  `section.text`, `section.count`, `section.accent` and `section.marker` (none, bar, diamond, ring or square, and its
  color). The focused heading keeps the theme's focus mark.
- Choices of factors that grow (`1,1.5,2,3,5`) rather than evenly: an Unreal manifest's `scale` line takes a list of
  factors in place of its range; its `choice <label> <factors> <class> <field> times` lines give the fields of every
  object of a class their own value times the factor chosen; a REDengine 4 manifest's
  `choice [world] <label> <options> <on calls> / <off calls>` runs its calls with `{factor}`, `{bonus}` (the factor
  less 1), `{inverse}` (1 / the factor: a time where smaller is faster) or `{amount}` (options `+0,50,100`), again after
  each load; with `+hold [every=<ms>]`, its calls run again and again as a hold's while an option past the first is chosen.

### Fixed

- Unreal: a `scale` whose lowest factor plus its offset is below 0 is refused when read (a damage amplification slider from 0 dealt less than the game's own damage); a REDengine 4 choice's `{bonus}` takes factors of 1 at least, for the same reason.
- REDengine 4: nothing is given to the game (a switch, a choice, its speed) before its title line says the title screen is left: a game speed kept from the last session, given on the pre-game screens, crashed the game at start.

### Changed

- A notice stays as long as it takes to read: 4 seconds, up to 10 for a long one (a game updated since its menu was made: 8).

## [0.6.4] - 2026-12-09

### Added

- Themes: effects on the menu's background and focus, each off unless named: `panel.gradient`, `backdrop` (a
  picture behind the whole menu: `backdrop.opacity`, `backdrop.fit` cover, tile or right), `ornament` (corner
  ornaments, `ornament.size`), `vignette`, `scanlines`, `frame.inner`, `shadow`, `title.glow`, `focus.style` (outline,
  bar, bracket or fill) and `focus.pulse`.
- Themes: `brand`, a picture in place of the mark left of the menu's name (the game's own icon).

### Changed

- D3D12: the menu's picture is read by the composite through a descriptor heap of its own, made again whenever the
  drawing resumes (the menu opening, a banner, the overlay after a load), the old one freed once the GPU is past it: in a CryEngine RPG, Pausewand drawn before the game's loading was over (its title screen, a notice) left
  the menu invisible for the session; it now shows (the known issue below, resolved).
- A game that holds the menu's drawing while it loads (a CryEngine manifest's `holddrawing playing`): the
  menu's key pressed meanwhile is kept, and the menu opens as soon as it can be drawn (pressed again, it no longer
  will; at the title screen, where the menu does not open, it is forgotten); it was silently lost. Every frame's drawing and every resize now go one at a time, whatever thread presents,
  and the log says which thread presents when it changes.
- The pinned options are drawn on the theme's panel, as the banner is: a nearly clear card no longer turns white
  under their white text.
- Pausewand's logo at the title screen fades in and out instead of appearing and vanishing at once.

## [0.6.3] - 2026-12-09

### Added

- Unreal manifests: a `set` line's field may be quoted, for a blueprint's field whose name has spaces.
- REDengine 4 manifests: an argument `new <Class>` makes an object of that class for the call (an event to queue on an
  entity), given back after it; an entity id may be given as its whole number. `inmenu <calls>`: true while one of
  the game's menus shows over play (its stash), the overlay hidden then as in its pauses.
- Unreal manifests: a `hold` line ending in `regen <percent>` raises its field toward its max by that percent of it
  each second (a health regeneration), rather than holding it there; several percents make the row a choice (Off,
  "1% a second"...); with `by <function> <arguments>`, through the game's own function, once a second, `{amount}` the
  health due. Lines of one label share the choice. A max may be two fields multiplied (`<field>*<field>`: segments
  times each one's size).
- Unreal manifests: an `each` line may end in `near <metres>` (only the objects that close to the character, the
  others once it comes close) and its `when` may name a Bool field of the object.
- SDK 1.6: `holdDrawing`, through which a module keeps the menu from drawing anything (and from opening) for a while.
  CryEngine manifests: `holddrawing playing`, nothing drawn until the save's `playing` line is true, for a game where
  Pausewand's first drawing before then leaves it unseen for the session (the known issue below); such a game shows
  no logo at its title screen, and the Pausewand page no "Logo at the title screen".
- Diagnostics: Pausewand.ini's `[debug] clear=1` (the menu's picture cleared to a faint magenta, and read back once in
  the log) and `[debug] d3d12=2` (D3D12's debug layer with GPU-based validation).
- At a game's title screen, menu closed, Pausewand's logo shows in the screen's top right corner, so that the player
  sees the menu is there before loading a game (the Pausewand page's "Logo at the title screen" hides it); the menu
  does not open there, nor do the rows' shortcuts work (a notice says to load a save first).
  SDK 1.6: `atTitle`, through which a module says the game is at its title screen. Unreal manifests: `title <world>`,
  the title screen's map, read from the engine's game viewport; REDengine 3 manifests: `title <condition>...`;
  REDengine 4 manifests: `title <calls>` (a native function of a class that is no game system, such as
  `inkMenuScenario.GetSystemRequestsHandler`, runs on a stand-in object, as Cyber Engine Tweaks does); CryEngine
  manifests: `title <Lua>`.
- Unreal manifests: `tablescale` lines, a choice of factors multiplying an int or float field of every row of a
  DataTable (the experience its rows give); lines of one label share the choice.
- REDengine 3 manifests: a `hold` line holds an int (`int:<n>`) or a float (`float:<x>`) too, and several properties
  under one switch; `multiplier` lines, a choice of factors multiplying float properties.
- CryEngine manifests: `parammultiplier` lines, a choice of factors multiplying the engine's RPG parameters (a `/` key
  divided).
- Unreal manifests: a `scale` line ending in `times` holds its field at the game's own value times the factor chosen, so that
  a multiplier the character's skills raise keeps their bonus.

### Changed

- Unreal manifests: scale and tilt lines show a choice of factors ("×1", "×2"...), as the other kits'
  multipliers do, instead of a slider, among the page's switches; a scale line ending in `slider` keeps its slider.
- A choice row stops at its first and last option with Left and Right, as a slider does (a held key no longer jumps
  from ×1 to ×20); Enter and a click still go round through every option, a right click steps back.
- A manifest's choice of factors has at most 100 options: a longer one is refused when the manifest is read (a
  `slider` scale line has no such limit).

### Fixed

- The menu's key (and the free camera's) works when the window in front is the game's top-level window holding the one
  it draws into, or another window of the game: only the drawn window itself counted, and Insert could do nothing
  (GitHub issue #3). The log now says when the menu opens and closes, and once when Insert is pressed while another
  program is in front, naming it.
- REDengine 4: the TweakDB (item and character lists) found when the game's address file no longer names its getter,
  through the call that loads it; a list's read error said once in the log, not again at each retry.
- CryEngine and REDengine manifests: a `describe` line's text quoted whole is read without its quotes, as in Unreal
  manifests (the row showed them, and its translation was not found).
- Unreal games: going back to the title screen while the item pictures were still loading (the first minute of a
  game) could freeze the game. The pictures, and every asset the menu loads, now wait for the world to stay the same
  for a few seconds.

## [0.6.2] - 2026-12-08

### Added

- REDengine 4 manifests: the kit's own `get` reads an object's property (`$ft = $defs.get(FastTRavelSystem)`), and a
  `Variant` argument is written `<Type>:<value>` (`TweakDBID:FastTravelPoints.x`).

## [0.6.1] - 2026-12-08

### Fixed

- Unreal games: a game that froze as the item pictures began to load (0.6.0). A call of the game's functions runs again
  at the game's next one, as before 0.6.0, not held back until the game is between two of its calls: a blocking load
  run there waited forever. It still checks, right before it runs, that its object is alive.

### Changed

- Unreal games: the module's calls of the game's functions wait in a queue, several run at each of the game's calls
  rather than one at a time, and their callers are woken as soon as they are done: the item pictures load a little
  faster. A call that does not come back from the game is named in `Pausewand.log`, every 5 s.

## [0.6.0] - 2026-12-08

### Added

- Player module for REDengine 4 games (`red4_values`): Player and World pages from a manifest of calls of the
  game's own functions, found through the engine's registry and run on the game's thread ([REDengine 4 manifests](docs/redengine4.md)).
  Buttons, switches (given again after a load), holds (calls run again and again while on, every= their period), Gold
  to add and amounts on both pages, values shown at the top of the Player page, the World page's Game speed and saved
  positions, the World page's Free camera and Fly (moved with the player's own keys, read from the game's settings), the
  world's weather, the Pausewand page's Field of view, and the Add items and Inventory pages (the game's
  item records, named and described in its language, filed by the manifest's groups, with the pictures its inventory
  shows, read from its archives), and the Summon page (the garage's pictured
  vehicles, the game's named characters brought a few metres behind, and the manifest's own tiles: `summonrow`), and
  the Overlay page (`mark`: what the game's targeting system finds around the character, seen or not, marked through
  its active camera, each by its name, an enemy (`+hostile`) with its health bar, but not what a getter of its says
  true for: `unless IsEmpty`). Switches and holds show in the manifest's order. A call may keep its result for the
  next ones (`$x = ...`), run only when a condition holds
  (`if <getter> < 100`), or ignore a false result (`?`); the game's scripted functions, classes' static functions and
  enums by name are called as the engine calls them; the kit's own `set` writes an object's property.
- `pwcheck`, a tool that reads a game's manifest and translations file as its kit does, without the game. The build
  treats every compiler warning as an error.
- The free cameras' controls shared by the kits that drive one (`modules/common/free_camera.hpp`): the same keys, mouse
  and speeds everywhere.
- Menu texts the REDengine 4 module shows, and those games now share (the weather, Infinite stamina, Freeze time, Fast
  travel from anywhere, Always critical hits), in every language.

### Fixed

- The Field of view no longer drifts on a camera that blends toward the view it is given.
- A notice is readable over a light theme's card: drawn on the panel's color.
- Unreal games: a crash after long play. A call of the game's functions now checks, right before it runs, that its
  object is still alive (not unloaded by a load or a fast travel, nor freed by the engine), and runs only between the
  game's own calls, never in the middle of one.
- Unreal games: every item picture shows on the Add items and Inventory pages, also those whose texture the game
  freed while it was being made (loaded again).
- The pages are in the same order in every game: Player, World, Overlay, Inventory, Add items, Summon, Pausewand.
- REDengine games: the World page has its globe icon, as in the other games.
- `Pausewand.log` names where a crash happened: the module, the address and the call stack of the fault.
- The Spanish, Polish, Russian, Japanese, Korean and Chinese text of "Other characters die from the first hit."

## [0.5.0] - 2026-12-06

One manifest syntax for every engine: the rows of an Unreal, CryEngine or REDengine 3 manifest are written the same way.

### Changed

- The manifests' rows follow one grammar, read by one parser (`src/core/manifest_syntax`):
  `<kind> [world] <label> [options] <the rest>`, an option being `name=value` or `+flag` after the label (`::` ends
  them), the rest the engine's own (Lua, console commands, Unreal paths). A line starting with a space or a tab
  continues the one before it, in every engine. Unknown options and flags are refused, with their line.
- The same words in every engine: `button [world]` (was `call`, `worldcall`, CryEngine's `command`, now
  `button world <label> +console`), `switch [world]` (was REDengine 3's `toggle` and `worldtoggle`, CryEngine's
  `playerswitch` and `switch`), `hold` (was Unreal's `value`, `effect` and `grant`, now `hold <label> +effect|+grant`,
  REDengine 3's `holdflag`), `mark <label> icon=<icon> [+hostile] [+treasure]` (was Unreal's `detect`, the
  icon and flags as words), `creature <group> <name> [picture=...]` (was CryEngine's `summon`), `pictures` (was
  `icons` in CryEngine and REDengine 3), `amount <label> default=<n>`. A manifest of an older menu is refused: a
  support and its menu ship together.
- The manifest written by the creators' Export uses these words.

## [0.4.0] - 2026-12-06

REDengine 3 grows into a full support: values, inventory, pictures, positions, free camera, Overlay, held switches.
The Overlay page is now one for every engine; the menu's text can be made larger.

### Added

- REDengine 3 games' pictures (`icons` line, and a picture after a `creature` line's alias): the items' and creatures'
  pictures on the Add items, Inventory and Summon pages, read from the game's texture cache (its index at its end,
  zlib, BC2, BC3 or 8-bit RGBA). The decoding of pixels is shared with the CryEngine kit (`decodePixels`), and the
  handing of pictures to the menu with its module (modules/common/pictures). The items' weight and value beside them,
  from their definitions (price) and their base abilities (weight), in the same text as the CryEngine module's
  (modules/common/item_details).

- REDengine 3 games' holdflag line: a switch on the Player page keeping a bool property of the game's objects at 0 or 1
  while on, written again a few times a second (a load remakes the object), the game's own given back when switched off.

- REDengine 3 games' enemies' health bars on the Overlay page (`health` line): the actors' manager, its array of
  stats and the property naming the health's kind, the stats' layout; drawn as the Unreal module's bars.

- REDengine 3 games' buttons may run several console commands, separated by "; ", in the same frame.

- REDengine 3 games' Remove on the Inventory page (`remove` line), as in the other engines: the items picked taken
  away, never more than is carried; a command without {count} run once per item, all in the same frame.

- REDengine 3 games' Overlay page (`camera` and `mark` lines): markers over what an array of the game's objects holds
  (the enemies the player fights), with the arrows, the radar, the threat alert and the session summary of the
  CryEngine one: the game's camera read through its world's camera director. The Overlay's drawing is now shared by
  both engines (modules/common/overlay); the reflection reader takes a lock for the threads that call it. A mark line
  may also name classes of the game's gameplay storage (`storage` line), kept by a condition: a bool property false
  (`unless isEmpty`) or an inventory holding something (`if inv#*`). The `overlayhide` line hides it while a flag of
  the game holds: a native getter's (`GetPhotomodeEnabled()`) or a bool property's.

- REDengine 3 games' free camera (`freecamera` line): the engine's own, turned on by the game's object's native method
  (its virtual function found from the method's registration and stub, no address written) on the game's thread, then
  moved by the module from the keyboard and mouse, the game getting neither meanwhile, as in an Unreal game. With the
  `bindings` line, the player's own movement keys from the game's bindings file (forward, back, left, right, jump up,
  sprint faster), else keys by position. The game turning it off itself (a load, a scene: the state getter's flag)
  turns the switch off and gives the keys back; one that cannot be turned on is switched off, not tried again.

- Text size, on the Pausewand page: 100% (the menu's own), 115%, 130% or 150% (a player's request). Everything the
  menu draws grows in the same frame, fewer rows showing at once: the sections become a rail of icons (as beside an
  item grid) and the side panels keep their share of the frame, so the page in the middle keeps its room; an item
  grid has fewer columns (5, 4, 4, 3). The pinned options and the overlays drawn in game grow with it. The controls'
  hints go one per line when two columns do not fit the side.

- REDengine 3 games' values read from the game's objects through its own reflection (`root`, `show` and `items`
  lines), shown at the top of the Player page and read again each second: a property's path from the game's object
  (handles followed), an int in an array it holds, or an item's quantity in an inventory. Read without ever faulting.

- REDengine 3 games' Inventory page (`inventory` line): what the character carries, read from the game's objects while
  the page is open, named and grouped as on Add items (an item the catalog does not name is left out, said once in
  the log); Add gives more of the items checked.

- REDengine 3 games' saved positions on the World page (`position`, `world` and `teleport` lines), as in the other
  engines: save this position, back to the last point, saved positions named, gone to, renamed, forgotten; each kept
  with its map (the world's file name), the character's place read from the game's objects, moved by its own command.

- REDengine 3 games' Summon page (`summon` and `creature` lines): the creatures a manifest names, each by its
  resource alias and the key of its name in the game's texts, shown in the player's language and brought by the
  game's own command, a press's quantity at most 10.
- REDengine 3 games' `speed` line: the World page's Game speed, x0.25 to x4, as in other engines' games, given again
  after each load.
- REDengine 3 games' `toggle` lines may give a command for on and one for off (`addfact('x') / removefact('x')`):
  the game is given the menu's state once the menu has given back the last session's, off too, and again 3 s and 10 s
  after the engine stalled (a load, which stops it for seconds), and the switches of a page after one of the
  game's own on/off commands there, which may change them. Each part may be several commands separated by "; ".

### Changed

- The Overlay page's rows and drawing are now one for every engine (modules/common/overlay_screen): Unreal, CryEngine
  and REDengine 3 modules only read their points and camera, in metres, and hand them over. Same markers, arrows,
  radar, summary and threat alert everywhere: one palette of line colors, titles within 15 m, markers shrinking to
  60 m. The icons and alerts moved to modules/common.

### Fixed

- A focused card's border on a theme with near-square corners spiked across the whole card when it was as thick
  as the corners' radius (seen at 150% text on a 1440-pixel screen): such a border is drawn square.
- The Overlay page's subtitle stayed in the language the menu had at the game's start after a change of language.

## [0.3.1] - 2026-12-05

A third engine: REDengine 3, with a first game, an open-world RPG.

### Added

- REDengine 3 kit (`src/red3`): the game's own console commands (its scripts' exec functions) run on its thread, as one
  typed in its debug console, without turning that console on. The engine's command executor is found from its own
  text; the engine's Tick, by its RTTI, runs the queued commands between two frames. A command the engine did not run in
  time is dropped, never run later.
- Player module for REDengine 3 games (`red3_values`): Player and World pages from a manifest of console commands,
  `call`, `worldcall`, `toggle`, `worldtoggle` (`{on}` given true or false), `gold`, `amount` and `describe` lines. A
  switch of the game's own on/off commands is only given to the game when the player switches it.
- REDengine 3 games' Add items page (`itembundle`, `itemfiles`, `texts`, `textlanguage`, `group`, `hide`, `give`
  lines): the game's own item definitions and their names in the player's language, read from its installed files at
  start (its bundles and its texts files), so that nothing of the game ships with the menu and an update is followed.

- Unreal games' `choice` lines: a choice row of values, the first the game's own, each option setting fields of a class
  (by name, or by offset and size for a copy the game keeps out of reflection, written only while it holds a value its
  label knows; else the whole option is left alone and the log says so).
- `refresh` lines: a function called on every live object of a class when a choice row changes option (a widget the
  game drew once from the value).

### Fixed

- A switch stopping a C++ function of the game (`stop` lines) came back on by itself at launch, before the save was
  loaded: a cutscene passing time then waited for the clock forever (issue #2). It now starts every session off.
- Report a bug listed as errors the options looked for at the title screen, before the character exists, though all
  of them were found once the save was loaded: a "not found" answered by a later "found" is no longer one.

### Changed

- The player modules of every engine find their manifest in `Pausewand.pak` the same way (one shared code, a game path
  of any length); a support for a newer menu is refused with the same words in every engine.

## [0.3.0] - 2026-12-05

A first engine besides Unreal: CryEngine, with a first game, a medieval RPG.

### Menu

- Pausewand page: "Report a bug", in place of "Write a diagnostic report". The player may say what happened, sees what
  goes with it, then either "Report on GitHub" (Pausewand's public bug page opened in the browser, in front of the game,
  with the ticket written: the player's words, the game, the versions, the modules, the log's errors and the end of its
  two last sessions, each line once with how many times it came ("(19x)"), as much as GitHub takes in an address, about
  6000 characters; the player reads it and sends it) or "Copy the report" (the whole report on the clipboard, for Nexus,
  Discord or a message). The report holds the log's last two sessions (the one running and the one before, where a crash
  would be), the player's own folder written `%USERPROFILE%`, and is kept in `Pausewand` / `diagnostics`. Pausewand
  itself sends nothing. A form for tickets opened on GitHub itself: `.github/ISSUE_TEMPLATE/bug_report.yml`.
- CryEngine kit (`src/cry/`) and its generic module `cry_values`: a manifest of Lua lines, run in the game's own script
  system on its main thread (its `Update` replaced in the virtual table of `CScriptSystem`, found by RTTI; Lua 5.1's
  functions found through its base library). The Player page (values shown, buttons, money, "Infinite" switches) and
  the two inventory grids, with the game's item pictures read from its own paks (DDS in BC1, BC3, BC7). See
  [CryEngine manifests](docs/cryengine.md).
- CryEngine games' Overlay page: marks over what the manifest's mark lines find around the player (range, a switch
  per line, arrows at the screen's edge for what is out of view), from the game's own view (camera line); the radar,
  the threat alert (points flagged `h`) and the treasure detector (points flagged `t`), drawn and heard as in Unreal
  games: one shared code for both; the Minimum value choice when a mark line names `{minimum}`; the session summary
  (a point gone while near, by the id a mark line may give, and the way walked); an `overlayhide` line, nothing drawn
  over the game while it answers true (its photo mode, its pauses).
- CryEngine games' Field of view, on the Pausewand page as in Unreal games, from the manifest's fov and setfov lines.
- Diagnostics: Pausewand.ini's `[debug] d3d12=1` turns Direct3D 12's debug layer on and writes what it reports to the
  log (200 messages at most).
- CryEngine games' World page: the game's speed (x0.25 to x4, given again after each load) and saved positions (save,
  go back, rename, forget, back to the last point), from the manifest's speed, position and teleport lines; `switch`
  lines, switches given to the game when changed and again after each load (Hide the interface, say).
- CryEngine manifests: `worldcall` lines, buttons on the World page (the time of day, say), and `playerswitch` lines,
  switch lines shown on the Player page (the hero's own: invisibility, no fall damage).
- Unreal manifests: `weights` lines, chances in maps of ranked keys (a loot table's rarities) reached through nested
  maps and arrays, tilted toward the higher ranks by a slider, or given to the ranks left at 0 by a switch.
- Unreal manifests: a `build` line may give the version the publisher calls that build, shown as the game's version
  while it runs (an executable left at 1.0.0.0).
- Unreal manifests: a call line may take several `{rows:...}` of one table, each given its field of the same row, an
  array field calling once per element (a bell's masks).
- Unreal manifests: `scale` lines, a value held at a slider's number (a damage factor from x0 to x20), the game's own
  kept at x1.
- CryEngine manifests: `paramswitch` lines, switches giving the engine's RPG parameters (its rpg_param table's) values
  of their own while on, found where its code reads them: what a mod of its tables does at start, while the game runs.
- CryEngine games' Summon page, from the manifest's `summon` lines: creatures made where the player looks, as the
  engine's own spawners make theirs (their AI runs, unlike entities from the script system's SpawnEntity), a quantity
  at a time, and removed again; the same grid as in Unreal games, each creature with its picture (a DDS of the game's).
- CryEngine games: each action done is said in a banner and in the menu's activity, as in Unreal games: a button's
  name, the gold added or removed, the item added or removed with its quantity.
- CryEngine manifests: `command` lines, World page buttons running one of the game's console commands, its
  cheat-protected ones too: the engine's dev mode is on while it runs, and only then (found in the engine's code, not
  set by an address).
- CryEngine manifests: `levels` and `level` lines, a page of sliders, one per level (a skill, a stat): the game's own,
  read once a second; one the player moves is given to the game, then read back.
- SDK 1.5: `pixels`, a tile's picture from pixels the module made itself (a game file it decoded) rather than a game
  texture; kept by key, made into a texture only when shown.
- Input: a game whose code sits in a DLL beside a small executable has that DLL's imports hooked too (the module that
  made the swapchain), and DirectInput 8 keyboards and mice give the game nothing while the menu is open (releases still
  pass). Before, such a game kept moving its camera and opening its own screens under the menu.
- Mouse cursor: while the menu is open, the game's own cursor is hidden (the menu draws its pointer), and given back
  when it closes. Before, a game showing its cursor (in its inventory, its map) had two on screen.
- Captures (the creator tools' screenshots) read scRGB frames (16-bit float, a game in HDR that does not use HDR10).

### Fixed

- A game freezing for good the first time the menu draws text or a picture (opened with Insert, or a banner; reported on
  GitHub, issue #1, not reproduced here). The likely cause, removed: the menu's texture uploads went through the game's
  own command queue and were waited for inside Present; a game that has its queue wait for something it signals only
  after Present (frame generation, frame pacing) never got there. The uploads now go through the menu's own queue, and
  no wait for the GPU lasts more than 5 s: past that, frames of the menu are skipped, without waiting, until the GPU has
  done its work; after 30 s of it, the menu turns itself off for the session and says so in Pausewand.log. The game goes
  on either way.

### Known issues

- A CryEngine RPG: the menu stays invisible for the session when Pausewand first draws before the game's loading is
  over: its main menu, its loading screen, and some seconds after the world runs again (it works, and takes the keys,
  but is not seen). First drawn 15 s after, it shows. The menu's own picture is right and the composite reaches the
  frame shown, but reads that picture as empty; the debug layer reports nothing, and rebuilding the pipeline and the
  picture, writing its view again and binding the heap again change nothing. The game has no frame generation. The
  overlay now waits for the manifest's `playing` line (below); opening the menu or a banner during a loading still
  triggers it. Pausewand.ini's `[debug] composite=1` shows the test.
- Diagnostics: `[debug] composite=1`, red where the composite reads the menu's picture, a faint veil elsewhere.
- CryEngine manifests: an optional `playing <Lua>` line, true once the save's loading is over; the overlay waits for it
  (without it, `ready`).

## [0.2.2] - 2026-12-04

A field of view that holds still in games whose camera moves from the view of the frame before.

### Menu

- Field of view: a manifest can name the field of a camera mode's own view (`fov <class> <field>`, or the hex offset
  of a float kept out of reflection); the degrees go there instead of onto the view the camera gives. In a game whose
  camera moves from the view of the frame before, the view no longer goes back and forth: it settles at the game's plus
  the degrees, and the game's own changes of mode blend as before. A value the game writes there itself becomes the
  field's own; an offset past its class's end, or not holding a view, is left alone and said in the log.

## [0.2.1] - 2026-12-04

Wide screens: black bars removed and a field of view, in every Unreal game, on the Pausewand page.

### Menu

- Pausewand page, every Unreal game: "Remove black bars" for wide screens. Cameras no longer keep their aspect ratio, in
  game and in cutscenes (the cameras cutscenes are made from too), and the vertical view is kept, so a wider screen
  sees more to the sides instead of a cut picture.
- Pausewand page, every Unreal game: "Field of view", -10° to +30° added to the game's own view, its zooms kept. Through
  a camera modifier of the engine's own. In a game whose view moves each frame part of the way from the one of the
  frame before (an interpolation), only that part of the degrees is added, measured once, so that the view settles at
  the game's plus the degrees instead of piling them up. Greyed out in a game whose camera ignores modifiers, or whose
  view does not settle so.
- Set lines: a bool of a bit field changes its own bit (it was refused), and byte and enum fields take a number.
- SDK: `page` gives the page of that title if its parent has one, so modules can add rows to the menu's own page.
- Set lines walk the object table on a thread of their own, in one go for all the lines of a switch: on in about a
  second, where five lines took three minutes.

## [0.2.0] - 2026-12-03

A game's own texts in its translations file, items by sections and ids, call lines over a table's rows or an array,
summons from a codex, and engines laid out otherwise read.

### Menu

- Each lines: several classes under one label are each walked (only the first one's was).
- Inventory: `ids <id with {row}>` (`ids AC_{row}`) makes each row's id from its name, for a game that adds by
  such ids.
- Call lines: a `{rows:<table path>:<field>}` argument calls the function once per row of a DataTable, given that
  field of the row (`{rows:<table path>}`: its name), or `{each:<Function>}` once per element of the array a
  function returns; `unless <Function>` skips the values that function says true for.
- A game's own texts are translated by its translations file (`translations` line, sealed in its pack), no longer by
  the menu: the menu keeps its own words and those several games share.
- Summon page: when the summoner's last step is called on the creature it made, that creature is the one counted and
  removed, not another the game brings along with it (a dog tamer's dog).
- Summon page: pictures load twenty a second instead of two, with a loader showing how far.
- `once` on the enemies line: its kill function, the game's own death, is called again only every 25 s while a
  summon removed is still there (75 s in all), instead of each second (which started the game's death over).
- Summon page: a `summontable` name kept as a localization key (Namespace and Key) is read through the engine.
- `grant` lines: a switch applying one of the game's gameplay effects while on (an immunity), removing it when off.
- The header no longer shows the game's name beside the modules: the status bar has it.
- Inventory, names model: `section` lines add more catalogs (a game's weapons), each with its own catalog, ids, icon,
  carried, give and remove lines; an `ids` line may weigh names by the pictures the game gives them (`-`), a picture
  given to many names being the game's default, and set the functions' bool parameters (`true`).
- Unique items (`unique` lines, by an enum field of the row; a section's items): added one at a time, shown as owned
  and not added again once carried.
- Item texts drop the game's rich text tags ("<Highlight>word</>").
- Overlay: a destroyed object (an item picked up, a chest opened) leaves at once, not when the engine frees it.
- Fly's description names E and Q, the keys used to rise and sink in a game without jump or crouch.
- Inventory, names model: `ids` finds a game's own item ids among the engine's names (those its function accepts) and
  matches them to the catalog rows by their picture; a catalog's category may be an enum field; a row's description is
  kept under its item's id.
- Game functions called many times in a row run in one pass of the game thread (`callEach`): 278,000 checks took
  13 s instead of more than 20 minutes.
- Names of the game kept in UTF-16 (a game's Chinese row names) are read whole, as UTF-8, instead of their low bytes.
- Inventory: a names model (`carried <class> <id field> <quantity field>`, the catalog's id field `-`: an item's id is
  its row's name; its category the catalog line's fifth word), for a backpack of item objects; a catalog whose texts are
  localization keys (Namespace and Key) is read through the engine. A text the game lacks is no longer passed on (the
  engine read it at 0 and the game closed).
- Manifest: `enemies … only` lists the characters and their health (Overlay page, summons removed) without the Super
  damage switch and the Kill nearby enemies button; `hostiles … = <value>` asks the game's function of each character
  (`{character}`), an enemy being one for whom it answers that value.
- Flying in a game without a jump or crouch action (an action game's Space dodges): E rises and Q goes down, by their
  place on the keyboard.
- Manifest: `speed pin`, for a game that sets the world's time itself: the menu's game speed (and freezing the world)
  pins the world's time bounds to it.
- Menu scripts (creator tools): `{Page>Row}` goes to a row by its English name, `{Page>Row=value}` sets a choice or a
  switch.
- Translations of the switches and texts of a studio's attribute names: shield, Shachi, ultimate, Spirit Shadow,
  awakening, coins; and of damage ×5 and invincible described by damage type.
- Engines built by a studio with the property classes and the structures laid out otherwise are read too: a property
  class's name after its construct function, and a structure's size and script 0x50 further (found by the class
  Object's size). A function's native code is looked for that far.
- Engines with the object table laid out otherwise: an object kept from garbage collection (a picture the menu shows)
  is marked where that table keeps its flags. 0.1.0 wrote over the object's address in the table instead.
- A sealed pack's file names are overwritten too once read, and so is what a malformed pack held. What the menu takes
  from the manifest (names, offsets) stays in memory while it runs.

### SDK 1.4

- `addTranslations`: a game's own texts in the player's languages, as its translations file holds them.

## [0.1.0] - 2026-12-02

The first published version.

### Menu

- Unreal engines built by a studio with the object table and property fields laid out otherwise
  are read: each layout is recognized when the game starts.
- A sealed manifest's text is overwritten once read, so it does not stay readable in freed memory.
- A change of language reaches every text at once: descriptions and page subtitles with a value in them (a switch's
  name, a count, the game's name) are translated when shown, no longer only when the menu was made.
- Themes: `tile.picture`, a backing for a tile's picture from the game (ink drawings made for a light page).
- Overlay page: `overlayhide cursor`, the marks not drawn while the game shows its mouse cursor (its map, its menus).
- Call arguments: `text:<ASCII>` passes a string (an FString parameter).
- Call lines with the same label make one button, which calls them in order.
- Overlay page: the game's list of enemies is not asked for a character without the object the hostiles line names
  (a main menu's stand-in): it took 4 s each look there and held the game's menu clicks. A slow look logs its parts.
- Go to the map marker: a second go from the marker keeps the way back.
- set lines: `watch`, new objects looked for again a second after each walk of the object table (a menu's
  widgets), not 15 s.
- Versions apart: the menu's, the game's and the game's support. Manifest lines `version` (the support's, shown at
  the bottom right of the menu), `requires` (the menu's oldest version it works with: an older menu says so) and
  `gameversion` (the version the game shows, a text of its main menu, in place of the project's). SDK 1.3:
  supportVersion.
- each lines: `when not`, and arguments for the `when` function; a flag the game clears is set again.
- A cache in the player's store (`cache/`): what modules read from the game once and can read again. Emptied when the
  game's executable changes, or with the Pausewand page's Clear the cache button. The item catalog's titles and
  descriptions are kept there: on a game tested, the catalog is ready in 2 s instead of 32, its descriptions at once.
- Injected menu (`Pausewand.asi`, loaded by Ultimate ASI Loader), drawn in Direct3D 12 and Direct3D 11, in HDR10, at any
  resolution and with frame generation (DLSS-G) on; the game gets no keyboard or mouse input while it is open.
- Full-screen layout: sections, pages of rows (switches, sliders, choices, actions, texts, live values), and item grids
  with search, groups, multiple selection, quantities and the game's own item pictures.
- Pinned rows (P) shown over the game with the menu closed, favorites and recent items.
- A key combination for any switch or action, used with the menu closed: K, or a click on the row's "+ Shortcut" cap,
  then the keys (Ctrl, Shift, Alt allowed); a right click on the cap or Delete takes it away. A combination already
  given moves, and a banner says from which row. A Shortcuts page, in the Pausewand section, lists them all and can
  remove them all (asking twice). What a shortcut did shows in a banner at the screen's bottom right.
- One theme per game (colors, fonts, motif, radii), given by its module.
- Ten languages: English, French, German, Spanish, Italian, Polish, Russian, Japanese, Korean, Chinese.
- Settings kept between sessions; rows a game version lacks are greyed out with the reason; texts too long for their
  place end with an ellipsis.
- The menu's version and the game's at the bottom right of the menu; for an Unreal game, the project's own version
  ("1.2.0"), else the executable's when it reads as one.
- Item grids show each item's description: in a box beside the pointer on hover, and in the side panel for the item
  that has focus.
- A theme may give two images of its own: `artwork`, at the top of the right panel, and `logo`, the game's name in
  the middle of the top band.
- `Pausewand.pak`: one compressed file next to the ASI for what is shipped (modules, packs, fonts, images), which the
  menu never writes: an update can replace it. What the player makes (settings, saved positions, what modules write)
  is kept apart in `%LOCALAPPDATA%\Pausewand\<game>\player.pak`, which no update touches; an older install's is
  moved there at the first launch.

### SDK 1.1

- C interface for modules (`sdk/pausewand.h`), frozen: later 1.x versions only add fields, asked with `PW_HAS`.
- 1.1: `describe` after a tile gives the tile its description; `artwork` puts a game texture at the top of the right
  panel; `gameVersion` gives the game's version; the theme keys `artwork` and `logo`.
- Guide and reference in `docs/sdk.md`; two examples in `examples/`.
- Theme editor: `host_d3d12 --theme my.theme --watch` redraws the menu at each save of the theme; `--pointer X,Y`
  places the mouse pointer for a `--shot` (what is under it, a tile's description).

### Unreal player module

- Reads the game's objects by reflection, Unreal 4.27 and 5, executables protected or not.
- Holds values (health, stamina, counters), removes gameplay effects, and reads and changes values kept in a game's
  stat table or out of reflection (native offsets).
- Inventory: catalog of the game's items, add and remove items, gold, three item models (objects, handles, table rows).
- Character page (level, experience, actions such as gaining a level), world page (game speed, teleport to saved
  positions, free camera and photo mode). On the Player page, from the top: what is read from the game, the actions,
  then the switches.
- Several manifest lines may share one switch: a quoted label is the switch's whole text ("No skill cooldown"), for
  `value` and `effect` lines alike.
- Super damage (`enemies` line): another character that loses health dies, through the game's own death.
- Item details (`detail` lines): numbers read from an item's definition (weight, base price, damage), shown with its
  description; the description itself is the `catalog` line's optional fourth word, read in the background.
- A game texture for the right panel (`artwork` line), loaded through the engine when it is not in memory.
- `each` lines: a switch that calls a game function on every object of a class while on (another call, after "/",
  when it goes off; "when" a function says so), the objects that appear later too, in slices of 25 ms so that held
  values never wait, and paused for 5 s after each load.
- `block` lines: a switch under which the game's calls of a function about the player (a parameter holding the
  player's character, or what a path of fields leads to from it) never reach the game; nothing of the game's state
  changes, so nothing has to be given back.
- `block` lines may also say where in the parameters the player is, as `+0x10>+0x8` (behind a pointer), found with a
  ProcessEvent trace; functions of blueprints loaded later (with each character) are found at each load.
- `answer` lines: under the same switch, a native function without parameters answers a fixed value (true, false or a
  number) to the blueprints and game calls asking it, for a check the game makes in native code.
- The menu takes less room: 1.55 times as wide as high, as high as the screen (no longer the whole 16:9 area; on a
  4:3 or 5:4 screen as wide as the screen, so taller and with larger text than before), denser rows (more on
  a page), a slimmer header, and the selected row's detail only as tall as what it says. A list or an item grid longer
  than the page reaches its bottom: no strip left empty under the last row.
- `order` lines: the Player page in the creator's order; buttons and typed amounts always above the switches.
- SDK 1.2: `overlay` and the canvas functions draw over the game while the menu is closed; `tone` plays a beep. The
  example module shows both.
- `recipes` lines: the Overlay page's herbalist circles in gold what the known recipes lack.
- What calls the game by itself (the Overlay page, show and unavailable lines, the item catalog) waits 10 s after a
  character appears (a save loaded): a call into a part still being set up could crash the game. Show values read "..."
  until then.
- Tones no longer set the calling thread's COM apartment (a game thread could then fail to make it single-threaded).
- The Summon page's pictures and names: a `summontable` line (a DataTable of the game, a bestiary) and `row` on the
  summon lines; groups shown in the menu's language.
- The SDK's `summon` page icon: a summoning circle, a five-pointed star inside.
- The Summon page (`summoner` and `summon` lines): creatures made in front of the player through the game's own
  function, by group and quantity, and taken away again.
- `summoner` lines in steps (`then`, `{made}`, `{class}`, `{transform}`): a creature made through a spawner, then moved.
- `each` lines on one object: a class with `>` (`Sky_C>DayTimeline`), as a call line's.
- `movekeys inputsettings` line: the free camera and Fly take the player's own movement, jump, crouch and sprint keys
  from the input settings' mappings, a letter read as the key that types it (AZERTY too).
- Inventory pages: a catalog of table rows shows each item's description too (`catalog <row structure> <id> <title>
  <description>`), from the row or its item class.
- `detail` lines in a catalog of table rows too (read from the item class), and `Stats[10]`: the value of a key in an
  array of (key, value) pairs.
- Overlay: `title` may name the catalog's item by its id, `@` paths read on that item, `highest` ends the rarity scale.
- `unsummon` line: a call on what a summoned creature leaves (its spawner) once it is dead or gone; `{rotation}`, a
  creature made facing the player.
- Summon: Remove hits a creature again until it is dead; a dead creature whose body stays is no longer counted.
- `show`, `call` and `unavailable` lines may name an object as `Class>Field/Field`: a class's object, then its fields (a
  sky's timeline).
- `enemies` lines: health by a path (a float or a map's entry), `tagged` (who is an enemy without a `hostiles` line)
  and `kill` (the game function that makes a character die): super damage and "Kill nearby enemies" in more games.
- `detect` lines: a `tagged` condition (an array of names holds one: whom a character fights), map entries in paths
  (`Stats[1]`), and `hostile` lines without a `hostiles` line (their conditions say who is an enemy).
- The Overlay page's threat alert: an enemy within 20 m, two low beeps and a red warning at the top of the screen.
- `detect` lines may name several classes separated by `|`; a `scales` icon for merchants.
- The Overlay page's radar (around the player, the view's direction up) and session summary (what was emptied,
  gathered or defeated while the overlay was on, the distance walked).
- Each Overlay category has its own icon (`icon` on detect lines: chest, gem, sword, crossed swords, leaf, bag), the
  map's marker a pin. The Overlay page's icon is a radar. `detect` lines name points by their item's title and value,
  color them by rarity (`lowest` when the game's scale starts above junk, `quest` for quest items in yellow), mark
  theft and locks, draw health bars, and may keep to the game's enemies; the page shows the map's marker.
- A `show` line may read a field of its function's result (`Function.Field`).
- `detect` lines: the Overlay page marks what is around the player (circles with the distance, an arrow for what is out
  of view), with a range, a minimum value and a treasure detector that beeps faster as the player nears.
- `stop` lines: a switch under which one of the game's C++ functions does nothing (the clock frozen); the menu's buttons
  still get it. `{=Function.Field}` gives a call what another function of the object returns.
- `literal` lines: a switch that makes a blueprint pass another bool constant to a game function (free crafting).
- `world` lines: rows of the Player page shown on the World page instead (revealing the map, say).
- `set` lines reach a field inside a structure (`Config.Speed`) and may name one object of the class (`Class:Name`).
- "Gold to add" replaces "Add 1,000 gold": 1,000 at first, and an amount typed is kept for the next times.
- A text row takes a shortcut (K): menu closed, it keeps its text again as it is ("Gold to add": the amount added).
- `marker` line: "Go to the map marker" on the World page, on the ground at the marker set on the game's map.
- "Kill nearby enemies" beside super damage (the enemies within 40 m, as the game lists them).
- `set` lines take `none` for an object or class reference; `{object:Class}` gives a call the first live object of a
  class.
- A `value` line with a number gives the field back its own value when its switch goes off.
- Fly, on the World page of any Unreal game: the character held in the air by its movement component's flying mode
  and moved by the module along the view, walls stopping it; the free camera and flying exclude each other, a banner
  saying which was turned off.
- The free camera and flying use the game's own movement keys, as the player set them (Enhanced Input's applied
  mappings: moving, jump up, crouch down, sprint faster), letter keys read at their place on any keyboard layout; keys
  by position when a game has no such actions.
- `describe` lines: the line under any switch or button of the player module, by its English text; the menu
  translates it when it knows it. Without one, a row keeps its default line.
- `set` lines: a switch under which a field (bool, int or float) of every object of a class holds a value, the
  objects loaded later too; each object gets its own value back when the switch goes off.
- Switches hold again sooner after a load (about 1.5 s instead of 8): each owner of the manifest's values is looked
  for once, not once per value.
- Switches keep holding after a save is loaded: a character that was unloaded is noticed even when its memory still
  reads as before.
- Sealed manifests (`.pwpack`, encrypted and signed): a game's description ships without being readable or editable.
- Game version tracking: a manifest records the executable it was made on, and the player is told when the game was
  updated since.
