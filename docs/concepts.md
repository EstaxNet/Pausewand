# Concepts

The words this documentation uses, explained once. If you know how games draw a frame and how Unreal describes its
objects, skip ahead; if not, this page is the five minutes that make the rest read easily.

## How Pausewand gets into a game

```mermaid
flowchart LR
    exe["Game executable<br/>MyGame.exe"] -->|"loads, as it would<br/>a system DLL"| loader["ASI loader<br/>winmm.dll"]
    loader -->|"loads every .asi<br/>beside it"| asi["Pausewand.asi"]
    asi -->|"reads"| pak[("Pausewand.pak")]
    asi -->|"loads the DLLs<br/>it holds"| modules["Modules<br/>(one per game, or per engine)"]
```

**ASI loader.** A small DLL, placed next to the game under the name of a system DLL the game loads (`winmm.dll`,
`dinput8.dll`, `version.dll`). Windows looks in the game's folder first, so the game loads it; it passes the real
calls on to the system DLL, and loads every `.asi` file beside it. An `.asi` is an ordinary DLL with another
extension. Pausewand uses [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).

**`Pausewand.asi`.** The menu itself: it draws, takes the input while open, saves settings, and hosts the modules. It
knows nothing of any game.

**Module.** A DLL that gives the menu its pages for one game (or for all games of an engine), through the C interface
in `sdk/pausewand.h`. See [Writing a module](sdk.md).

**`Pausewand.pak`.** One compressed file next to the ASI holding what is shipped: modules, fonts, images, manifests.
What the player makes is kept elsewhere, so that an update can replace this file. See [Files](architecture.md#5-files).

## How a game draws a frame

```mermaid
flowchart LR
    render["The game renders<br/>its frame"] --> back["Back buffer"]
    back --> present["Present()"]
    present --> fg["Frame generation<br/>(DLSS-G), if on"]
    fg --> screen["Screen"]
    menu["Pausewand draws<br/>its menu here"] -.-> present
```

**Swap chain.** The set of images a Direct3D game draws into and shows in turn. The image being drawn is the **back
buffer**; `Present` hands it to the screen. Every game calls `Present` once per frame, which makes it the natural
place to draw an overlay: Pausewand wraps the game's swap chain and draws in its `Present`, on the finished image.

**Direct3D 11 and 12.** The two graphics interfaces of Windows games. Pausewand draws in both.

**HDR10.** A display mode where the image is coded for a much wider brightness range (PQ curve, BT.2020 colors). A
menu drawn as if the screen were SDR looks blown out there, so Pausewand converts its menu to the game's color space.

**Frame generation.** DLSS-G and its kind insert computed frames between the game's own. An overlay drawn after them
would flicker; Pausewand draws before them, on the game's real frames.

## How Unreal describes its objects

```mermaid
flowchart TD
    pawn["Player character<br/>BP_HeroCharacter_C"] -->|"owns (its Outer)"| set["HeroAttributeSet"]
    set --> health["Health<br/>(a field)"]
    set --> maxh["MaxHealth<br/>(a field)"]
    pawn -->|"field AgentComponent"| comp["ActorStubComponent"]
    comp -->|"field Stub"| stub["AI stub"]
```

**Reflection.** Unreal keeps, in the game's memory, a description of every class: its name, its parent, its fields
with their types and offsets, its functions with their parameters. Editors and blueprints rely on it, and it stays in
shipped games. Pausewand reads it to find things **by name**, so nothing depends on addresses that change with each
launch and each update.

**UObject, class, field.** Every Unreal object derives from `UObject` and has a class. A **field** (a property) is a
named value at an offset in the object: `Health`, `MaxHealth`, `Inventory`.

**Outer.** Each object has an owner, its Outer. Components and attribute sets are owned by the character they belong
to: "the `HeroAttributeSet` the character owns" is how a manifest names one.

**Pawn, character.** The object the player controls in the world. It changes at each load: the old one is freed and a
new one made, which is why Pausewand looks for everything again after a load.

**Blueprint.** A class made in Unreal's visual editor rather than in C++. Its name usually ends in `_C`
(`BP_HeroCharacter_C`), and its functions run in Unreal's script virtual machine.

**Native function.** A function written in C++. Blueprints call it through its reflection, which holds a pointer to
its code.

**`ProcessEvent`.** The engine function through which events and blueprint functions are called: "call this function
of this object, with these parameters". Pausewand uses it to call game functions safely, on the game's own thread, and
watches it to drop calls about the player when a manifest asks.

**Gameplay Ability System (GAS).** Unreal's framework for stats and abilities, used by many games. An **attribute set**
holds attributes (health, stamina), each with a base and a current value. A **gameplay effect** is something applied
to a character for a while: a cooldown, a buff, a cost. Pausewand can hold attributes and remove effects.

## How a manifest becomes a menu

```mermaid
flowchart LR
    line["value Health HeroAttributeSet<br/>Health gas MaxHealth"] --> find["Find, by reflection, the<br/>HeroAttributeSet the<br/>character owns, and its fields"]
    find --> switch["Switch on the Player page:<br/>Infinite Health"]
    switch -->|"while on, several<br/>times a second"| hold["Copy MaxHealth<br/>into Health"]
    load["A save is loaded"] -->|"new character"| find
```

**Manifest.** A text file describing one game for its engine's generic module, which reads it and builds the menu. For
an Unreal game (`unreal_values`): which fields to hold, which effects to remove, which functions to call, how its
inventory works ([Unreal manifests](manifest.md)). For a CryEngine game (`cry_values`): lines of Lua the game runs
([CryEngine manifests](cryengine.md)). For a REDengine 3 game (`red3_values`): the game's own console commands, and
paths through its reflection ([REDengine 3 manifests](redengine3.md)).

**Sealed pack.** A manifest and theme encrypted and signed into a `.pwpack`, so that it ships unreadable and
unchangeable in a text editor.

**Theme.** A text file giving the menu a game's colors, fonts, shapes and images. See [Themes](themes.md).
