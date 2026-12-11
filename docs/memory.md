# Memory manifests

Some engines keep no names to read: no reflection, no console, no script to run. For such a game the generic module
`memory_values` builds the menu from a **manifest** that says where each value lies in memory: a global found from the
executable's own code, then pointers followed from it. No code to build: a text file, sealed with the game's theme like
an [Unreal manifest](manifest.md).

## How it works

- **Bases.** A `base` line names a global the game's code reads, by a signature of that code: bytes, `??` for any
  byte. At start, the module looks for the signature's first match in the executable's code; the 32-bit displacement
  inside it, added to the end of the instruction, is the global's address. A game update that moves the global keeps
  the signature working as long as the code around it stays the same; a signature not found is said once in the log,
  and its rows do nothing.
- **Places.** A row's place is a base's name, maybe plus an offset (`Flags+C`: the global itself, 12 bytes on), then
  offsets read through pointers: `Data 8 6C` reads the pointer at `Data`, then the one 8 bytes into what it points at,
  and stops 0x6C bytes into that. A pointer that is null or unreadable (no save loaded yet) leaves the row waiting:
  nothing is written.
- **Reads and writes** go through the process's own handle: a page freed meanwhile fails the call instead of the game.

## Lines

```
game My Game
exe MyGame.exe
engine memory
version 1.0.0
translations MyGame.lang

base Data 48 8B 05 ?? ?? ?? ?? 48 85 C0 74 05
base Flags disp=2 next=7 80 3D ?? ?? ?? ?? 00

show Gold int Data 8 6C
amount "Gold to add" default=1000 Data 8 6C
hold Invincible Flags+C byte:1
```

| Line | What it does |
|---|---|
| `base <name> [disp=<n>] [next=<n>] <signature>` | A global's address: the signature's first match, plus `next` (the instruction's end, 7 by default), plus the 32-bit displacement `disp` bytes into the match (3 by default). |
| `hold <label> <place> <byte:<n>\|int:<n>\|float:<x>>` | A switch on the Player page keeping that value there while on (one byte, or four), written again a few times a second (a load remakes the object); the game's own given back when off. |
| `show <label> <byte\|int\|float> <place>` | A value at the top of the Player page, read once a second. |
| `amount <label> default=<n> <place>` | An amount typed on the Player page, added to the int there at each Enter (a negative one takes away; never below 0). |
| `describe <row text> <line>` | An explanation under that row. |
| `section <title> <row text>...` | Those rows under a heading the player opens and closes. |

The header lines (`game`, `exe`, `engine memory`, `version`, `theme`, `translations`, `build`, `requires`) are those of
every manifest. `pwcheck <manifest>` reads one as the module does.
