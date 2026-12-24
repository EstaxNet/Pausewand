// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The holder's reader for a thread of its own, copied once a character is there (the holder runs requests only then).

#include "unreal/holder.hpp"

#include <atomic>
#include <cstdint>
#include <optional>

class HeldReader {
public:
    // Lives as long as the game, as `holder`. Never a const object: the holder's thread writes it later.
    explicit HeldReader(xm::unreal::Holder& holder)
    {
        holder.run([this](const xm::unreal::Reader& ue, std::uintptr_t) {
            reader_ = ue;
            ready_ = true;
        });
    }
    HeldReader(const HeldReader&) = delete;
    HeldReader& operator=(const HeldReader&) = delete;

    // Null until a character is there. Any thread.
    const xm::unreal::Reader* get() const { return ready_ ? &*reader_ : nullptr; }

private:
    std::optional<xm::unreal::Reader> reader_; // written before ready_
    std::atomic<bool> ready_ = false;
};
