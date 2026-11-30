#pragma once

#include "core/menu.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace xm {

// Intercepts D3D12 swapchain creation. Call once, before the game creates its swapchain.
bool installD3D12Overlay();
// The menu is only read and drawn after this call: modules fill it before.
// `settings`: the name in Pausewand.pak of what the player sets ("settings/Dawnwalker.txt"), written when it changes.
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
// Run at each frame, on the render thread, before input reaches the menu. Set once, before showMenu.
void onFrame(std::function<void()> hook);
// Banner shown for a few seconds, even with the menu closed. Usable from any thread.
void notify(std::string text);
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
// Window of the last wrapped swapchain, or null.
void* gameWindow();
// Saves the next frame shown as a PNG, one pixel out of `step`. Waits up to 5 s; not from the render thread.
bool captureFrame(const std::wstring& path, int step);

} // namespace xm
