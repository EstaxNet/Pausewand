// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "memory/mapfiles.hpp"

#include "core/bytes.hpp"

#include <format>
#include <optional>

namespace xm::memory {
namespace {

constexpr std::size_t kListCount = 4, kListName = 8, kListEntries = 0x10; // a list: its count plus one, its name, its entries
constexpr std::size_t kMostLists = 16;                                    // a file with more is no map's
constexpr std::size_t kMostNameChars = 128;                               // a part's name, UTF-16

using bytes::at;

// A UTF-16 name at `offset`, its ASCII kept (an asset's name is ASCII); "" when unread.
std::string nameAt(std::span<const std::uint8_t> file, std::uint64_t offset)
{
    std::string name;
    for (std::size_t i = 0; i < kMostNameChars; ++i) {
        const auto unit = at<std::uint16_t>(file, offset + 2 * i);
        if (!unit || *unit == 0)
            return name;
        name += *unit < 0x80 ? static_cast<char>(*unit) : '?';
    }
    return name;
}

// The lists of a file starting with `magic`, each one's entries (offsets from the file's start); none when they do not read
// or it is another kind of file.
std::optional<std::vector<std::vector<std::uint64_t>>> lists(std::span<const std::uint8_t> file, std::string_view magic, std::uint64_t first)
{
    if (file.size() < magic.size() || std::memcmp(file.data(), magic.data(), magic.size()) != 0)
        return std::nullopt;
    std::vector<std::vector<std::uint64_t>> out;
    for (std::uint64_t list = first; list && out.size() < kMostLists;) {
        const auto count = at<std::int32_t>(file, list + kListCount);
        if (!count || *count < 1 || static_cast<std::uint64_t>(*count) > file.size() / sizeof(std::uint64_t))
            return std::nullopt;
        std::vector<std::uint64_t> entries;
        for (std::int32_t k = 0; k < *count - 1; ++k) {
            const auto entry = at<std::uint64_t>(file, list + kListEntries + 8 * static_cast<std::uint64_t>(k));
            if (!entry)
                return std::nullopt;
            entries.push_back(*entry);
        }
        const auto next = at<std::uint64_t>(file, list + kListEntries + 8 * entries.size());
        out.push_back(std::move(entries));
        list = next.value_or(0);
    }
    return out;
}

// The treasure of the part at `part` (its position at `position` in it); none when its name or position does not read.
std::optional<FileTreasure> treasureAt(std::span<const std::uint8_t> file, std::uint64_t part, std::uint32_t position, std::uint32_t lot)
{
    const auto name = at<std::uint64_t>(file, part);
    FileTreasure treasure{name ? nameAt(file, part + *name) : std::string{}, {}, lot};
    if (treasure.part.empty())
        return std::nullopt;
    for (std::size_t k = 0; k < treasure.position.size(); ++k) {
        const auto value = at<float>(file, part + position + sizeof(float) * k);
        if (!value)
            return std::nullopt;
        treasure.position[k] = *value;
    }
    return treasure;
}

} // namespace

std::vector<FileFoe> fileFoes(std::span<const std::uint8_t> file, const Foes& line)
{
    std::vector<FileFoe> found;
    const auto all = lists(file, line.magic, line.lists);
    if (!all || all->size() <= line.parts)
        return found;
    for (const std::uint64_t part : (*all)[line.parts]) {
        const auto data = at<std::uint64_t>(file, part + line.data);
        if (at<std::uint32_t>(file, part + line.kindAt) != line.kind || !data)
            continue;
        const auto think = at<std::int32_t>(file, part + *data + line.think), npc = at<std::int32_t>(file, part + *data + line.npc);
        if (think && npc && *think > 0 && *npc > 0)
            found.push_back({static_cast<std::uint32_t>(*think), static_cast<std::uint32_t>(*npc)});
    }
    return found;
}

std::vector<FileTreasure> fileTreasures(std::span<const std::uint8_t> file, const Treasures& line)
{
    std::vector<FileTreasure> found;
    if (line.position == 0)
        return found;
    const auto all = lists(file, line.magic, line.lists);
    if (!all || all->size() <= std::max(line.events, line.parts))
        return found;
    const auto& parts = (*all)[line.parts];
    const auto add = [&](std::uint64_t part, std::uint32_t lot) {
        if (auto treasure = treasureAt(file, part, line.position, lot))
            found.push_back(std::move(*treasure));
    };
    for (const std::uint64_t event : (*all)[line.events]) {
        const auto data = at<std::uint64_t>(file, event + line.data);
        if (at<std::uint32_t>(file, event + line.kindAt) != line.kind || !data)
            continue;
        const auto index = at<std::int32_t>(file, event + *data + line.part);
        const auto lot = at<std::int32_t>(file, event + *data + line.lot);
        if (!index || !lot || *index < 0 || static_cast<std::size_t>(*index) >= parts.size() || *lot <= 0)
            continue;
        add(parts[static_cast<std::size_t>(*index)], static_cast<std::uint32_t>(*lot));
    }
    for (const std::uint64_t part : line.given.empty() ? std::vector<std::uint64_t>{} : parts) {
        const auto data = at<std::uint64_t>(file, part + line.entity);
        const auto number = data && *data ? at<std::uint32_t>(file, part + *data) : std::nullopt;
        const auto given = std::ranges::find(line.given, number.value_or(0), &std::pair<std::uint32_t, std::uint32_t>::first);
        if (given != line.given.end())
            add(part, given->second);
    }
    return found;
}

std::vector<std::pair<std::string, std::uint32_t>> treasureFileNames(const TreasureFiles& line)
{
    std::vector<std::pair<std::string, std::uint32_t>> names;
    std::array<std::uint32_t, 4> numbers{};
    const auto each = [&](auto&& self, std::size_t letter) -> void {
        if (letter == 4) {
            std::string path = line.path;
            for (std::size_t k = 0; k < 4; ++k) {
                const std::string field = std::string("{") + static_cast<char>('a' + k) + "}";
                for (std::size_t found = path.find(field); found != std::string::npos; found = path.find(field))
                    path.replace(found, field.size(), std::format("{:02}", numbers[k]));
            }
            names.emplace_back(std::move(path), numbers[0] << 24 | numbers[1] << 16 | numbers[2] << 8 | numbers[3]);
            return;
        }
        for (const auto& [low, high] : line.ranges[letter])
            for (numbers[letter] = low; numbers[letter] <= high; ++numbers[letter])
                self(self, letter + 1);
    };
    each(each, 0);
    return names;
}

} // namespace xm::memory
