// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "memory/timeact.hpp"

#include <cstring>
#include <optional>

namespace xm::memory {
namespace {

// The file's bytes by their addresses in the game: nothing outside it is read.
struct Loaded {
    std::span<const std::uint8_t> data;
    std::uint64_t at;

    template <typename T>
    std::optional<T> read(std::uint64_t address) const
    {
        T value{};
        if (address < at || address - at > data.size() || data.size() - (address - at) < sizeof(T))
            return std::nullopt;
        std::memcpy(&value, data.data() + (address - at), sizeof(T));
        return value;
    }
};

} // namespace

std::vector<TimedEvent> timedEvents(std::span<const std::uint8_t> data, std::uint64_t loadedAt, std::uint32_t type, std::int32_t first)
{
    constexpr std::uint32_t kMagic = 0x20454154, kVersion = 0x1000D; // "TAE "
    constexpr std::uint64_t kVersionAt = 8, kAnimationsCountAt = 0x54, kAnimationsAt = 0x58;
    constexpr std::uint64_t kAnimationSize = 16, kAnimationAt = 8;                     // its id, then where it lies
    constexpr std::uint64_t kEventsCountAt = 0x20;                                     // its events' place first
    constexpr std::uint64_t kEventSize = 24, kEndAt = 8, kBodyAt = 16, kArgumentsAt = 8; // start and end (floats), body (a pointer)
    const Loaded file{data, loadedAt};
    std::vector<TimedEvent> found;
    if (file.read<std::uint32_t>(loadedAt) != kMagic || file.read<std::uint32_t>(loadedAt + kVersionAt) != kVersion)
        return found;
    const auto pointer = [&](std::optional<std::uint64_t> at, std::uint64_t further = 0) {
        return at ? file.read<std::uint64_t>(*at + further) : std::nullopt;
    };
    const std::uint32_t animations = file.read<std::uint32_t>(loadedAt + kAnimationsCountAt).value_or(0);
    const auto list = pointer(loadedAt + kAnimationsAt);
    for (std::uint32_t i = 0; list && i < animations; ++i) {
        const auto animation = pointer(*list + i * kAnimationSize, kAnimationAt);
        if (!animation)
            break; // past the file: not one
        const auto events = pointer(*animation);
        const std::uint32_t count = file.read<std::uint32_t>(*animation + kEventsCountAt).value_or(0);
        for (std::uint32_t k = 0; events && k < count; ++k) {
            const std::uint64_t event = *events + k * kEventSize;
            const auto from = file.read<float>(event), to = file.read<float>(event + kEndAt);
            const auto body = pointer(event, kBodyAt);
            const auto kind = body ? file.read<std::uint32_t>(*body) : std::nullopt;
            if (!from || !to || !kind)
                break; // no event: an animation that takes another's has no list of its own, its count is no count
            const auto arguments = pointer(*body, kArgumentsAt);
            if (kind == type && arguments && file.read<std::int32_t>(*arguments) == first && *to > *from)
                found.push_back({event + kEndAt, *from, *to});
        }
    }
    return found;
}

} // namespace xm::memory
