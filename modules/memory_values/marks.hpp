#pragma once

// The memory_values module's Overlay page (camera, characters and mark lines): markers over the characters around the
// player, drawn by the page every engine's module shares (modules/common/overlay).

#include <functional>

struct PwHost;
struct PwPage;

namespace marks {

// The page, its points read once `ready` says a save is in.
void start(const PwHost* host, std::function<bool()> ready);

// The kill line's Kill nearby enemies, on `page` (the Player page).
void addKill(const PwHost* host, PwPage* page);

} // namespace marks
