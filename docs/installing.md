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

- `Pausewand.log`, next to `Pausewand.asi`, says what the menu found: the graphics API, the modules started, and why a
  module or a feature was not.
- The menu's **Pausewand > Report a bug** page writes a report: the versions, the game's executable size and date, the
  modules installed, the settings kept and the log's last two sessions, the Windows user name left out. **Report on
  GitHub** opens the bug page in your browser with the ticket already written, for you to check and send; **Copy the
  report** puts it on the clipboard, to paste anywhere else. A copy is kept in a `Pausewand\diagnostics` folder next to
  `Pausewand.asi`. The menu itself sends nothing.
- A game update can move what a module relies on. A row the game no longer allows is greyed out with the reason, and
  the menu says when the game changed since its module was made.
- Back up your saves before trying new features.

Pausewand is for single-player games. Do not use it online.
