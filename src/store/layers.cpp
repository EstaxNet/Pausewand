// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "store/layers.hpp"

#include <algorithm>

namespace xm {

std::optional<std::string> Layers::read(std::string_view name) const
{
    if (auto mine = player_.read(name))
        return mine;
    return shipped_.read(name);
}

void Layers::write(std::string name, std::string_view content)
{
    player_.write(std::move(name), content);
}

std::vector<std::string> Layers::list(std::string_view prefix) const
{
    std::vector<std::string> names = shipped_.list(prefix);
    std::ranges::copy(player_.list(prefix), std::back_inserter(names));
    std::ranges::sort(names);
    names.erase(std::ranges::unique(names).begin(), names.end());
    return names;
}

std::size_t Layers::migrate()
{
    if (player_.read(kFormatFile))
        return 0;
    std::size_t moved = 0;
    // Only into an empty store: one made by hand, or by a build between, is the player's and stays as it is.
    if (player_.list().empty())
        for (const std::string& name : shipped_.list())
            if (!name.starts_with("modules/"))
                if (const auto content = shipped_.read(name)) {
                    player_.write(name, *content);
                    ++moved;
                }
    player_.write(std::string(kFormatFile), kFormat);
    return moved;
}

} // namespace xm
