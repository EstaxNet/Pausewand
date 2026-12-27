// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The nodes of a search tree the game keeps in memory, each reading as absent once freed. Header only; for sources that
// include windows.h without its min and max macros.

#include "core/own_memory.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xm {

// A node's pointers to its two sides, 0 where there is none.
struct TreeSides {
    std::uintptr_t left = 0;
    std::uintptr_t parent = 0; // its colour in the lowest bits
    std::uintptr_t right = 0;
};

// The nodes from `root` down, in no order; `most` of them at the most, a tree changed meanwhile never followed for ever.
inline std::vector<std::uintptr_t> treeNodes(std::uintptr_t root, std::size_t most)
{
    std::vector<std::uintptr_t> nodes, left{root};
    while (!left.empty() && nodes.size() < most) {
        const std::uintptr_t node = left.back();
        left.pop_back();
        const auto sides = node ? own_memory::readAs<TreeSides>(node) : std::nullopt;
        if (!sides)
            continue;
        nodes.push_back(node);
        left.insert(left.end(), {sides->left, sides->right});
    }
    return nodes;
}

} // namespace xm
