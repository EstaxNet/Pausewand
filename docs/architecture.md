# How Pausewand works

This page follows Pausewand from the moment the game starts to the moment a switch changes something in the game. New
to swap chains or Unreal reflection? Read [Concepts](concepts.md) first.

## The big picture

```mermaid
flowchart TB
    subgraph game["Game process"]
        direction TB
        subgraph asi["Pausewand.asi"]
            hooks["Swap-chain wrapper<br/>src/host/d3d12_overlay"]
            input["Input guard<br/>src/host/input_guard"]
            menu["Menu model<br/>src/core/menu"]
            view["Drawing<br/>src/view (Dear ImGui)"]
            files["Files<br/>src/host/files, src/store"]
            loader["Module loader<br/>src/host/modules"]
        end
        modules["Modules<br/>unreal_values.dll, cry_values.dll,<br/>red3_values.dll, yours"]
        engine["The game and its engine"]
    end
    pak[("Pausewand.pak<br/>shipped")]
    player[("player.pak<br/>the player's")]

    hooks --> view --> menu
    input --> menu
    loader -->|"pw_module_start"| modules
    modules -->|"SDK: pages, rows"| menu
    modules -->|"read, write, call"| engine
    files --- pak
    files --- player
```

Three ideas carry the design:

- **The ASI knows no game.** Everything game-specific lives in modules, which talk to the menu only through the C
  interface of `sdk/pausewand.h`.
- **Nothing of the game is patched to draw or to read input.** The swap chain is wrapped and a few imports are
  replaced, both inside the game's own process.
- **What is shipped and what the player makes are kept apart,** so that an update never erases a player's settings.

## 1. Launch

```mermaid
sequenceDiagram
    participant G as Game
    participant L as ASI loader
    participant A as Pausewand.asi
    participant M as Modules
    G->>L: loads winmm.dll (or another name)
    L->>A: loads Pausewand.asi
    A->>A: opens Pausewand.log
    A->>A: wraps DXGI swap-chain creation
    G->>A: creates its swap chain (wrapped)
    A->>A: opens Pausewand.pak and the player's store
    A->>A: sets the language last chosen
    A->>M: copies each module to the cache, loads it
    A->>M: pw_module_start(host)
    M->>A: pages, rows, theme
    A->>A: puts back the player's settings
    loop every frame
        G->>A: Present()
        A->>G: menu drawn on the frame
    end
```

1. **Loading.** The ASI loader loads `Pausewand.asi` as the game starts. The ASI opens `Pausewand.log` next to itself.
   Some games start helper processes (a crash handler, a launcher relay) that also load the ASI; they never create a
   swap chain, so modules never start there.
2. **Swap chain.** The ASI replaces `CreateSwapChainForHwnd` in the DXGI factory's virtual table, also for factories
   a layer such as Streamline creates, and hands the game a wrapper around its swap chain.
3. **Files.** Once the game has its swap chain, the ASI opens `Pausewand.pak` and the player's own store. The
   language is set before any module builds a page, so that pages come up in the player's language.
4. **Modules.** Windows loads DLLs from files only, so each DLL of the pack's `modules/` folder is copied into
   `%LOCALAPPDATA%\Pausewand\cache\<game>\` (rewritten only when it changed), loaded, and asked to build its pages.
5. **Settings.** The values the player set last time are put back on the rows the modules made.

From then on, everything happens in `Present`, on the game's render thread.

## 2. A frame

```mermaid
flowchart LR
    present["Game calls Present()"] --> keys["Read the menu's keys<br/>(Insert, LB + D-pad down)"]
    keys --> model["Update the menu model:<br/>focus, rows, callbacks"]
    model --> draw["Draw the menu with ImGui<br/>into an SDR texture"]
    draw --> comp["Composite it onto the back buffer<br/>in the game's color space"]
    comp --> real["Game's own Present()"]
    real --> fg["Frame generation, screen"]
