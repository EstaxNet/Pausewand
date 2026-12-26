# Writing a module (SDK 1.7)

A module adds pages to a game's Pausewand menu. It is a Windows x64 DLL that includes one file, `sdk/pausewand.h`,
and exports one function. This guide builds a first module step by step, explains the few rules a module lives by,
then describes every function the menu offers. The header stays the exact reference: each field is commented there.

For a game made with Unreal Engine or CryEngine, you may not need code at all: see [Unreal manifests](manifest.md)
and [CryEngine manifests](cryengine.md).

## What a module is

```mermaid
flowchart LR
    menu["Pausewand.asi<br/>(the menu)"] -->|"pw_module_start(host)"| module["Your module<br/>mymodule.dll"]
    module -->|"host->page, host->toggle, ...<br/>build the pages"| menu
    menu -->|"the player presses a button:<br/>your callback runs"| module
    module -->|"host->read, host->write<br/>change the game"| game["The game's memory"]
```

The menu calls you once; you describe your pages with the functions of `host`, pointing rows at your own variables
and callbacks. From then on the menu draws, navigates and saves settings; your code runs only when the player acts,
or on threads of your own.

## Your first module

### 1. Write it

```cpp
#include <pausewand.h>

namespace {
const PwHost* g_host = nullptr; // the menu's functions, kept for the callbacks
bool g_god = false;             // the switch writes here; read it wherever you need it

void heal(void*)
{
    g_host->notify("Heal: action received"); // a banner on screen, even with the menu closed
}
} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR)
        return false; // a runtime of another major version: do not start
    g_host = host;
    PwPage* page = host->page(host->root, "My game"); // a page on the home page
    host->toggle(page, "Infinite health", &g_god);     // a switch bound to g_god
    host->action(page, "Heal", heal, nullptr);         // a button calling heal()
    return true;
}
```

The switch only flips `g_god`: what "infinite health" means in your game is up to you, typically a thread of yours
that writes the health while `g_god` is true.

### 2. Build it

From the "x64 Native Tools Command Prompt for VS 2022":

```bat
cl /LD /std:c++20 /EHsc /O2 /I path\to\sdk mymodule.cpp /Fe:mymodule.dll
```

Any language that makes a Windows x64 DLL with a C export works; the header is plain C.

### 3. Try it without a game

`build\Release\host_d3d12.exe` opens the menu in a window and loads the modules of its own `Pausewand.pak`:

```powershell
pwfs add build\Release\Pausewand.pak modules mymodule.dll
build\Release\host_d3d12.exe
```

