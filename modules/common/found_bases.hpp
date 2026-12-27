// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The base lines of a manifest (memory/manifest) found in the game's code, and the places counted from them: for the
// kits whose manifests have those lines. Header only. The worker finds them; any thread reads them (each atomic).

#include "module.hpp"

#include "core/own_memory.hpp"
#include "memory/manifest.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xm::modules {

class FoundBases {
public:
    // The lines to find, kept as long as the module: before any thread asks for one.
    void of(const std::vector<memory::Base>& lines)
    {
        lines_ = &lines;
        found_ = std::make_unique<std::atomic<std::uintptr_t>[]>(lines.size());
    }

    // Those not found yet looked for once, by `match(signature)` (its first match in the game's code, 0 without one); true
    // when all are found.
    template <typename Match>
    bool look(Match match)
    {
        bool all = true;
        for (std::size_t i = 0; i < lines_->size(); ++i) {
            if (found_[i])
                continue;
            const memory::Base& line = (*lines_)[i];
            const std::uintptr_t at = match(line.signature);
            const auto displacement = at ? own_memory::readAs<std::int32_t>(at + line.displacement) : std::nullopt;
            if (!displacement) {
                all = false;
                continue;
            }
            found_[i] = line.code ? at : memory::baseAddress(at, line, *displacement); // its rows work from now on
            void* library = nullptr;
            RtlPcToFileHeader(reinterpret_cast<void*>(at), &library);
            say(std::format("base {}: at +{:#x}", line.name, found_[i] - reinterpret_cast<std::uintptr_t>(library)));
        }
        return all;
    }

    // Those still missing said in the log, once given up on: their rows do nothing.
    void sayMissing() const
    {
        for (std::size_t i = 0; i < lines_->size(); ++i)
            if (!found_[i])
                say("base " + (*lines_)[i].name + ": its signature is not in this game's code (a game update?)");
    }

    // The base line named so: its address, 0 before it is found or without such a line.
    std::uintptr_t named(const std::string& name) const
    {
        const auto line = std::ranges::find(*lines_, name, &memory::Base::name);
        return line == lines_->end() ? 0 : found_[static_cast<std::size_t>(line - lines_->begin())].load();
    }

    // Where a place lies now; none before its base is found, or while the game has not made it.
    std::optional<std::uintptr_t> addressOf(const memory::Place& place, std::optional<std::uintptr_t> (*read)(std::uintptr_t) = own_memory::readPointer) const
    {
        const std::uintptr_t base = named(place.base);
        return base ? memory::follow(base, place, read) : std::nullopt;
    }

private:
    const std::vector<memory::Base>* lines_ = nullptr;
    std::unique_ptr<std::atomic<std::uintptr_t>[]> found_; // one per line, 0 not found yet
};

} // namespace xm::modules
