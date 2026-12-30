// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/menu.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

typedef struct PwCanvas PwCanvas; // the SDK's

namespace xm {

// Intercepts D3D12 swapchain creation. Call once, before the game creates its swapchain.
bool installD3D12Overlay();
// Diagnostics (Pausewand.ini [debug] d3d12=1): Direct3D 12's debug layer turned on, before the game makes its device;
// what it reports (errors, warnings) then goes to the log, 200 messages at most. Slows the game down.
void enableD3D12DebugLayer(bool gpuValidation); // GPU-based validation too: Pausewand.ini [debug] d3d12=2
// Diagnostics (Pausewand.ini [debug] composite=1): instead of the menu, red where the composite reads something in the
// menu's own picture and a faint red veil elsewhere: tells whether the composite reaches the frame shown (the veil) and
// whether it reads the menu's picture (the red).
void enableCompositeTest();
// Diagnostics (Pausewand.ini [debug] clear=1): the menu's own picture cleared to a faint magenta rather than to nothing,
// under what the menu draws: tells whether that picture reaches the frame shown when the menu draws nothing seen.
void enableClearTest();
// The menu is only read and drawn after this call: modules fill it before.
// `settings`: the name in Pausewand.pak of what the player sets ("settings/LanternKeeper.txt"), written when it changes.
void showMenu(Menu& menu, int modules, std::string settings = {});
// Waits until the game has created its swapchain: only the process that renders gets further.
void waitForSwapchain();
// The menu's look from a theme's text, its fonts relative to `folder` (UTF-8): false and `error` set if the text is
// malformed. Any thread; in place at the next frame.
bool setTheme(std::string_view text, std::string folder, std::string& error);
// A game texture a tile will show: in D3D12, copied at the next frame, menu open or not. Any thread.
void keepTexture(void* texture);
// The game picture drawn at the top of the right panel (a texture given to keepTexture), or null for none.
void setArtwork(void* texture);
// The game's version for the menu's bottom right corner, as the game shows it ("1.2.0"); replaces the executable's.
void setGameVersion(std::string text);
void setSupportVersion(std::string text); // the game's support (its manifest), beside it
void setAtTitle(bool atTitle);            // the game at its title screen: Pausewand's logo shown, menu closed
bool& titleLogoShown();                   // the player's choice (Pausewand page): the logo shown there, on by default
void holdDrawing(bool hold);              // a module's: nothing drawn, the menu shut and its keys ignored while held
bool drawingHeld();                       // held now (a module's holdDrawing)
// What the menu's bottom line shows of the game: its window's title, its version and its support's (empty if unknown).
struct GameShown {
    std::string title, version, support;
};
GameShown gameShown();
// Run at each frame, on the render thread, before input reaches the menu. Set once, before showMenu.
void onFrame(std::function<void()> hook);
// Banner shown for a few seconds, even with the menu closed. Usable from any thread.
void notify(std::string text);
// Writes a file of the player's store; false when that store is damaged: nothing is kept, and it is said, once a session.
bool keepFile(const std::string& name, std::string_view content);
// The key that opens and closes the menu in place of Insert (Pausewand.ini [keys] menu). Before showMenu.
void setMenuKey(Shortcut key);
// The menu is open (any thread; a frame late at most).
bool menuIsOpen();
// While held, the game gets neither keyboard nor mouse, as when the menu is open; the mouse motion is kept for
// heldPointerMotion (Raw Input games). Any thread.
void holdInput(bool hold);
void heldPointerMotion(long* dx, long* dy);
// Greys out what the menu shows under `label`, with `reason` in its place (Menu::setUnavailable). Any thread; in place at
// the next frame. An empty reason makes it available again.
void setUnavailable(std::string label, std::string reason);
// Navigation letters played on the menu at the next frame (u d l r s b, x opens or closes). Any thread.
void playMenu(std::string letters);
// A module's drawing over the game while the menu is closed, by module (`owner`): null `draw` takes it away. The canvas
// handed to `draw` is the one the canvas functions take. Any thread. While none is set, the menu closed draws only its banners and pinned options.
void setOverlay(const void* owner, void (*draw)(PwCanvas* canvas, void* user), void* user);
void canvasInfo(PwCanvas* canvas, float* width, float* height, float* scale);
// A drawing page's draw (Page::canvas): `draw` given a canvas over the box, its coordinates from its top left.
void drawCanvasPage(void* list, float x0, float y0, float x1, float y1, float scale, void (*draw)(PwCanvas*, void*), void* user);
bool canvasImage(PwCanvas* canvas, void* texture, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                 std::uint32_t tint);
void canvasPointer(PwCanvas* canvas, float* x, float* y, int* clicks, int* wheel);
size_t canvasText(PwCanvas* canvas, char* buffer, size_t capacity, int typing);
void canvasLoading(PwCanvas* canvas, const char* text);
void canvasLine(PwCanvas* canvas, float x0, float y0, float x1, float y1, std::uint32_t color, float thickness);
void canvasCircle(PwCanvas* canvas, float x, float y, float radius, std::uint32_t color, float thickness);
void canvasRect(PwCanvas* canvas, float x0, float y0, float x1, float y1, std::uint32_t color, float rounding, float thickness);
void canvasText(PwCanvas* canvas, float x, float y, const char* text, std::uint32_t color, float size, int align);
// Window of the last wrapped swapchain, or null.
void* gameWindow();
// Saves the next frame shown as a PNG, one pixel out of `step`. Waits up to 5 s; not from the render thread.
bool captureFrame(const std::wstring& path, int step);

} // namespace xm