See [Building](building.md#test-hosts) for scripted runs and screenshots.

### 4. Install it in the game

With the game closed: `pwfs add <game folder>\Pausewand.pak modules mymodule.dll`. At the next launch, the "My game"
page is in the menu. `Pausewand.log`, next to `Pausewand.asi`, says `module started: mymodule.dll`, or why the module
was refused.

The full example is `examples/example_module/example_module.cpp`; `examples/item_grid/` shows an item grid. The
player module `modules/unreal_values` is a real module: held values, inventory grids, theme, saved settings.

## The rules

### Lifetime

```mermaid
sequenceDiagram
    participant A as Pausewand.asi
    participant M as Your module
    A->>M: pw_module_start(host), once, on Pausewand's own thread
    M->>A: builds pages, starts its own threads if needed
    M-->>A: true (started) or false (refused, logged)
    loop as long as the game runs
        A->>M: callbacks when the player acts (render thread)
        M->>A: notify, log, read, write (any thread)
    end
    Note over M: never stopped, never unloaded
```

`pw_module_start` is called once, when the game has created its render window, on a thread of Pausewand's own: call
nothing of the game there. Check the version, build your pages, start your threads. Return `false` to refuse to start; the log says so. A module is never stopped
or unloaded: it lives as long as the game.

### Threads

| Functions | May be called from |
|---|---|
| Building the menu: `page`, `toggle`, `slider`, `choice`, `action`, `text`, `info`, `describe`, `decorate`, `dynamic`, `grid`, `tile`, `alternate`, `image`, `loading` | `pw_module_start`, or the fill function of a dynamic page or a grid |
| Everything else (`read`, `write`, `notify`, `log`, `fileRead`...) | any thread, yours included, unless its comment says otherwise |

Your **callbacks** (an action's `run`, a fill, a grid's `run`, a text's `changed`, an info's `value`) run on the
game's render thread, inside its frame. Keep them short, and never wait there for something that needs a next frame:
the game would freeze. Slow work belongs on a thread of yours, which hands its result back through a variable.

```mermaid
flowchart LR
    subgraph render["Game's render thread"]
        cb["Your callbacks:<br/>short, never waiting"]
    end
    subgraph yours["Your threads"]
        work["Slow work: scans, game calls,<br/>holding values"]
    end
    cb -->|"sets a flag"| work
    work -->|"writes a variable<br/>a row points to"| cb
```

### Memory

Texts are UTF-8, and the menu copies them unless the header says otherwise. What a row points to (a `bool`, a
`float`, an index, a text buffer, your `user` pointer) stays in your memory, alive as long as the row: for a dynamic
page, until it is rebuilt. Globals, or objects you never free, are the simple way.

### Versions

`host->version` is the runtime's `PW_SDK_VERSION`, major version in the high 16 bits. Refuse to start if the major
version differs. Every 1.x keeps the fields of `PwHost` as they are and only adds new ones at the end. A function
added after 1.0 is marked "since 1.1" to "since 1.7" in the header: ask for it with `PW_HAS(host, field)` before calling it, and your
module also starts on an older runtime, without that function.

```cpp
if (PW_HAS(host, gameVersion))
    host->gameVersion("1.2.0");
```

## The menu's structure

```mermaid
flowchart TD
    root["host->root<br/>(home page)"] --> page["page: My game"]
    root --> world["page: World"]
    page --> t1["toggle: Infinite health"]
    page --> a1["action: Heal"]
    page --> s1["slider: Game speed"]
    page --> sub["page: Teleport"]
    root --> grid["grid: Add items"]
    grid --> tiles["tiles, rebuilt by fill<br/>about once a second"]
    sub --> dyn["dynamic page:<br/>rebuilt at each opening,<br/>then about once a second"]
```

Pages hang from `host->root` or from each other. Rows belong to a page, in the order you add them. A **dynamic page**
or a **grid** is filled by a function of yours, called when it opens, after an action, and about once a second while it
is open, for lists known only in game.

## The functions

### Building the menu

| Function | What it adds |
|---|---|
| `page(parent, title)` | A page, opened from `parent` (`host->root` for the home page). The same title gives the same page: `page(host->root, "Pausewand")` adds rows to the menu's own page, after its language and pinned options. |
| `toggle(page, label, &value)` | A switch, bound to a `bool`. |
| `slider(page, label, &value, min, max, step)` | A slider, bound to a `float`; Enter types a number between `min` and `max`. |
| `choice(page, label, &index, options, count)` | A choice among options, bound to an index. |
| `factor(page, label, &value, steps, count)` | Since 1.11 (`PW_HAS`): a multiplier, bound to a `float`: Left and Right go through its steps (1, 1.5, 2, 5: shown ×1, ×1.5...), Enter types any number between the least and the most of them, two decimals, which is a step too from then on (the last ten). |
| `action(page, label, run, user)` | A button: `run(user)` on the render thread. |
| `text(page, label, buffer, size, changed, user)` | A text field the player types in. |
| `info(page, label, value, user)` | A value read from the game, written by `value` at each display. |
| `describe(page, text)` | An explanation under the last row added; in a grid's fill, the last tile's description, shown beside the grid when it has focus and on hover. |
| `decorate(page, icon, subtitle)` | A page's icon (`player`, `inventory`, `add`, `world`, `settings`, `status`, `search`; `radar` since 1.2) and its line under the title. |
| `dynamic(parent, title, fill, user)` | A page rebuilt at each opening, after an action, and about once a second while it is open. |
| `section(page, title, label)` | Since 1.7 (`PW_HAS`): files the row `label` of `page` under the section `title` (the same title again adds to it); a section shows its rows by kind (values, sliders and choices, what acts once, switches), in the order named within a kind. The page then shows its rows under headings the player opens and closes, those no section names under a last one, "Other"; a page none names a row of shows no headings. A label naming no row of the page is ignored, so a module may give the same sections to each of its pages. The title is translated like a row's label. Older runtimes: no sections, the rows as before. |

Every switch, slider, choice and multiplier is saved with the player's settings and put back at the next launch, except on
dynamic pages, which are rebuilt each time. The player can
also pin a row to see it over the game, and give a switch or an action a key shortcut: your module has nothing to do.

### Item grids

```mermaid
sequenceDiagram
    participant P as Player
    participant A as Menu
    participant M as Your module
    P->>A: opens the grid
    A->>M: fill(page, user)
    M->>A: tile, image, describe, for each item
    P->>A: searches, checks tiles, picks a quantity
    P->>A: Enter
    A->>M: run(user, tiles, count, quantity)
    Note over A,M: fill again about once a second while open
```

`grid(parent, title, verb, fill, run, user)` creates a grid. The player searches it by typing, filters it by group,
checks tiles and chooses a quantity; Enter calls `run` with the checked tiles, or the focused one, by their index in
the order `fill` added them. In `fill`:

- `tile(page, title, group, note, badge, locked)` adds a tile: `group` files it ("Potions"), `note` shows in a corner
  ("x 5"), `badge` too ("QUEST"); a locked tile is shown but never acted on;
- `image(page, texture)` gives it the game's own picture (its Direct3D texture);
- `pixels(page, key, rgba, width, height)` (since 1.5) gives it a picture the module made itself, from a game file it
  decoded: 8-bit RGBA, 1024 pixels at most each way. The menu copies it the first time a key is given and keeps it;
  later fills pass the key with null pixels. It becomes a texture only when shown;
- `describe(page, text)` gives it a description, lines separated by `\n`: the game's text for the item, and anything
  worth knowing (its weight, its price);
- `loading(page, text)` shows what is still loading, with a spinner, until a fill gives none.
- `tilesShown(page, tiles, capacity)`, since 1.10 (`PW_HAS(host, tilesShown)` first): the tiles the player sees, then those
  after them in the order shown, by their index in the fill before this one; 0 at the page's opening. Pictures that are long
  to load: these first, the rest after, and nothing while the page is closed.

`alternate(grid, verb, run, user)` adds a second command, on Delete ("Remove" where Enter adds). `keep(texture)` hands
a texture to the menu as soon as it exists: in Direct3D 12 the menu copies it at once, since games free textures they
no longer show.

### Reading and changing the game

| Function | Role |
|---|---|
| `find(pattern)` | The address of the first match of a byte signature (`"48 8B ?? 05"`, `??` for any byte) in the executable's code, or 0. |
| `read(address, out, size)` / `write(address, data, size)` | Read and write the game's memory: `false` on an invalid address, never a crash. `write` also works on code. |
| `window()` | The game's window (an `HWND`). |

### Talking to the player

| Function | Role |
|---|---|
| `log(host, text)` | A line in `Pausewand.log`, prefixed with your module's name. |
| `notify(text)` | A banner on screen for a few seconds, even with the menu closed. |
| `language()` / `translate(english)` | The menu's language (`"en"`, `"fr"`...), and the translation of a text the menu knows. |
| `unavailable(label, reason)` | Greys out a row the game version does not allow, with the reason. |
| `theme(text, folder)` | The menu's look for this game: see [Themes](themes.md). |
| `artwork(texture)` | Since 1.1 (`PW_HAS`): a game texture at the top of the right panel, given to `keep` first. A theme's own `artwork` image comes first. |
| `gameVersion(text)` | Since 1.1 (`PW_HAS`): the game's version as the game shows it ("1.2.0"), at the bottom right of the menu beside the menu's own. Without it, the executable's version, when it is short and readable. |
| `atTitle(atTitle)` | Since 1.6 (`PW_HAS`): whether the game shows its title screen (no game played: no character yet) or a game is played. While at the title screen, menu closed, the menu shows Pausewand's logo in the screen's top right corner, so that the player sees it is there. Say it when it changes; nothing is shown until a module says it. Any thread. |
| `supportVersion(text)` | Since 1.3 (`PW_HAS`): the version of what makes the menu work with this game (its manifest, theme and pack: "1.2.0"), apart from the menu's and the game's, at the bottom right of the menu. |

### Keeping files and reading input

| Function | Role |
|---|---|
| `fileRead`, `fileWrite`, `fileList` | The menu's files ("teleport/MyGame.txt", `/` between folders). Reads look in the player's store first, then in `Pausewand.pak`; writes go to the player's store, which no update touches. Ship default files in the pack; the player's version, once written, comes first. Files under `cache/` are what the module read from the game and can read again: the menu removes them when the game's executable changes, or when the player asks. |
| `menuOpen()` | Whether the menu is open: its keys then belong to the menu. |
| `holdInput(bool)` / `pointerMotion(&dx, &dy)` | Take the keyboard and mouse from the game (for a free camera), then give them back. |

### Drawing over the game and sounds

Since 1.2 (`PW_HAS(host, overlay)` first). A module draws over the game while the menu is closed: markers, arrows, a
radar.

| Function | Role |
|---|---|
| `overlay(draw, user)` | `draw(canvas, user)` is called at each frame the menu is closed, on the render thread. Keep it quick: read what it shows on your own thread, and only draw there. One per module: another call replaces it, a null `draw` takes it away (a frame under way may still call the old one once: keep `user` alive). While one is set, the menu draws at every frame of the game: set it only while there is something to show. |
| `canvasInfo(canvas, &width, &height, &scale)` | The screen's size, and the menu's scale (1 at 1080 pixels of height): sizes multiplied by it look the same everywhere. |
| `drawLine`, `drawCircle`, `drawRect` | Colors `0xAABBGGRR`; a thickness of 0 fills a circle or a rectangle, and draws a line 1 pixel thick (its least). |
| `drawText(canvas, x, y, text, color, size, align)` | UTF-8 in the menu's font, outlined so that it reads over any scene; `align` 0 left, 1 centered, 2 right. |
| `tone(frequency, milliseconds, volume)` | Since 1.2 (`PW_HAS(host, tone)`): a short beep made by the menu, no file needed: a detector's, an alert's. 200 to 4000 Hz, 10 to 2000 ms, volume 0 to 1; up to 8 play at once, more are not played. Any thread. |

```cpp
void drawMarker(PwCanvas* canvas, void*)
{
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    g_host->drawCircle(canvas, width / 2, height / 2, 14 * scale, 0xFF3FC8FF, 2 * scale);
    g_host->drawText(canvas, width / 2, height / 2 + 20 * scale, "Chest  23 m", 0xFFFFFFFF, 18 * scale, 1);
}

// When the player switches the marker on; overlay(nullptr, nullptr) when off.
if (PW_HAS(host, overlay))
    host->overlay(drawMarker, nullptr);
```

The example module (`examples/example_module`) has a marker to show or hide, and a beep.

### Drawing pages: a map

Since 1.8 (`PW_HAS(host, canvasPage)` first). A page whose whole content the module draws: a map, a plan. The menu
keeps its frame, its rail of pages on the left and Esc to leave; the rest is the module's. The same drawing functions
as an overlay's draw there, their coordinates starting at the content's top left (`canvasInfo` gives its size).

| Function | Role |
|---|---|
| `canvasPage(parent, title, draw, nav, user)` | The page. `draw(canvas, user)` at each frame it is shown, `nav(key, user)` for each key pressed on it: `PW_NAV_UP`, `DOWN`, `LEFT`, `RIGHT` (the arrows), `SELECT` (Enter), `CHECK` (Space), `NEXT` and `PREVIOUS` (Tab, Shift+Tab: another layer), `MORE` and `LESS` (+ and -: zoom), `ERASE` (Backspace, since 1.9). Both on the render thread, quick. Called as the building functions are. |
| `drawImage(canvas, texture, x0, y0, x1, y1, u0, v0, u1, v1, tint)` | A picture over a box, its part `u0,v0`-`u1,v1` (0 to 1: a map's tile out of a larger picture), tinted (`0xFFFFFFFF` as it is): a game texture as `image()` takes it, or what `picture()` gave. False when it cannot be drawn this frame: draw something else there. |
| `picture(key, rgba, width, height)` | A picture from your own pixels (a game file you read and decoded), kept per key, 1024 at most each way: give the pixels the first time, null after. |
| `canvasPointer(canvas, &x, &y, &clicks, &wheel)` | Where the pointer is on the canvas (-1, -1 outside), what was clicked at this frame (bit 0 left, bit 1 right), whether the left button is held down now (bit 2, wherever the pointer is: a drag), and the wheel's notches since the last frame: on a drawing page the wheel is not the menu's navigation, it is yours (a map zooms with it). |
| `canvasText(canvas, buffer, capacity, typing)` | Since 1.9 (`PW_HAS(host, canvasText)` first). What the player typed on the page since its last draw (UTF-8, in their keyboard layout), copied into `buffer`; returns its whole size. Give `typing` nonzero while the page takes text (a search being typed): + and - are then typed, not given as `MORE` and `LESS`. Space stays `CHECK` and Backspace `ERASE`. |
| `forgetPicture(key)` | Gives a `picture()` back: its pixels freed, its texture let go. What `picture()` gave for it must not be drawn after; the key may be given again, as a new picture. For a module making many large pictures (map tiles), to keep only those it shows. |
| `drawLoading(canvas, text)` | The menu's own loading view, its spinner and a text under it in the theme, as the item pages show while they read: over the canvas while something is still being read. |

The third example (`examples/map_page`) is a small map of its own: a picture from its pixels for the land, places to
click, the player, the arrows or a drag with the left button to move, + and - and the wheel to zoom, Enter back to the player.

### Creator tools

`capture`, `activate`, `pointer` and `play` are for tools and automatic tests: a screenshot, the window in the
foreground, a simulated cursor, navigation played in the menu. A module for players does not need them.

## Shipping

A module goes in the `modules/` folder of the game's `Pausewand.pak`, with its fonts and files. Players install the
pack and the ASI as described in [Installing](installing.md).

Two rules hold for every module: **no network access** (the runtime never connects anywhere, and a module must not
either), and **single-player games only** (no module for a competitive online game).
