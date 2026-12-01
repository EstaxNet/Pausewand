# Themes

A theme gives the menu a game's look: colors, fonts, shapes and two images. It is a text file of `key value` lines,
with `#` for comments. Every key is optional: what a theme leaves out keeps the default look.

![The menu with the example theme below: upper-case titles, diamond motif, gold accent](images/menu-themed.png)

The same menu as in the [README](../README.md), with the example theme of this page: a theme changes the look, never
the layout. A module hands it to the menu with `host->theme(text, folder)` ([SDK](sdk.md)); for an Unreal game, the manifest's
`theme` line names the file ([manifest](manifest.md)). Fonts and images are looked up in `Pausewand.pak` first,
under `folder`.

```
# Night market
name Night market
font.display fonts/MyDisplay-Bold.ttf
font.body fonts/MyText-Regular.ttf
display.case upper
display.tracking 0.08
motif diamond
radius.card 6
accent #E0B25C
panel #12100EE6
text #F2EDE6
muted #A79E92
artwork night-market-art.png
logo night-market-logo.png
```

## Keys

| Key | Value |
|---|---|
| `name` | Words shown under the brand. |
| `font.display`, `font.body`, `font.strong` | A TrueType file: titles, running text, emphasis. |
| `display.case` | `upper` or `normal`: the case of titles. |
| `display.tracking` | Letter spacing of titles, in ems (`0.12`). |
| `title.gradient` | Two colors, top and bottom, for titles. |
| `motif` | `plain`, `diamond`, `ring` or `notch`: how focus, checks, the chosen group and the brand mark are drawn. |
| `radius.frame`, `radius.card`, `radius.tile`, `radius.chip`, `radius.button` | Corner radii, in pixels at 1080 lines. |
| `artwork` | A PNG or JPEG drawn at the top of the right panel (SDK 1.1). Wide pictures fit best. |
| `logo` | A PNG or JPEG: the game's name, in the middle of the top band (SDK 1.1). |

Colors are `#RRGGBB` or `#RRGGBBAA` (the last two digits are the opacity: `E6` lets a little of the game show through):

| Group | Keys | Where they show |
|---|---|---|
| Surfaces | `panel` `frame` | The menu's background, and its outer border |
| | `card` `card.focus` | Rows and boxes, and the one that has focus |
| | `well` `chip` | Inset backgrounds (a switch's track, a value's box), and small controls (slider tracks, icon squares, choice boxes) |
| | `tile` `tile.checked` `tile.picture` | Item grid tiles, the checked ones, and the backing of a picture from the game (transparent by default: the `well`; a light one for a game whose pictures are ink drawings) |
| Lines | `border` `border.strong` `focus` `checked.border` | Borders; `focus` outlines what has focus, in the theme's `motif` |
| Text | `title` `text` `muted` `faint` | From the most to the least prominent: titles, labels, details, hints and greyed-out rows |
| Accent | `accent` `on.accent` `glow` | Highlights, and text set on the accent |
| Switches | `on` `on.text` `on.fill` `on.border` | A switch that is on |
| Buttons | `primary` `primary.text` `primary.border` | The main button ("Add") |
| | `danger` `danger.text` `danger.border` | A button that removes or erases |
| Chips and badges | `chip.on` `chip.on.text` `chip.on.border` `badge` `badge.text` `warn` `warn.text` | A lit icon or switch track, badges on tiles ("QUEST"), a shortcut waiting for its key |

A malformed line is refused with its line number in the log, and the look stays as it was.

## Editing live

```powershell
host_d3d12 --theme my.theme --watch
```

opens the menu in the theme and redraws it each time the file is saved. Colors, motif, radii and title case change at
once; a font or an image changes at the next launch.

## What a theme may hold

Ship only what you may give away: fonts under a license that allows it (the SIL Open Font License, for instance) and
images you made. Do not take pictures, logos or fonts from the game or its publisher.
