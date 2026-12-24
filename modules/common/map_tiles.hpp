// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab's tiles read from a game's own files: each asked by the page on the render thread, read and decoded on a
// thread of its own (the newest first: what is on screen), then handed to the menu as a picture (SDK picture). Shared
// by the kits whose maps are files they read themselves.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct PwHost;

namespace maptiles {

// A tile's RGBA pixels, `width` x `height` (the loader's), read on the loader's thread; empty: the map has none there.
// `variant` tells two pictures of one tile apart (pieces of a map uncovered).
using Read = std::function<std::vector<std::uint8_t>(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y,
                                                     std::uint32_t variant)>;

// The thread starts at the first tile asked. `name` keeps its pictures apart from other loaders'. Lives as long as the
// game (its thread does).
class Loader {
public:
    Loader(const PwHost* host, std::string name, int width, int height, Read read);
    // The tile's picture for drawImage; null while it is read (`pending` set then), null when there is none. Render thread.
    void* tile(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t variant, bool& pending);

private:
    struct State;
    State* state_; // never freed: its thread outlives any owner
};

} // namespace maptiles
