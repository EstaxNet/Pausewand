/* SPDX-License-Identifier: MIT (sdk/LICENSE): include it in modules of any license, closed ones too. */
/* Pausewand SDK 1.x: the C interface between the menu and its modules.
 *
 * A module is a DLL in the modules/ folder of Pausewand.pak, next to Pausewand.asi (added with the pwfs tool). It exports
 *
 *     PW_EXPORT bool pw_module_start(const PwHost* host);
 *
 * Life: pw_module_start is called once, when the game has created its render window, on a thread of Pausewand's own (call
 * nothing of the game there). It checks the version, builds its pages and starts its own threads if it needs any; false
 * means it did not start (said in the log).
 * A module is never stopped or unloaded: it lives as long as the game.
 *
 * Threads: the functions that build the menu (page, toggle, slider, choice, factor, action, dynamic, grid, tile, alternate, image,
 * loading, describe, decorate, text, info, section) are called only in pw_module_start, or in the fill function of a
 * dynamic page or an item grid. Every other function may be called from any thread, the module's own included, unless
 * its comment says otherwise. Rows' callbacks (actions, fill, run, changed, value) run on the game's render thread: they
 * must be quick, and must never wait for the next frame (capture would deadlock there).
 *
 * Memory: strings are UTF-8, copied by the menu unless said otherwise. What a row points to (a bool, a float, an index,
 * a text buffer, `user`) stays in the module's memory, alive as long as the row: for a dynamic page, until it is rebuilt.
 *
 * Versions: PwHost.version is the runtime's PW_SDK_VERSION. A module refuses to start if the major version differs.
 * Every 1.x keeps the fields below as they are and only adds new ones after them: PW_HAS(host, field) tells whether the
 * runtime has a field newer than the module's minimum, so that a module built with 1.2 can still start on a 1.0 runtime.
 */
