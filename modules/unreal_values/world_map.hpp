#pragma once

// The Map tab of an Unreal game (a worldmap line): its map pictures, game textures loaded through the engine, with the
// character on them, drawn by the page every kit shares (modules/common/map_page).

struct PwHost;
struct PwPage;

namespace xm {
struct ManifestWorldMap;
namespace unreal {
class Holder;
}
} // namespace xm

namespace worldmap {

// The tab under `root`; textures loaded and the character read through `holder` (which outlives the module).
void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const xm::ManifestWorldMap& line);

} // namespace worldmap
