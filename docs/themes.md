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
| `text.scale` | Running text (not titles) this many times its size, 0.8 to 1.5 (`1`): for a narrow or small face. Pausewand 0.7.1 on. |
| `title.gradient` | Two colors, top and bottom, for titles. |
| `motif` | `plain`, `diamond`, `ring` or `notch`: how focus, checks, the chosen group and the brand mark are drawn. |
| `radius.frame`, `radius.card`, `radius.tile`, `radius.chip`, `radius.button` | Corner radii, in pixels at 1080 lines. |
| `artwork` | A PNG or JPEG drawn at the top of the right panel (SDK 1.1). Wide pictures fit best. |
| `logo` | A PNG or JPEG: the game's name, in the middle of the top band (SDK 1.1). |
| `brand` | A PNG or JPEG in place of the mark left of the menu's name (the game's own icon), kept in its proportions (Pausewand 0.6.4 on). |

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

## Effects

Each of these is off unless the theme names it (Pausewand 0.6.4 on: an older menu refuses the theme, so a manifest
giving one says `requires 0.6.4`). Sizes are pixels at 1080 lines. A gradient, the vignette, the scanlines or a
backdrop other than `cover` fill the whole box: the frame is then drawn square, whatever `radius.frame` says.

| Key | Value |
|---|---|
| `panel.gradient` | Two colors, top and bottom: the menu's background as a gradient instead of `panel` (the frame drawn square). |
| `backdrop` | A PNG or JPEG behind the whole menu, under every card: a game's key art, a texture. |
| `backdrop.opacity` | 0 to 1 (`0.25` when left out). |
| `backdrop.fit` | `cover` (scaled to cover the menu, its middle kept), `tile` (repeated at its own size, enlarged to 32 at least) or `right` (the menu's height, against its right edge, at most 60% of its width, its left edge fading into the panel: a portrait; a wider picture keeps its middle). |
| `ornament` | A PNG for the frame's top left corner, mirrored into the other three. |
| `ornament.size` | Its width, 8 to 100 (`64`). |
| `vignette` | A color its edges darken toward; its opacity says how much. |
| `scanlines` | A color, then the space between lines, 2 to 16 (`3`): thin lines across the menu, a screen's look. |
| `frame.inner` | A color, then its distance from the frame, 1 to 40 (`6`): a second line inside the frame. |
| `shadow` | A color, then its spread, 1 to 80 (`24`): a soft shadow around the menu. |
| `title.glow` | A color: a halo around titles (its opacity, each of the halo's copies). |
| `focus.style` | How the row and the section that have focus are marked (item tiles keep their motif): `outline` (the default: the whole card outlined), `bar` (a bar down its left side), `bracket` (brackets at its corners) or `fill` (washed with the focus color). |
| `focus.pulse` | Seconds of one beat of that mark's light, 0.4 to 10, or `0`: steady (the default). |

A backdrop lightens the panel under every row: keep the text readable over its brightest parts, at the contrast WCAG
asks for large titles (4.5:1 for `title`, both ends of `title.gradient`) and a fifth more for the small text, which
smoothing dims (8.4:1 for `text`, 5.4:1 for `muted`, 3.6:1 for `faint`), on the card and on the focused row's. The surest way: nearly opaque cards (`card` and
`card.focus` at `E6`), so that the picture shows between the rows rather than under their text; else a lower opacity,
or lighter `muted` and `faint` colors.

```
panel.gradient #14110CFA #070605FA
backdrop key-art.jpg
backdrop.opacity 0.18
backdrop.fit right
vignette #000000A0
frame.inner #C8A37140 6
title.glow #E2BD8330
focus.style bracket
focus.pulse 2.4
```

## Section headings

How the headings of a list page's sections are drawn (the version after Pausewand 0.6.4 on: an older menu refuses
the theme). Left out, they look like a row's card.

| Key | Value |
|---|---|
| `section.style` | `card` (the default: on a row's card), `band` (a tinted band across the line, fading out over its right half), `rule` (the title on a plain fill, then a long rule to the right edge, as a chapter heading), `tab` (a filled label as wide as the chevron, title and count, the count in a cell of the `card` color, sitting on a thin rule across the rest of the line; its top corners cut under motif `notch`) or `plate` (a tab across the whole line, no rule; the "N on" pill on a cell of the `card` color too). |
| `section.fill` | A color: the card, band, plain fill or label under the title (`card` when left out). |
| `section.text` | A color: the title (`title` and its gradient when left out; given, the gradient is not used). |
| `section.count` | A color: how many rows the section holds, "· 8" (`muted` when left out). |
| `section.accent` | A color: the chevron (the label's text color on a `tab`), the rule and the marker (`accent` when left out; the chevron keeps `muted` until it is given). |
| `section.marker` | `none` (the default), `bar`, `diamond`, `ring` or `square`, then a color (optional, `section.accent` when left out): a small sign before the title (before the label on a `tab`). |

The heading that has focus keeps the theme's `focus.style` mark, over the focused card's color where the style leaves
the line open. The title must read on `section.fill` as a title does on a card (4.5:1), and the count as `muted` text
(5.4:1); keep `section.fill` nearly opaque on a bright backdrop.

```
section.style rule
section.marker diamond #C0262D
section.fill #101316E6
section.text #E4E8EB
section.accent #6F7C86
```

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
