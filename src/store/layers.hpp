// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What is shipped and what the player made, kept apart: the shipped Pausewand.pak, which an update replaces and the menu
// never writes, under the player's own store, which no update touches.

#include "store/store.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm {

class Layers {
public:
    Layers(const Store& shipped, Store& player) : shipped_(shipped), player_(player) {}

    // The player's file if there is one, else the shipped one; nullopt if neither has it.
    std::optional<std::string> read(std::string_view name) const;
    // Into the player's store, always.
    void write(std::string name, std::string_view content);
    // The names starting with `prefix` in either store, sorted, each once.
    std::vector<std::string> list(std::string_view prefix = {}) const;

    // Once, into an empty player's store: what an older version kept in the shipped file (everything but modules/:
    // settings, saved positions, what modules wrote). Then the player's store carries the format mark, so that a later
    // version knows what to convert. Returns how many files moved.
    std::size_t migrate();

    static constexpr std::string_view kFormatFile = "pausewand/format";
    static constexpr std::string_view kFormat = "1";

private:
    const Store& shipped_;
    Store& player_;
};

} // namespace xm
