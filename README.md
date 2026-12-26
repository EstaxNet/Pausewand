<p align="center"><img src="docs/logo/pausewand-logo.svg" alt="Pausewand" width="360"></p>

# Pausewand

Pausewand is an in-game menu for single-player PC games on Windows. It is injected into the game, draws itself over
the game's own frames, and hosts **modules**: small DLLs that add pages of switches, sliders, actions and item grids
for one game, or for every game of an engine.

The runtime handles everything a module would otherwise rebuild: injection, drawing in Direct3D 11 and 12 (HDR10,
any resolution, with frame generation on), input capture, navigation with keyboard, mouse and gamepad, twenty languages,
themes, saved settings, key shortcuts and notifications. A module only describes its pages and talks to the game.

For Unreal Engine 4.27 and 5 games, the generic module `unreal_values` needs no code at all: a text **manifest**
names, by reflection, what to read and change in the game (health to hold, effects to remove, the inventory, game
functions to call), and the module builds the menu from it. CryEngine games (`cry_values`, lines of Lua the game runs),
REDengine 3 games (`red3_values`, the game's own console commands and reflection), REDengine 4 games (`red4_values`,
the game's own functions through its engine's registry) and C-Engine games (`chrome_values`, the functions the engine
exports by name) are supported the same way.

**Single-player only.** Pausewand is not meant for online games, and does not bypass anti-cheat or DRM. When an
anti-cheat is loaded in the game, Pausewand stays off. The runtime never connects to the network.

![The menu's Player page, in the test host](docs/images/menu-player.png)

## How it fits together

```mermaid
flowchart LR
    game["Game"] --> loader["ASI loader"] --> asi["Pausewand.asi<br/>the menu"]
    asi <-->|"SDK<br/>sdk/pausewand.h"| mod["Modules<br/>one per game or engine"]
    mod -->|"reads and changes"| game
    manifest["Manifest<br/>(Unreal, CryEngine,<br/>REDengine 3 games)"] --> uv["unreal_values, cry_values,<br/>red3_values: modules"]
    uv -.- mod
```

The menu draws itself over the game's frames and takes the input while it is open. **Modules** fill it with pages:
a module written in C or C++ for any game, or, for an Unreal, CryEngine or REDengine 3 game, its engine's generic
module driven by a text manifest. [How it works](docs/architecture.md) follows a launch step by step.

## Where to start

| You want to | Read |
|---|---|
| Use Pausewand in a game | [Installing](docs/installing.md) |
| Understand the words used here | [Concepts](docs/concepts.md) |
| Support an Unreal game without code | [Unreal manifests](docs/manifest.md), a tutorial then the reference |
| Support a CryEngine game without code | [CryEngine manifests](docs/cryengine.md): lines of Lua the game runs |
| Support a REDengine 3 game without code | [REDengine 3 manifests](docs/redengine3.md): the game's console commands and reflection |
| Support a game with no names to read | [Memory manifests](docs/memory.md): values found by signatures, then pointers |
| Support a REDengine 4 game without code | [REDengine 4 manifests](docs/redengine4.md): calls of the game's own functions |
| Support a C-Engine (Chrome) game without code | [Chrome manifests](docs/chrome.md): the engine's exported functions |
| Write a module for any game | [Writing a module](docs/sdk.md), a first module in four steps |
| Give a game its look | [Themes](docs/themes.md) |
| Build Pausewand and run its tests | [Building](docs/building.md) |
| Know how it works inside | [How it works](docs/architecture.md) |

## Features

- A full-screen menu: sections, pages of rows (switches, sliders, choices, actions, text fields, live values) and
  item grids with search, groups, multiple selection, quantities and the game's own item pictures.
- Pinned rows shown over the game with the menu closed; favorites and recent items.
- A key combination for any switch or action, set from the menu, used with the menu closed; a banner says what it did.
- One theme per game: colors, fonts, shapes, and two images of its own.
- Text size from 100% to 150%: the whole menu, the pinned rows and the overlays grow with it.
- An Overlay page shared by every engine's module: markers over what is around the player, health bars, arrows at the
  screen's edge, a radar, a threat alert, a treasure detector and a session summary, drawn with the menu closed.
- English, French, German, Spanish, Italian, Polish, Russian, Japanese, Korean and Chinese.
- Settings kept per game in the player's own folder, apart from what is shipped, so that an update never erases them.
- Rows a game version lacks are greyed out, with the reason; a bug can be reported from the menu, the
  ticket written for the player with the log's end.

To report a bug: first **Report a bug** on the menu's Pausewand page. If the menu itself does not work, open an issue on
[GitHub](https://github.com/EstaxNet/Pausewand/issues) and attach `Pausewand.log` (next to `Pausewand.asi`) if there is
one. Please do not report bugs on Nexus Mods.

The menu opens with **Insert**, or **LB + D-pad down** on a gamepad. Another key can take Insert's place
([Pausewand.ini](docs/installing.md#another-key-for-the-menu)).

![An item grid: search, groups, quantities and the item's details](docs/images/menu-grid.png)

## Repository layout

| Path | What it holds |
|---|---|
| `src/host/` | `Pausewand.asi`: injection, swap-chain interception, drawing, input capture, module loading |
| `src/core/` | The menu model, manifests, themes, translations, the Unreal reflection reader |
| `src/view/` | The menu's drawing (Dear ImGui) |
| `src/store/` | `Pausewand.pak` and the player's store |
| `src/unreal/`, `modules/unreal_values/` | The Unreal kit and the generic Unreal module |
| `src/cry/`, `modules/cry_values/` | The CryEngine kit (Lua in the game's script system, its paks) and the generic CryEngine module |
| `src/red3/`, `modules/red3_values/` | The REDengine 3 kit (console commands on the game's thread, reflection, bundles, texts, texture cache) and the generic REDengine 3 module |
| `src/red4/`, `modules/red4_values/` | The REDengine 4 kit (the game's functions through the engine's registry, on its thread) and the generic REDengine 4 module |
| `src/chrome/`, `modules/chrome_values/` | The Chrome kit (the functions Techland's C-Engine exports, on the game's thread) and the generic Chrome module |
| `modules/common/` | What the engine modules share: the Overlay page, item pictures and details, saved positions, field of view |
| `src/pack/` | Sealed packs: a manifest and theme encrypted and signed |
| `sdk/pausewand.h` | The C interface a module includes (SDK 1.2) |
| `examples/` | Two example modules |
| `tools/pwfs/` | Installs files into `Pausewand.pak` |
| `tests/` | Unit tests and two test hosts (Direct3D 11 and 12) that open the menu in a window |

What changes from version to version is in the [changelog](CHANGELOG.md).

## License

The runtime and the engine kits are under the [Mozilla Public License 2.0](LICENSE): changes to these files are
published under the same license, while modules, in files of their own, may use any license, closed ones included. The
SDK (`sdk/`) and the examples (`examples/`) are under the [MIT License](sdk/LICENSE), so they can go into a module of
any license. Each file's first line says its license. The code is copyright (c) 2026 The Pausewand authors: EstaxNet,
and anyone who contributes.

The support of a game, shipped as a sealed pack (`.pwpack`), is a separate work and not covered by these licenses: it
belongs to its author, all rights reserved unless they say otherwise. Please do not extract, modify or redistribute one
without their permission. You are free to write your own: the [manifest format](docs/manifest.md) is documented. The
licenses do not cover the Pausewand name and logo either: a modified version needs its own.

Code from other projects keeps its notice in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Game names in this repository describe compatibility only. Pausewand is not affiliated with any game publisher.
