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
    bool displayUpper = false;     // titles in capitals
    float displayTracking = 0.0f;  // extra space between title letters, in ems
    std::optional<std::uint32_t> titleTop, titleBottom; // a vertical gradient on titles instead of `title`

    Motif motif = Motif::Plain;
};

// The menu's own look, used when no module gives a theme.
const Theme& defaultTheme();

// A theme from its text: "key value" lines, # comments, every key optional (defaults otherwise). Colors are #RRGGBB or
// #RRGGBBAA. nullopt and `error` set ("line 4: ...") on an unknown key or a malformed value.
std::optional<Theme> parseTheme(std::string_view text, std::string& error);

} // namespace xm