```

The menu is drawn into a texture of its own, in SDR, then composited onto the game's back buffer in the game's real
color space: SDR, scRGB or HDR10 (PQ, BT.2020). Drawing straight into an HDR image would blow the menu out. Since this
happens in `Present`, before frame generation receives the frame, the menu is never interpolated. The method of
wrapping the swap chain and drawing before frame generation comes from Trinity (MIT), see
[THIRD-PARTY-NOTICES.md](../THIRD-PARTY-NOTICES.md).

Direct3D 11 games go through the same wrapper. The menu saves and restores the device context's state around its
drawing, and the D3D11 test host fails if anything of the game's state changed.

Item pictures are the game's own textures, handed over by a module. In Direct3D 12 the menu copies each one when it
receives it, because games free textures they no longer show.

Sizes are given at 1080 lines and scale with the screen's height; the layout keeps to the screen's width, from 16:9
to 32:9.

## 3. Input

```mermaid
flowchart LR
    devices["Keyboard, mouse, gamepad"] --> windows["Windows input functions"]
    windows --> guard{"Menu open?"}
    guard -->|"no"| game["Game sees everything"]
    guard -->|"yes"| none["Game sees nothing pressed<br/>(releases still pass)"]
    windows --> menu["Menu reads its own keys"]
```

While the menu is open, the game gets no keyboard, mouse or gamepad input. The ASI replaces, in the game executable's
import table, the functions games read input with (`GetAsyncKeyState`, `GetKeyboardState`, `GetRawInputData`,
`XInputGetState` and others), and answers "nothing pressed" while the menu is open. Key **releases** always pass:
otherwise a key held when the menu opened would stay down in the game. An import the game binds at its first call only
(delay-loaded: the gamepad in Unreal Engine 5) is replaced too. The key or button that closes the menu is kept from the
game until it is up, half a second at most. The log names the input paths the game loaded
that are not covered.

## 4. The menu model

`src/core/menu.*` holds the menu as plain data: sections, pages, rows and grids, focus, pins, favorites, shortcuts and
the settings text. It knows nothing of Windows or of drawing, so the unit tests drive it directly, key by key.
`src/view/` draws it; `src/host/` connects it to the game. A module never sees these types: the SDK hands it opaque
page handles.

## 5. Files

```mermaid
flowchart TB
    read["fileRead(name)"] --> p{"In player.pak?"}
    p -->|"yes"| fromPlayer["The player's version"]
    p -->|"no"| fromShipped["The shipped version<br/>(Pausewand.pak)"]
    write["fileWrite(name)"] --> toPlayer["Always player.pak"]
    update["An update"] -->|"replaces"| shipped[("Pausewand.pak")]
    update -.->|"never touches"| playerStore[("player.pak")]
```

| Store | Where | Holds | Written by |
|---|---|---|---|
| Shipped | `Pausewand.pak`, next to the ASI | modules, packs, fonts, images | `pwfs` only, never the menu |
| Player | `%LOCALAPPDATA%\Pausewand\<game>\player.pak` | settings, shortcuts, saved positions, what modules write; `cache/`, emptied when the game's executable changes | the menu, in the background, a second at most after a change |

Reads look in the player's store first, then in the shipped one; every write goes to the player's store. A module may
therefore ship default files (a list of positions) that the player's own version replaces once written. At the first
launch of this layout, the player's files an older version kept in `Pausewand.pak` move to the player's store, once.

Both stores have the same format (`src/store/store.hpp`): a header, then each file compressed with the Windows
compression API. A damaged file is neither loaded nor rewritten.

## 6. The Unreal kit

```mermaid
flowchart TB
    reader["Reflection reader<br/>src/core/unreal"] --> holder["Holder<br/>src/unreal/holder"]
    reader --> inventory["Inventory<br/>src/unreal/inventory"]
    reader --> calls["ProcessEvent detour<br/>src/unreal/calls"]
    holder --> calls
    inventory --> calls
    manifest["Manifest"] --> module["unreal_values"]
    module --> holder
    module --> inventory
    module --> calls
