#pragma once

// The Map tab of an Unreal game (its worldmap lines, a layer each): its map pictures, game textures loaded through the
// engine, with the character on them, drawn by the page every kit shares (modules/common/map_page).

#include <vector>

struct PwHost;
struct PwPage;

namespace xm {
struct ManifestWorldMap;
namespace unreal {
class Holder;
}
} // namespace xm

namespace worldmap {

// The tab under `root`, a layer per line; textures loaded and the character read through `holder` (which outlives the
// module). Nothing without lines.
void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const std::vector<xm::ManifestWorldMap>& lines);

} // namespace worldmap
