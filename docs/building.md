# Building Pausewand

## Requirements

- Windows 10 or 11, x64.
- Visual Studio 2022 with the "Desktop development with C++" workload (MSVC 14.44 or later, Windows SDK 10.0.26100),
  which includes CMake.
- Git, for the dependencies CMake fetches at configure time: Dear ImGui and Zydis.

## The work loop

```mermaid
flowchart LR
    edit["Edit the code"] --> build["cmake --build"]
    build --> tests["ctest:<br/>unit tests"]
    tests --> host["host_d3d12:<br/>the menu in a window"]
    host -->|"looks right"| install["pwfs: install<br/>into the game"]
    install --> game["Try it in the game,<br/>read Pausewand.log"]
    game -->|"something to change"| edit
    host -->|"something to change"| edit
```

Most work never needs the game: the unit tests drive the menu model key by key, and the test hosts draw the real menu,
with its modules, in a window or straight to a picture.

## Build

From a "Developer PowerShell for VS 2022" (or with CMake on the `PATH`):

```powershell
cmake --preset x64
cmake --build --preset release
ctest --test-dir build -C Release --output-on-failure
```

Everything lands in `build\Release\`:

| File | What it is |
|---|---|
| `Pausewand.asi` | The menu, loaded into the game by an ASI loader |
| `modules\unreal_values.dll` | The generic Unreal module |
| `examples\example.dll`, `examples\item_grid.dll` | The example modules |
| `pwfs.exe` | Installs files into `Pausewand.pak` |
| `Pausewand.pak` | A pack with the example module, for the test hosts |
| `host_d3d12.exe`, `host_d3d11.exe` | Test hosts |
| `core_tests.exe`, `input_tests.exe` | The unit tests `ctest` runs |

### Sealed packs

`unreal_values` reads plain manifests (`.manifest`). It can also open **sealed** ones (`.pwpack`: a manifest and
theme encrypted with AES-256-GCM and signed with ECDSA P-256), when it is built with the creator's keys:

```powershell
cmake --preset x64 -DPAUSEWAND_PACK_KEYS_DIR=C:/path/to/keys
```

The folder holds `pack_keys.inc`, the keys written by the sealing tool (not part of this repository; `src/pack/` holds
the format and its `seal` function). Keep it outside the repository, and
never commit it. Sealing deters copying and editing a manifest; it does not stop someone who reads the module's memory.

## Test hosts

`host_d3d12.exe` opens the menu in a window, with the modules of its own `Pausewand.pak`, in Direct3D 12. Without a
window or fake keys, it can also draw a scripted session to a picture:

```powershell
host_d3d12 --size 5120x1440 --script dds --shot menu.bmp
```

Script letters: `u` `d` `l` `r` move, `s` confirms, `b` goes back. In an item grid: `c` checks, `n` and `p` move to
the next and previous group, `+` and `-` change the quantity, `e` clears, and `/text/` types a search.

Other options:

- `--asi Pausewand.asi` loads the menu as a game would, through the ASI rather than linked in. With a `Pausewand.ini`
  next to the ASI holding `[debug]` then `open=1`, the menu opens at start; `script=sdds` plays navigation letters in
  it (`x` closes the menu again, to give the inputs back).
- `--theme my.theme --watch` shows the menu in a theme and redraws it each time the file is saved.
- `--pointer X,Y` draws the mouse pointer there, to check hover boxes.

`host_d3d11.exe Pausewand.asi d3d11.bmp` does the same in Direct3D 11, with a swap chain created the way Unreal 4
does it, and exits with code 1 if the menu changed the game's graphics state.

## Installing a build into a game

`pwfs` handles `Pausewand.pak`:

```powershell
pwfs list    Pausewand.pak
pwfs add     Pausewand.pak modules unreal_values.dll MyGame.manifest
pwfs remove  Pausewand.pak modules/old.dll
pwfs extract Pausewand.pak folder
```

With the game closed, copy `Pausewand.asi` next to the game's executable and add the modules to its `Pausewand.pak`
(see [Installing](installing.md) for the ASI loader). Back up the game's saves before testing.
