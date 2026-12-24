// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Map tab of a REDengine 4 game: the city drawn from above from the model of the game's own map screen, with its
// points of interest and the character; a place clicked twice gone to by the teleport line.

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace xm::red4 {
class Archives;
struct Manifest;
}

struct PwHost;
struct PwPage;

namespace worldmap {

struct Where {
    double x = 0, y = 0, z = 0;
};

// What the page needs of the module: the character's place and the teleport line (both run on the worker), a job run
// there, the game's archives (opened the first time, on any thread; null when they cannot be), the log.
struct Character {
    std::function<std::optional<Where>()> here;
    std::function<bool(const Where& where, std::string& why)> go;
    std::function<void(std::function<void()>)> onWorker;
    std::function<const xm::red4::Archives*()> archives;
    std::function<void(const std::string&)> say;
};

// The tab under `root` when `manifest` (alive as long as the game) has a worldmap line.
void add(const PwHost* host, PwPage* root, Character character, const xm::red4::Manifest& manifest);

} // namespace worldmap
