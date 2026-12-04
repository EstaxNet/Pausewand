<p align="center"><img src="docs/logo/pausewand-logo.svg" alt="Pausewand" width="360"></p>

# Pausewand

Pausewand is an in-game menu for single-player PC games on Windows. It is injected into the game, draws itself over
the game's own frames, and hosts **modules**: small DLLs that add pages of switches, sliders, actions and item grids
for one game, or for every game of an engine.

The runtime handles everything a module would otherwise rebuild: injection, drawing in Direct3D 11 and 12 (HDR10,
any resolution, with frame generation on), input capture, navigation with keyboard, mouse and gamepad, ten languages,
themes, saved settings, key shortcuts and notifications. A module only describes its pages and talks to the game.

For Unreal Engine 4.27 and 5 games, the generic module `unreal_values` needs no code at all: a text **manifest**
names, by reflection, what to read and change in the game (health to hold, effects to remove, the inventory, game
functions to call), and the module builds the menu from it.

**Single-player only.** Pausewand is not meant for online games, and does not bypass anti-cheat or DRM. The runtime
never connects to the network.

![The menu's Player page, in the test host](docs/images/menu-player.png)

## How it fits together

```mermaid
flowchart LR
    game["Game"] --> loader["ASI loader"] --> asi["Pausewand.asi<br/>the menu"]
    asi <-->|"SDK<br/>sdk/pausewand.h"| mod["Modules<br/>one per game or engine"]
    mod -->|"reads and changes"| game
    manifest["Manifest<br/>(Unreal games)"] --> uv["unreal_values<br/>a module"]
    uv -.- mod
```

The menu draws itself over the game's frames and takes the input while it is open. **Modules** fill it with pages:
a module written in C or C++ for any game, or, for Unreal games, the generic `unreal_values` module driven by a text
manifest. [How it works](docs/architecture.md) follows a launch step by step.

## Where to start

| You want to | Read |
|---|---|
| Use Pausewand in a game | [Installing](docs/installing.md) |
| Understand the words used here | [Concepts](docs/concepts.md) |
| Support an Unreal game without code | [Unreal manifests](docs/manifest.md), a tutorial then the reference |
| Support a CryEngine game without code | [CryEngine manifests](docs/cryengine.md): lines of Lua the game runs |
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
- English, French, German, Spanish, Italian, Polish, Russian, Japanese, Korean and Chinese.
- Settings kept per game in the player's own folder, apart from what is shipped, so that an update never erases them.
- Rows a game version lacks are greyed out, with the reason; a bug can be reported from the menu, the
  ticket written for the player with the log's end.

The menu opens with **Insert**, or **LB + D-pad down** on a gamepad.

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
any license. Code from other projects keeps its notice in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Game names in this repository describe compatibility only. Pausewand is not affiliated with any game publisher.
