#pragma once

// The World page's field of view: degrees added to the view the game computes, in every Unreal game.

#include "unreal/holder.hpp"

struct PwHost;
struct PwPage;

namespace fov {

// Adds the choice to `page`, and fits the player's camera manager while degrees are added.
void start(const PwHost* host, xm::unreal::Holder& holder, PwPage* page);

} // namespace fov
