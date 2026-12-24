// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "memory/texts.hpp"

#include <algorithm>
#include <cstring>

namespace xm::memory {
namespace {

constexpr std::size_t kGroupSize = 16, kGroupsAt = 0xC, kStringsAt = 0x10, kOffsetsAt = 0x18;
constexpr std::size_t kFirstAt = 4, kLastAt = 8; // in a group: its first and last ids, after its index
constexpr std::size_t kOffsetSize = 8;           // one entry of the offsets table
constexpr unsigned kHighByte = 8;                // a UTF-16 unit's second byte (little-endian)

// A text without its colours ("<font color=...>word</font>"): the menu draws plain text.
std::u16string uncoloured(std::u16string text)
{
    for (const std::u16string_view tag : {u"<font ", u"</font>"})
        for (std::size_t from = text.find(tag); from != std::u16string::npos; from = text.find(tag, from)) {
            const std::size_t end = text.find(u'>', from);
            if (end == std::u16string::npos)
                break;
            text.erase(from, end + 1 - from);
        }
    return text;
}

} // namespace

std::map<std::int32_t, std::u16string> parseTexts(std::span<const std::uint8_t> data, std::uint64_t loadedAt)
{
    std::map<std::int32_t, std::u16string> texts;
    const auto at = [&](std::size_t offset, auto type) {
        decltype(type) value{};
        if (offset <= data.size() && sizeof(value) <= data.size() - offset) // no wrap on a wrong file's offset
            std::memcpy(&value, data.data() + offset, sizeof(value));
        return value;
    };
    const auto relative = [&](std::uint64_t offset) { return offset >= loadedAt ? offset - loadedAt : offset; };
    const std::uint32_t groups = at(kGroupsAt, std::uint32_t{});
    const std::uint64_t strings = std::min<std::uint64_t>(at(kStringsAt, std::uint32_t{}), data.size() / kOffsetSize);
    const std::uint64_t offsets = relative(at(kOffsetsAt, std::uint64_t{}));
    std::uint64_t walked = 0; // texts gone through: a wrong file's groups stop at the count of texts, not billions
    for (std::uint32_t k = 0; k < groups && kTextsHeader + (k + 1) * kGroupSize <= data.size(); ++k) {
        const std::size_t group = kTextsHeader + k * kGroupSize;
        const auto index = at(group, std::int32_t{});
        const auto first = at(group + kFirstAt, std::int32_t{});
        const auto last = at(group + kLastAt, std::int32_t{});
        const std::int64_t count = static_cast<std::int64_t>(last) - first + 1;
        if (index < 0 || count <= 0 || static_cast<std::uint64_t>(index) + count > strings || (walked += count) > strings)
            break; // not a text file's groups
        for (std::int64_t i = 0; i < count; ++i) {
            const auto id = static_cast<std::int32_t>(first + i);
            const std::uint64_t text = relative(at(offsets + kOffsetSize * (static_cast<std::uint64_t>(index) + i), std::uint64_t{}));
            if (text == 0 || text >= data.size())
                continue;
            std::u16string value;
            for (std::size_t c = text; c + 1 < data.size(); c += 2) {
                const auto unit = static_cast<char16_t>(data[c] | (data[c + 1] << kHighByte));
                if (!unit)
                    break;
                value.push_back(unit);
            }
            texts[id] = uncoloured(std::move(value));
        }
    }
    return texts;
}

} // namespace xm::memory