```

**The reflection reader** (`src/unreal/reader.*`) reads the object table, the name pool, classes, their fields and their
offsets, on Unreal 4.27 and 5. The few layout offsets that differ between engine versions are found by trial on the
first class read, then checked. Every read goes through a function that returns false on an invalid address instead
of crashing, which also lets the unit tests run the reader over a fake memory.

**Calls** (`src/unreal/calls.*`) go through `UObject::ProcessEvent`, on the game thread, the only thread where game
functions may safely run:

```mermaid
sequenceDiagram
    participant H as Holder thread (module)
    participant Q as Call queue
    participant GT as Game thread
    participant PE as ProcessEvent (game)
    H->>Q: call AddMoney(0, 1000) on the inventory
    Note over H: waits (3 s at most)
    GT->>PE: the game's own call
    PE->>Q: detour: anything queued?
    Q->>PE: AddMoney(0, 1000)
    PE->>GT: runs it, then the game's call
    Q-->>H: done
```

`ProcessEvent` is detoured once (Zydis measures the instructions moved). The same detour serves two more purposes:

- **Blocking.** Before passing a call on, it can check whether the call is about the player (a parameter holds the
  player's character) and drop it: an AI never learns it saw the player. That is a manifest's `block` line.
- **Answering.** For a check the game makes in native code, a reflected native function can be made to answer a fixed
  value: its native pointer in the reflection data is swapped for one of ours, which falls back to the game's code
  when the switch is off. The game's code itself is untouched. That is a manifest's `answer` line.

**The holder** (`src/unreal/holder.*`) keeps values held on the player's character. After each load it finds them
again by name (the character object changes), then writes them several times a second, and it removes gameplay
effects through the game's own function.

**The inventory** (`src/unreal/inventory.*`) reads the game's item catalog, with titles in the player's language, and
adds or removes items through the game's own functions, so that the game's interface, quests and saves follow.

**`modules/unreal_values/`** builds the menu of an Unreal game from its [manifest](manifest.md).

## 7. The CryEngine kit

A CryEngine game keeps its rules in Lua, so the way in is its own script system rather than reflection
(`src/cry/`, [CryEngine manifests](cryengine.md)):

- **Lua on the main thread** (`script`): the script system's class is found by its RTTI name, and its `Update`, called
  once per frame on the main thread, is replaced in its virtual table. Queued chunks run there, after the game's own
  update, through Lua 5.1's `lua_load` and `lua_pcall`, found from what the base library's `loadstring`, `pcall` and
  `next` call.
- **Manifest** (`manifest`): lines of Lua for switches, buttons, values shown, money and the inventory.
- **Game files** (`pak`): the game's zip archives read directly, for item pictures in DDS (BC1, BC3, BC7), decoded to
  pixels and handed to the menu through the SDK's `pixels`.

**`modules/cry_values/`** builds the menu of a CryEngine game from its manifest: the same Player page and inventory
grids as for Unreal.

Such a game's code may sit in a DLL beside a small executable: the input guard hooks the imports of the module that made
the swapchain too, and blocks DirectInput 8 keyboards and mice in dinput8's own device class.

## 8. The REDengine 3 kit

A REDengine 3 game leaves its debug console behind its scripts, so the way in is the console's own executor, with the
engine's reflection for what a command cannot give (`src/red3/`, [REDengine 3 manifests](redengine3.md)):

- **Commands on the game's thread** (`console`): the executor is found in the executable by the text its debug server
  prints next to it, and the engine's tick is hooked through its virtual table (the function itself when another mod took that entry). Queued commands run there between two
  frames, the scripts' `exec` functions only; native work (a method of the game's object, a write) runs the same way.
- **Reflection** (`objects`): classes, their properties by name and offset, scripted or native, and the name pool, read
  only through `ReadProcessMemory`: a fault, even caught, can freeze such a game, so a failed read returns nothing.
- **Game files** (`files`): the bundles' item definitions, the texts in the player's language, and the texture cache's
  pictures (BC2, BC3, 8-bit RGBA), decoded with the CryEngine kit's decoder.
- **Native methods** (`image`): a method of the game's object with no console command is found from its registration
  and stub in the executable: its virtual slot, or the member its getter reads.

**`modules/red3_values/`** builds the menu of a REDengine 3 game from its manifest: the same pages as the other engines'.

## 9. What the engine modules share

The six engine modules differ in how they read a game, not in what the player sees. `modules/common/` holds what they
share, compiled into each, over what `src/core/manifest_syntax` gives every manifest reader: `ManifestHeader`, the base
each kit's `Manifest` derives from (game, engine, versions, theme, descriptions, sections), the grammar of a row, and
`fill`, which puts values in a line's `{name}` marks.

- **The base** (`module`): the menu's host, the log, the worker's jobs, a row's description. One of each per module;
  every part uses these rather than its own copy.
- **The start** (`manifest_start`): the game's manifest found, its theme, translations and support version given to the
  menu.
- **The pages' common rows** (`page_rows`, `action_choice`, `factor_choice`): the Player and World pages' headings,
  buttons and their action choices, shown values, amounts typed, the game's speed, factors, the item grids' tiles.
- **The worker's jobs** (`work_queue`): what a button asks, run on the module's own thread.
- **The Overlay page** (`overlay_screen`): its rows, and the drawing of a frame (markers, health bars, arrows at the
  screen's edge, radar, threat alert, session summary), in metres. Each module only reads its points and camera and
  hands them over: Unreal's once a second in the object table, the others' through their mark lines.
- **The Map tab and the minimap** (`map_page`, `map_tiles`, `kept_map`).
- **Item pictures and details** (`pictures`, `item_details`): pictures decoded once and handed to the menu the first
  time a tile shows them; the text beside a tile, weight, value and description.
- **What a grid shows and what a switch holds** (`grid_refresh`, `held_value`): the items carried, read again while their
  grid is open; a value kept at a line's while its switch is on, the game's own given back after (`code_patches`: bytes of its code; `held_place`: at an
  address in memory, for the kits whose lines give places, counted from the bases `found_bases` finds by signature).
- **Choices given through a command** (`given_choice`): when the game's speed or a factor is given, given again after a
  load, and tried again once refused.
- **Saved positions, field of view and free camera** (`positions`, `fov`, `free_camera`): a move from the Map tab keeps
  the way back too.

These parts are values and functions a kit uses, not classes it derives from: the kits have no common way to move the
character or the camera (one thread or two, a call or a write), so a common base would only hold exceptions. Under
them, `src/core/` holds what the runtime uses as well: `executable` (a loaded module's sections and code),
`text_pieces` (a text cut at a separator, an XML attribute), `tick_queue` (work run on the game's thread, at the
function a kit detours there), `own_memory` (reads and writes a freed page fails rather than crashes), `guarded` (a
call whose fault is caught) and `class_layout` (one part of an object from another, through the records the compiler
left). REDengine 4's own lower side (`src/red4/layout`, `native`, `game_thread`: the engine's offsets, its guarded
calls, work run on the game's thread) stands apart from its `engine`, for tools that read such a game without the kit.

## 10. Sealed packs

A manifest and theme can ship as a sealed pack (`.pwpack`, `src/pack/`): encrypted with AES-256-GCM and signed with
ECDSA P-256 over SHA-256, with Windows CNG. The module that opens them holds the key, built in from a folder outside
the repository. This keeps a manifest from being copied or edited in a text editor; it does not stop someone who reads
the module's memory, and is not meant to. Each pack is sealed for one version of the menu: its key is the secret hashed
with that version (`versionSecret`), so that a pack opens with the menu it was made for only, and a newer menu needs its
packs sealed again; a copy taken from one menu goes stale with the next.

## What Pausewand does not do

- No network access, in the runtime or in the modules shipped here.
- No kernel driver, no hidden injection, no anti-cheat or DRM bypass, and no access to any process other than the game.
- No online games: Pausewand is for single-player games.
