# Installing Pausewand

Pausewand ships per game: `Pausewand.asi`, the menu, and `Pausewand.pak`, which holds that game's modules, fonts and
images. Both go next to the game's executable, the `.exe` that actually runs (for an Unreal game, usually in
`<Game>\Binaries\Win64\`, not the launcher at the game's root; for a CryEngine game, in `Bin\Win64...\`, beside
the DLL that holds the engine; for a REDengine 3 game, in `bin\x64_dx12\`, the Direct3D 12 executable).

## Requirements

- Windows 10 or 11, 64-bit.
- A game running in Direct3D 11 or Direct3D 12.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (x64), which loads `.asi` files into the
  game. Copy its DLL next to the game's executable under a name the game loads: `winmm.dll` works for most games,
  `dinput8.dll` or `version.dll` for others. A game may already have one, from another mod: keep it.
  If another mod loader then fails to start (RED4ext does, "error 1114", beside a `version.dll` of Ultimate ASI Loader),
  give the DLL another name the game loads, `winhttp.dll` for instance.

## Where the files go

```
<Game folder>\
└── MyGame\Binaries\Win64\         the folder of the executable that runs
    ├── MyGame-Win64-Shipping.exe
    ├── winmm.dll                  the ASI loader
    ├── Pausewand.asi              the menu
    ├── Pausewand.pak              modules, fonts, images for this game
    └── Pausewand.log              written by the menu: what it found

%LOCALAPPDATA%\Pausewand\
├── MyGame-Win64-Shipping\
│   └── player.pak                 your settings, shortcuts, saved positions
└── cache\                         copies of the modules, rebuilt when needed
```

Not sure which executable runs? Start the game, open the Task Manager, right-click the game's process, and choose
"Open file location".

## Install

1. Close the game.
2. Put the ASI loader's DLL, `Pausewand.asi` and `Pausewand.pak` next to the game's executable.
3. Start the game and load a save. Press **Insert** (or **LB + D-pad down** on a gamepad) to open the menu.

Mod managers (Vortex, Mod Organizer 2) install an archive laid out from the game's root folder the same way.

Some ASI loaders only load `.asi` files from a `plugins` or `scripts` folder beside the executable (a `global.ini`
beside the loader with `LoadFromScriptsOnly=1`, as some modding tools set up). Then put `Pausewand.asi` and
`Pausewand.pak` in that folder, together: the menu looks for its `.pak` next to its `.asi` and writes its log there.

## With a mod started through me3 (ModEngine 3)

The menu reads the mod's files in place of the game's: its items, pictures and maps. Two ways to install it:

- Next to the game's executable, as above: nothing more to do.
- As one of the mod's DLLs: rename `Pausewand.asi` to `Pausewand.dll`, and put it with `Pausewand.pak` where the mod takes
  DLLs for offline play. No ASI loader is needed then. Choose one way, not both.

Started with online play on, or with a co-op mod (Seamless Coop), the game runs without the menu: Pausewand is for playing alone.

## Another key for the menu

If **Insert** does nothing (another program, such as a keyboard tool or a key remapper, may keep it for itself), choose
another key in a `Pausewand.ini` file next to `Pausewand.asi`:

```ini
[keys]
menu=F8
```

Keys are named as the menu names its shortcuts, in any case: `F1` to `F12`, `Home`, `End`, `Page Up`, `Page Down`,
with `Ctrl+`, `Shift+` or `Alt+` in front if you like (`Ctrl+F8`). A key that types (a letter, a digit, a key of the
numeric keypad such as `Num 0`) needs `Ctrl+` or `Alt+`, so that it still types in a search: `Ctrl+M`, `Alt+0`. `K`,
`P`, `Ctrl+F` and `Ctrl+S` are the menu's own. The key replaces Insert and can no longer be a row's shortcut; the
gamepad's LB + D-pad down still works. `Pausewand.log` says which key it read, or why it kept Insert.

## Update

Replace `Pausewand.asi` and `Pausewand.pak` with the new ones. The menu never writes `Pausewand.pak`: what you set
(switches, shortcuts, saved positions, language) is kept apart, in `%LOCALAPPDATA%\Pausewand\<game>\player.pak` (`<game>` is the
executable's name without `.exe`), and no update touches it. Its `cache/` folder keeps what was read from the game (the
item catalog's names), so that the menu is ready sooner: it is emptied when the game is updated, and the Pausewand page's
Clear the cache button empties it at once.

## Uninstall

Delete `Pausewand.asi` and `Pausewand.pak` (and the ASI loader's DLL, if nothing else uses it). To also forget your
settings, delete `%LOCALAPPDATA%\Pausewand\<game>\`. Modules are copied at launch to `%LOCALAPPDATA%\Pausewand\cache\`,
which can be deleted at any time.

## If something goes wrong

- No `Pausewand.log` at all: the game never loaded `Pausewand.asi`. Check the ASI loader's name and its `global.ini`
  (above, the `plugins` folder).
- `Pausewand.log` says an anti-cheat is loaded and Pausewand stays off: the game is running with its online
  protection, and Pausewand only works in a game played offline, without it. Pausewand never turns an anti-cheat off.
- `Pausewand.log`, next to `Pausewand.asi`, says what the menu found: the graphics API, the modules started, and why a
  module or a feature was not.
- The menu's **Pausewand > Report a bug** page writes a report: the versions, the game's executable size and date, the
  modules installed, the settings kept and the log's last two sessions, the Windows user name left out. **Report on
  GitHub** opens the bug page in your browser with the ticket already written, for you to check and send; **Copy the
  report** puts it on the clipboard, to paste anywhere else. A copy is kept in a `Pausewand\diagnostics` folder next to
  `Pausewand.asi`. The menu itself sends nothing.
- **Where to report a bug:** first through **Report a bug** in the menu. If the menu itself does not work, open an
  issue on [GitHub](https://github.com/EstaxNet/Pausewand/issues) and attach `Pausewand.log` if there is one. Please do
  not report bugs on Nexus Mods: they would be missed there.
- A game update can move what a module relies on. A row the game no longer allows is greyed out with the reason, and
  the menu says when the game changed since its module was made.
- Back up your saves before trying new features.

Pausewand is for single-player games. Do not use it online.