#ifndef PAUSEWAND_H
#define PAUSEWAND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define PW_EXPORT extern "C" __declspec(dllexport)
extern "C" {
#else
#define PW_EXPORT __declspec(dllexport)
#endif

#define PW_SDK_VERSION_MAJOR 1
#define PW_SDK_VERSION_MINOR 11
#define PW_SDK_VERSION ((PW_SDK_VERSION_MAJOR << 16) | PW_SDK_VERSION_MINOR)

typedef struct PwPage PwPage;
/* Where an overlay or a drawing page draws, during its draw call only (see overlay, canvasPage). */
typedef struct PwCanvas PwCanvas;

/* The keys a drawing page gets (canvasPage's nav): the arrows, Enter, Space, Tab and Shift+Tab, + and -, Backspace (since
 * 1.9). */
enum {
    PW_NAV_UP, PW_NAV_DOWN, PW_NAV_LEFT, PW_NAV_RIGHT, PW_NAV_SELECT,
    PW_NAV_CHECK,    /* Space */
    PW_NAV_NEXT,     /* Tab: the next layer, kind */
    PW_NAV_PREVIOUS, /* Shift+Tab */
    PW_NAV_MORE,     /* +: zoom in */
    PW_NAV_LESS,     /* -: zoom out */
    PW_NAV_ERASE,    /* Backspace (since 1.9): what canvasText gave, one character less */
};

typedef struct PwHost {
    /* Size of the structure on the runtime side: fields added later lie beyond it. */
    uint32_t size;
    /* PW_SDK_VERSION of the runtime. Refuse to start if the major version differs. */
    uint32_t version;
    /* Home page of the menu. */
    PwPage* root;

    /* The same title under the same parent gives the same page: the menu's own, "Pausewand", takes a module's rows
     * after its language and pinned options (before 0.2.1, a second page of that title). */
    PwPage* (*page)(PwPage* parent, const char* title);
    /* Values stay in the module's memory, which must keep them alive. The labels and a choice's options are copied. */
    void (*toggle)(PwPage* page, const char* label, bool* value);
    void (*slider)(PwPage* page, const char* label, float* value, float min, float max, float step);
    void (*choice)(PwPage* page, const char* label, int* index, const char* const* options, int count);
    void (*action)(PwPage* page, const char* label, void (*run)(void* user), void* user);

    /* Line in the Pausewand.log log, prefixed with the module name. */
    void (*log)(const struct PwHost* host, const char* text);

    /* Address of the first occurrence of the signature ("48 8B ?? 05") in the code
     * of the game executable, or 0. */
    uintptr_t (*find)(const char* pattern);
    /* Read and write the game's memory. Return false on an invalid address
     * instead of crashing. Writing also works on code. */
    bool (*read)(uintptr_t address, void* out, size_t size);
    bool (*write)(uintptr_t address, const void* data, size_t size);

    /* banner shown on screen for a few seconds, even with the menu closed. Usable from any thread. */
    void (*notify)(const char* text);

    /* the game window (an HWND), to post input messages to it. */
    void* (*window)(void);
    /* Creator tool: saves the next frame shown, menu included, as a PNG file (UTF-8 path), keeping one pixel out of
     * `step` in each direction. HDR is brought back to SDR. Waits up to 5 seconds for a frame: never call
     * it from an action, which runs on the render thread. */
    bool (*capture)(const char* path, int step);
    /* makes the game believe its window is in front, so that it takes keys posted to `window`
     * without stealing the player's focus. Creator tool: turn it off when done. */
    void (*activate)(bool active);
    /* Creator tool: while active, the cursor position the game reads, in window client pixels.
     * The player's real cursor does not move. */
    void (*pointer)(int x, int y);

    /* page rebuilt each time it opens, after an action, and about once a second while it is open, for lists known only
     * at runtime: `fill` adds its rows to `page` (toggle, action...). Called on the render thread while the menu is open; the values it points to must stay
     * alive until the page is rebuilt. */
    PwPage* (*dynamic)(PwPage* parent, const char* title, void (*fill)(PwPage* page, void* user), void* user);
    /* Creator tool: plays navigation letters on the menu at the next frame, as a player would: u d l r (directions),
     * s (select), b (back), x (open or close). For automated tests and creator tools. Any thread. */
    void (*play)(const char* letters);

    /* a line saying what the last row added to `page` does, shown under its label and in its detail. In an item grid's
     * fill: the last tile's description, shown beside the grid when it is focused and on hover. */
    void (*describe)(PwPage* page, const char* text);
    /* the page's icon (player, inventory, add, world, settings, status, search, map; radar and summon since 1.2; loot: a
     * menu draws none it does not know) and a line under its title; either may be null or empty. */
    void (*decorate)(PwPage* page, const char* icon, const char* subtitle);
    /* item grid: a page rebuilt when it opens and about once a second while open, whose `fill` adds tiles.
     * The player searches it by typing, filters it by group, checks tiles and picks a quantity; Enter calls `run`
     * with the checked tiles, or the focused one, given by their index in the order `fill` added them. `verb` names
     * what run does ("Add"). Both run on the render thread. */
    PwPage* (*grid)(PwPage* parent, const char* title, const char* verb, void (*fill)(PwPage* page, void* user),
                    void (*run)(void* user, const size_t* tiles, size_t count, int quantity), void* user);
    /* a tile of an item grid, from its fill. `group` files it ("Potions"), `note` shows in its corner ("x 5"),
     * `badge` too, in its place ("QUEST"); a locked tile is shown but never acted on. Strings may be null. */
    void (*tile)(PwPage* page, const char* title, const char* group, const char* note, const char* badge, bool locked);
    /* a second command for an item grid, on the Delete key and a second button ("Remove" where Enter adds). */
    void (*alternate)(PwPage* grid, const char* verb, void (*run)(void* user, const size_t* tiles, size_t count, int quantity),
                      void* user);
    /* the picture of the last tile added: the game's own Direct3D texture (an ID3D11Resource, or an ID3D12Resource
     * in the state for pixel shaders), drawn as it is. The menu only reads it and never releases it: it must live as
     * long as the game. Anything else is ignored. */
    void (*image)(PwPage* page, void* texture);
    /* hands the menu a game texture (as for image) as soon as it exists, from any thread. In D3D12 the menu copies
     * it at once, then shows its copy: the game may free its own afterwards. Call it before the first image() of it. */
    void (*keep)(void* texture);
    /* what is still loading on this page, from its fill ("Reading the items carried"): a spinner shows with the
     * text until a fill gives none. */
    void (*loading)(PwPage* page, const char* text);
    /* the menu's look, for the game the module serves: a theme's text and the folder its font files are relative to
     * (UTF-8). "key value" lines, # for comments, every key optional:
     *   name <words>                              shown under the brand
     *   font.display | font.body | font.strong <TrueType file>
     *   artwork <PNG or JPEG file>                drawn at the top of the right panel (since 1.1)
     *   logo <PNG or JPEG file>                   the game's name, in the middle of the menu's top band (since 1.1)
     *   display.case upper|normal, display.tracking <ems>, title.gradient <top color> <bottom color>
     *   motif plain|diamond|ring|notch            how focus, checks, the chosen group and the brand mark are drawn
     *   radius.frame | radius.card | radius.tile | radius.chip | radius.button <pixels at 1080 lines>
     *   colors, #RRGGBB or #RRGGBBAA: panel frame card card.focus well chip tile tile.checked border border.strong focus
     *   checked.border text title muted faint accent on.accent on on.text on.fill on.border primary primary.text
     *   primary.border danger danger.text danger.border chip.on chip.on.text chip.on.border badge badge.text warn
     *   warn.text glow
     * Returns false if the text is malformed (the reason goes to the log), and the look stays. Any thread; in place at
     * the next frame. */
    bool (*theme)(const char* text, const char* folder);
    /* the menu's language: "en", "fr", "de", "es", "it", "pl", "ru", "ja", "ko", "zh", "pt", "cs", "hu", "uk",
     * "sr", "tr", "ar", "th", "vi" or "zh-Hant" (compare it whole, never its first two letters). It may change while the
     * game runs (the player's choice): ask it when it matters. */
    const char* (*language)(void);
    /* an English text of the menu's vocabulary in the menu's language ("Add items", "Items: {}"), or the text
     * itself when the menu has no translation for it. The pointer lives as long as the game. */
    const char* (*translate)(const char* english);
    /* greys out what the menu shows under `label`, on every page: a row, a page's entry or a grid's command (its
     * verb). `reason` shows in its place ("Not available in this game version"), translated like any English text of
     * the menu's vocabulary; acting on it does nothing (a page's entry still opens). For what the game version lacks,
     * found out after start. A null or empty reason makes it available again. Any thread; in place at the next frame. */
    void (*unavailable)(const char* label, const char* reason);
    /* a text the player types (a name): Enter starts typing, Enter keeps it, Esc gives up. The menu writes it into
     * `buffer` (UTF-8, `size` bytes with the final zero, cut between characters), then calls `changed`, which may be
     * null. Both on the render thread. The buffer must stay alive as long as the row. The player may give it a
     * shortcut: with the menu closed, it keeps the text again as it is, and `changed` is called (an amount added). */
    void (*text)(PwPage* page, const char* label, char* buffer, size_t size, void (*changed)(void* user), void* user);
    /* the menu's files ("modules/MyGame.pwpack", "teleport/MyGame.txt"; '/' between folders): what is shipped in
     * Pausewand.pak next to the ASI (modules, packs, fonts, images), which an update replaces, under what the player
     * made, kept apart in their own store, which no update touches. fileRead copies up to `capacity` bytes into `buffer`
     * (which may be null to ask the size) and returns the file's size, or (size_t)-1 if there is none: the player's file
     * if there is one, else the shipped one. fileWrite adds or replaces a file in the player's store, saved within a
     * second. fileList calls `each` with every name in either that starts with `prefix`. Any thread. Files under
     * "cache/" are what a module read from the game and can read again: the menu removes them when the game's
     * executable changes, or when the player asks. A theme's fonts and
     * images (theme()) are looked up in the files first, under `folder`. */
    size_t (*fileRead)(const char* name, void* buffer, size_t capacity);
    bool (*fileWrite)(const char* name, const void* data, size_t size);
    void (*fileList)(const char* prefix, void (*each)(const char* name, void* user), void* user);
    /* whether the menu is open: its keys are then the menu's, not the module's. Any thread. */
    bool (*menuOpen)(void);
    /* while held, the game gets neither keyboard nor mouse (as when the menu is open), and the module reads them:
     * the keyboard with GetAsyncKeyState, the mouse with pointerMotion (its motion since the last call, in Raw Input
     * counts; 0 in games that do not read Raw Input). Give it back when done. Any thread. */
    void (*holdInput)(bool hold);
    void (*pointerMotion)(long* dx, long* dy);
    /* a value read from the game (a level): `value` writes it into `buffer` (UTF-8, `size` bytes with the final zero)
     * each time the row is drawn, on the render thread, so it must be quick (a value read earlier). It can be pinned. */
    void (*info)(PwPage* page, const char* label, void (*value)(void* user, char* buffer, size_t size), void* user);
    /* since 1.1 (PW_HAS(host, artwork) first): a picture of the game at the top of the right panel, under the selected
     * row's name. A game texture as for image(), given to keep() first; wide (16:9), cropped to the panel. A theme's
     * artwork image comes first. Null takes it away. Any thread; in place at the next frame. */
    void (*artwork)(void* texture);
    /* since 1.1 (PW_HAS(host, gameVersion) first): the game's version as the game itself shows it ("1.2.0"), at the
     * bottom right of the menu beside the menu's own. Without it, the menu shows the executable's version when that one
     * is short and readable. Any thread. */
    void (*gameVersion)(const char* text);
    /* since 1.2 (PW_HAS(host, overlay) first): drawing over the game while the menu is closed (markers, a radar).
     * `draw` is called at each frame the menu is closed, on the render thread, with a canvas valid during the call
     * only: it must be quick (what it shows read earlier, on the module's own thread). Under the pinned options and
     * the banners. One per module: another call replaces it, a null `draw` takes it away (a frame
     * under way may still call the old one once: keep `user` alive). Any thread. While one is set,
     * the menu draws at every frame of the game: set it only while there is something to show. */
    void (*overlay)(void (*draw)(PwCanvas* canvas, void* user), void* user);
    /* The canvas's size in pixels, and the menu's scale (1 at 1080 pixels of height): sizes multiplied by it look the
     * same on every screen. */
    void (*canvasInfo)(PwCanvas* canvas, float* width, float* height, float* scale);
    /* Colors are 0xAABBGGRR (0xFF0000FF: opaque red). Sizes in pixels; a `thickness` of 0 fills a circle or a
     * rectangle, and draws a line 1 pixel thick (its least). */
    void (*drawLine)(PwCanvas* canvas, float x0, float y0, float x1, float y1, uint32_t color, float thickness);
    void (*drawCircle)(PwCanvas* canvas, float x, float y, float radius, uint32_t color, float thickness);
    void (*drawRect)(PwCanvas* canvas, float x0, float y0, float x1, float y1, uint32_t color, float rounding, float thickness);
    /* UTF-8 text in the menu's font, `size` pixels high, from (x, y) its top; `align` 0 left of x, 1 centered on x, 2
     * right of x. A dark outline keeps it readable over any scene. */
    void (*drawText)(PwCanvas* canvas, float x, float y, const char* text, uint32_t color, float size, int align);
    /* since 1.2 (PW_HAS(host, tone) first): a short sound made by the menu (no file), `frequency` in Hz (200 to 4000),
     * `milliseconds` (10 to 2000), `volume` 0 to 1; up to 8 may play at once, more are not played. Any thread. */
    void (*tone)(float frequency, int milliseconds, float volume);
    /* since 1.3 (PW_HAS(host, supportVersion) first): the version of what makes the menu work with this game (its
     * manifest, theme and pack: "1.2.0"), apart from the menu's own and the game's, at the bottom right of the menu.
     * Any thread. */
    void (*supportVersion)(const char* text);
    /* since 1.4 (PW_HAS(host, addTranslations) first): a game's own texts in the player's languages, as its
     * translations file holds them: each English text alone on a line, then its translations indented, a language
     * code first ("  fr Révéler le bestiaire"), "\n" for a line break, "#" for a comment. `translate` and every
     * text the menu shows then use them; the menu's own translation of a text comes first. Any thread, before the
     * texts show. */
    void (*addTranslations)(const char* text);
    /* since 1.5 (PW_HAS(host, pixels) first): the picture of the last tile added, from pixels the module made itself (a
     * game file it read and decoded) rather than a game texture: `width` x `height` RGBA, 8 bits per channel, rows packed,
     * 1024 at most each way. The menu keeps one picture per `key` and copies the pixels the first time; later calls with
     * that key may pass null pixels. Made into a texture only when shown. In a grid's fill (render thread). */
    void (*pixels)(PwPage* page, const char* key, const void* rgba, int width, int height);
    /* since 1.6 (PW_HAS(host, atTitle) first): whether the game shows its title screen (no game played: no character
     * there yet) or a game is played. The menu shows Pausewand's logo in the screen's top right corner, menu closed,
     * while the game is at its title screen, so that the player sees the menu is there. Said when it changes; nothing
     * is shown until a module says it. Any thread. */
    void (*atTitle)(bool atTitle);
    /* since 1.6 (PW_HAS(host, holdDrawing) first): while held, the menu draws nothing (no menu, logo, banner nor
     * overlay), does not open and its shortcuts do nothing, all without a word: for a game where Pausewand's first
     * drawing before the game runs leaves it unseen for the session. Held from pw_module_start: the Pausewand page offers
     * no title screen's logo either. Any thread. */
    void (*holdDrawing)(bool hold);
    /* since 1.7 (PW_HAS(host, section) first): files the row `label` of `page` under the section `title` (made the first
     * time; the same title again adds to it); a section shows its rows by kind (values, sliders and choices, what acts
     * once, switches), in the order named within a kind. The page then shows its rows under headings
     * the player opens and closes, those no section names under a last one, "Other"; a page with none shows no
     * headings. A label naming no row of `page` is ignored, so the same sections may be given to several pages. The
     * title is translated like a row's label. Called as the building functions are (see Threads). */
    void (*section)(PwPage* page, const char* title, const char* label);
    /* since 1.8 (PW_HAS(host, canvasPage) first): a drawing page (a map) under `parent`: its whole content is what `draw`
     * draws, called at each frame the page is shown, on the render thread, with a canvas valid during the call only;
     * its coordinates start at the content's top left (canvasInfo: its size). The keys the player presses on it go to
     * `nav` (a PW_NAV_ value), on the render thread too; Esc leaves it. Quick, both: what they show read earlier. Called
     * as the building functions are (see Threads). */
    PwPage* (*canvasPage)(PwPage* parent, const char* title, void (*draw)(PwCanvas* canvas, void* user),
                          void (*nav)(int key, void* user), void* user);
    /* A picture over the box x0,y0-x1,y1 of a drawing page's canvas, its part u0,v0-u1,v1 (0 to 1), tinted (0xFFFFFFFF:
     * as it is): a game texture, as image() takes it, or what picture() gave. False when it cannot be drawn this frame
     * (not made yet): draw something else there. Only in a drawing page's or an overlay's draw. */
    bool (*drawImage)(PwCanvas* canvas, void* texture, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                      float v1, uint32_t tint);
    /* A picture from pixels the module made (as pixels() takes them, kept per `key`, 1024 at most each way), for
     * drawImage: the same key gives the same picture, its pixels copied the first time only (null pixels after).
     * Null when refused. Render thread. */
    void* (*picture)(const char* key, const void* rgba, int width, int height);
    /* Where the pointer is over a drawing page's canvas (its coordinates; -1, -1 outside it), and what was clicked at
     * this frame: bit 0 the left button, bit 1 the right one; bit 2 the left button held down now, wherever the pointer
     * is (a drag; since SDK 1.8); `wheel` the wheel's notches since the last frame (up: positive). Any pointer may be
     * null. Only in a drawing page's draw. */
    void (*canvasPointer)(PwCanvas* canvas, float* x, float* y, int* clicks, int* wheel);
    /* The menu's own loading view in a drawing page's canvas: its spinner and `text` (UTF-8) under it, in the theme, as
     * its item pages show while they read. Draw it over what is shown while something is still read. Only in a drawing
     * page's draw. */
    void (*drawLoading)(PwCanvas* canvas, const char* text);
    /* A picture() given back by its key: its pixels freed, its texture let go; what picture() gave for it must not be
     * drawn after. The key may be given again (a new picture). For a module making many large pictures (map tiles),
     * to keep only those it shows. Render thread. */
    void (*forgetPicture)(const char* key);
    /* since 1.9 (PW_HAS(host, canvasText) first): what the player typed on a drawing page since its last draw (UTF-8, in
     * the player's keyboard layout: letters, digits, signs; a script's "/text/" too), copied into `buffer` up to
     * `capacity` bytes; returns its whole size. `typing` nonzero: the page takes text, from the next frame on + and - are
     * typed rather than given as PW_NAV_MORE and PW_NAV_LESS (Space stays PW_NAV_CHECK, Backspace PW_NAV_ERASE). Only in
     * a drawing page's draw. */
    size_t (*canvasText)(PwCanvas* canvas, char* buffer, size_t capacity, int typing);
    /* since 1.10 (PW_HAS(host, tilesShown) first): which tiles of an item grid the player sees, from its fill: those on
     * screen before this fill, then those after them in the order shown (their filter, search and order applied), by
     * their index in the fill before, `capacity` at most; returns how many (0 at the page's opening). For pictures that
     * are long to load: these first. */
    size_t (*tilesShown)(PwPage* page, size_t* tiles, size_t capacity);
    /* since 1.11 (PW_HAS(host, factor) first): a multiplier of the game's own values, bound to a float. Left and Right go
     * through its `count` `steps`, copied by the menu, in their order (1, 1.5, 2, 5: shown x1, x1.5...); Enter types any
     * number between the least and the most of them, two decimals, a step too from then on (the last ten). `value` is
     * written on the render thread. Saved with the player's settings, as the text a choice of the same factors had. */
    void (*factor)(PwPage* page, const char* label, float* value, const float* steps, int count);
} PwHost;

typedef bool (*PwModuleStart)(const PwHost* host);

/* Whether the runtime's PwHost has `field`: one added in a later 1.x lies beyond an older runtime's size. */
#define PW_HAS(host, field) ((host)->size >= offsetof(PwHost, field) + sizeof((host)->field))

#ifdef __cplusplus
}
#endif

#endif
