// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/menu.hpp"
#include "core/theme.hpp"

#include <functional>
#include <span>
#include <optional>
#include <string>
#include <vector>

struct ImDrawList;
struct ImFont;
struct ImTextureData;

namespace xm {

struct Fonts {
    ImFont* regular = nullptr;
    ImFont* semibold = nullptr; // regular when absent
    ImFont* bold = nullptr;     // semibold when absent
    ImFont* display = nullptr;  // titles; bold when absent
};

// What turns a game's texture into what ImGui draws, 0 when it cannot be drawn now; `tile`: as small as a tile shows it.
using GamePictures = std::function<unsigned long long(void* texture, bool tile)>;

// What the frame around the pages shows.
struct Chrome {
    std::string game;                     // "My Game"
    int modules = 0;                      // modules started
    std::span<const std::string> activity; // recent banners, most recent first
    std::string notice;                    // the banner of now, shown in the footer while the menu is open
    // What ImGui draws for a tile's picture (Tile::image), 0 if it cannot: given by the graphics backend.
    GamePictures picture;
    // Colors, shapes and type; the menu's own look when null. Kept for the notice and the pointer drawn after the menu.
    const Theme* theme = nullptr;
    // A game picture for the top of the right panel (drawn through `picture`), or null.
    void* artwork = nullptr;
    // The theme's picture for the same place, ahead of it: an image ImGui uploads itself, or null.
    ImTextureData* themeArtwork = nullptr;
    // The theme's logo for the middle of the top band, the same way, or null.
    ImTextureData* themeLogo = nullptr;
    // Where the mouse pointer is, or negative: the row under it offers a shortcut as the focused one does.
    float pointerX = -1.0f, pointerY = -1.0f;
    // The menu's version, the game's and the game's support (its manifest), at the bottom right; any may be empty.
    std::string menuVersion, gameVersion, supportVersion;
    // The theme's backdrop (behind the whole menu) and corner ornament, as its artwork, or null.
    ImTextureData* themeBackdrop = nullptr;
    ImTextureData* themeOrnament = nullptr;
    // The theme's picture in place of the brand mark, or null.
    ImTextureData* themeBrand = nullptr;
    // The key that closes the menu, as the player named it (Pausewand.ini [keys] menu); Insert when empty.
    std::string menuKey;
};

// Windows' own interface font, where the menu loads it from.
inline constexpr const char* kWindowsRegular = "C:\\Windows\\Fonts\\segoeui.ttf";
inline constexpr const char* kWindowsSemibold = "C:\\Windows\\Fonts\\seguisb.ttf";
inline constexpr const char* kWindowsBold = "C:\\Windows\\Fonts\\segoeuib.ttf";

// A font file loaded into ImGui's atlas, with Windows' own fonts merged behind it for what it lacks: Segoe UI (Latin,
// Cyrillic), then the Chinese, Japanese and Korean UI fonts, the current language's first (its own forms of the shared
// ideographs), and the Thai one. `windowsFace` is loaded instead of a font without Vietnamese's letters, in that
// language. nullptr if the file does not load. Between frames only.
ImFont* loadFont(const std::string& path, const std::optional<std::string>& bytes = std::nullopt,
                 const char* windowsFace = kWindowsBold);

// The fonts a theme names, loaded into ImGui's atlas, relative to `folder` (UTF-8); those it does not name, or that do
// not load, stay as in `fonts`. Returns what could not be loaded, "" when all did. Between frames only.
// `stored`, if given, is asked first for each font file ("modules/fonts/Cinzel.ttf"): what it returns is used instead
// of a file on disk.
std::string loadThemeFonts(const Theme& theme, const std::string& folder, Fonts& fonts,
                           const std::function<std::optional<std::string>(const std::string& name)>& stored = {});

// The menu over the whole frame: sections on the left, the page in the middle as cards, the selected row's detail
// on the right.
// `spots`, if given, receives where each clickable thing is drawn.
void drawMenu(ImDrawList& draw, const Fonts& fonts, const Menu& menu, const Frame& frame, const Chrome& chrome,
              std::vector<Hotspot>* spots = nullptr);
// An image file (PNG, JPEG...) as a texture ImGui uploads at its next frame: from `bytes` when given (a store's copy),
// else from `path` on disk. Null with the reason in `error` if it cannot be read. Kept as long as the game.
ImTextureData* loadImage(const std::string& path, const std::optional<std::string>& bytes, std::string& error);

// A picture a module made from its own pixels (SDK pixels()), kept per key: what a tile's image points to. The pixels
// are copied the first time the key is given (null pixels: only an existing one); null if unknown or refused. Its
// texture is made the first time it is drawn. Render thread.
const void* modulePicture(const std::string& key, const void* rgba, int width, int height);
// A module's picture given back: its pixels freed, its texture let go (the key may be given again, as new).
void forgetModulePicture(const std::string& key);
// The texture of a tile's image when it is a module's picture (made the first time); null for a game texture, and
// for a module picture whose texture cannot be made now (see isModulePicture).
ImTextureData* modulePictureTexture(const void* image);
bool isModulePicture(const void* image);
// A picture (a module's own or a game texture) over a box, its part u0,v0-u1,v1, tinted; false when it cannot be
// drawn now. A game texture only while drawMenu draws (a drawing page's draw) or usePictures gave what turns it into one.
bool drawPicture(ImDrawList& draw, const void* image, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                 float v1, unsigned int tint);
// The menu's loading view in a box: its spinner and `text` under it, in the theme (an item page while it reads, a
// drawing page's drawLoading).
void drawLoading(ImDrawList& draw, const Fonts& fonts, float x0, float y0, float x1, float y1, float s, const std::string& text);
// Whether the graphics backend has room for one more texture of a module's picture (D3D12: free descriptors); set by
// the host, always true when not set.
void setTextureRoom(bool (*room)());

// The mouse pointer at (x, y), and the outline of the clickable thing under it; over a grid's tile that has a
// description, its title and description in a box beside the pointer, between the two (the outline would otherwise
// cross the box).
void drawPointer(ImDrawList& draw, const Fonts& fonts, const Menu& menu, std::span<const Hotspot> spots, float x, float y, float scale);
// The clickable thing at (x, y), or null.
const Hotspot* hotspotAt(std::span<const Hotspot> spots, float x, float y);
// The options pinned by the player, in the frame's top left corner, over the game while the menu is closed.
void drawPinned(ImDrawList& draw, const Fonts& fonts, const Menu& menu, const Frame& frame);
// What drawPicture turns a game's texture into a picture with, menu closed (the modules' overlays); null: none, once they
// are drawn. drawMenu takes the one in its chrome. `pictures` must outlive its use.
void usePictures(const GamePictures* pictures);
// The theme drawPinned and drawNotice draw with, menu closed (drawMenu takes the one in its chrome).
void useTheme(const Theme* theme);
// A banner in the screen's bottom right corner with the menu closed (open, the menu shows it in its footer).
void drawNotice(ImDrawList& draw, const Fonts& fonts, const std::string& text, const Frame& frame);
// Pausewand's logo (the picture of docs/logo, its background transparent) in the screen's top right corner, menu closed,
// while the game shows its title screen: the player sees the menu is there before a game is loaded. `opacity`, 0 to 1,
// its fade in and out (eased here).
void drawTitleLogo(ImDrawList& draw, ImTextureData& logo, const Frame& frame, float opacity);

} // namespace xm
