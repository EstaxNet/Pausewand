#pragma once

// The Map tab of an Unreal game (its worldmap lines, a layer each): its map pictures, game textures loaded through the
// engine, with the character on them, drawn by the page every kit shares (modules/common/map_page).

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

struct PwHost;
struct PwPage;

namespace xm {
struct ManifestWorldMap;
struct ManifestDetect;
namespace unreal {
class Holder;
}
} // namespace xm

namespace worldmap {

// The tab under `root`, a layer per line; textures loaded and the character read through `holder` (which outlives the
// module). Nothing without lines. The overlay's +map lines (`marks`, its mark lines): the things met shown on it too.
// `picture`: an item definition's icon (a game texture, as the menu's image() takes it), null while there is none; the
// things met are shown with their item's (the render thread).
void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const std::vector<xm::ManifestWorldMap>& lines,
           const std::vector<xm::ManifestDetect>& marks, std::function<void*(std::uintptr_t definition)> picture);

// The overlay's hostile points (centimetres), at each of its looks: shown on the minimap. Any thread.
void followFoes(std::vector<std::array<double, 3>> places);

} // namespace worldmap
