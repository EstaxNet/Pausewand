// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A menu theme: colors, shapes and type, read from a text file a module hands to the menu (one per game). No
// dependency on Windows or ImGui: colors are packed as ImGui packs them (red in the low byte, alpha in the high byte).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace xm {

// How focus, checks, the selected group and the brand mark are drawn.
enum class Motif { Plain, Diamond, Ring, Notch };

// How the row or section that has focus is marked: its whole outline, a bar down its left side, brackets at its corners,
// or its card washed with the focus color.
enum class FocusStyle { Outline, Bar, Bracket, Fill };

// How a list page's section heading is drawn: on a row's card, on a tinted band across the line fading to the right, as
// a title followed by a long rule on a plain fill, as a filled label (a tab) sitting on a thin rule, or as a tab across the
// whole line (a plate).
enum class SectionStyle { Card, Band, Rule, Tab, Plate };

// The small sign before a section heading's title, in its accent color.
enum class SectionMarker { None, Bar, Diamond, Ring, Square };

// How the backdrop picture covers the menu: scaled to cover it (cropped), repeated at its own size, or set against the
// right edge at the menu's height (a character's portrait).
enum class BackdropFit { Cover, Tile, Right };

struct Theme {
    std::string name; // shown under the brand ("Dawn light")

    // Surfaces.
    std::uint32_t panel, frame, card, cardFocus, well, chip, tile, tileChecked;
    // Behind a tile's picture from the game (ink drawings made for a light page); transparent: the well.
    std::uint32_t tilePicture = 0;
    // Lines.
    std::uint32_t border, borderStrong, focus, checkedBorder;
    // Text.
    std::uint32_t text, title, muted, faint;
    // The accent, and what is written on it.
    std::uint32_t accent, onAccent;
    // "On" state (switches, the game detected).
    std::uint32_t on, onText, onFill, onBorder;
    // Commands: the main one, the second (Remove), the lit quantity.
    std::uint32_t primary, primaryText, primaryBorder;
    std::uint32_t danger, dangerText, dangerBorder;
    std::uint32_t chipOn, chipOnText, chipOnBorder;
    // Tile corner labels: the count, and a warning ("QUEST").
    std::uint32_t badge, badgeText, warn, warnText;
    // Glow around focus (Diamond, Ring), fully transparent for none.
    std::uint32_t glow;

    // Corner radii, in pixels at 1080 lines.
    float radiusFrame, radiusCard, radiusTile, radiusChip, radiusButton;

    // Font files (TrueType), relative to the theme's folder; empty: the system's Segoe UI.
    std::string displayFont, bodyFont, strongFont;
    // Image files (PNG, JPEG), relative to the theme's folder too; empty: none. The artwork is drawn at the top of the
    // right panel, the logo (the game's name) in the middle of the band at the top of the menu.
    std::string artwork, logo;
    std::string brand; // a picture in place of the brand mark, left of the menu's name (the game's own icon); empty: the motif's
    bool displayUpper = false;     // titles in capitals
    float displayTracking = 0.0f;  // extra space between title letters, in ems
    float textScale = 1.0f;        // running text (not titles) this many times its size, 0.8 to 1.5
    std::optional<std::uint32_t> titleTop, titleBottom; // a vertical gradient on titles instead of `title`

    Motif motif = Motif::Plain;

    // Effects on the menu's background and its focus, each off by default.
    std::optional<std::uint32_t> panelTop, panelBottom; // a vertical gradient instead of `panel` (the frame drawn square)
    std::string backdrop;            // a picture behind the whole menu, under every card (file, as `artwork`)
    float backdropOpacity = 0.25f;   // 0 to 1
    BackdropFit backdropFit = BackdropFit::Cover;
    std::string ornament;            // a picture for the frame's top left corner, mirrored into the other three
    float ornamentSize = 64.0f;      // its width, pixels at 1080 lines
    std::uint32_t vignette = 0;      // the panel's edges darkened toward this color (its alpha: how much); 0 none
    std::uint32_t scanlines = 0;     // thin horizontal lines across the panel, a screen's look; 0 none
    float scanlineSpacing = 3.0f;    // pixels between them at 1080 lines
    std::uint32_t frameInner = 0;    // a second, inner border line; 0 none
    float frameInset = 6.0f;         // its distance from the frame, pixels at 1080 lines
    std::uint32_t shadow = 0;        // a soft shadow around the menu; 0 none
    float shadowSize = 24.0f;        // its spread, pixels at 1080 lines
    std::uint32_t titleGlow = 0;     // a halo around titles; 0 none
    FocusStyle focusStyle = FocusStyle::Outline;
    float focusPulse = 0.0f;         // seconds of one beat of the focus mark's light; 0 steady

    // Section headings of a list page; their colors, when left out: `card`, `title` (its gradient), `accent`, `muted`.
    SectionStyle sectionStyle = SectionStyle::Card;
    SectionMarker sectionMarker = SectionMarker::None;
    std::optional<std::uint32_t> sectionFill, sectionText, sectionAccent, sectionCount;
    std::optional<std::uint32_t> sectionMarkerColor; // none: the section's accent
};

// The menu's own look, used when no module gives a theme.
const Theme& defaultTheme();

// A theme from its text: "key value" lines, # comments, every key optional (defaults otherwise). Colors are #RRGGBB or
// #RRGGBBAA. nullopt and `error` set ("line 4: ...") on an unknown key or a malformed value.
std::optional<Theme> parseTheme(std::string_view text, std::string& error);

} // namespace xm
