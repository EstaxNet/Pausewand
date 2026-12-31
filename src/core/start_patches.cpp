// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/start_patches.hpp"

#include "core/bytes.hpp"
#include "core/read_number.hpp"
#include "core/text_pieces.hpp"

#define NOMINMAX
#include "core/own_memory.hpp"

#include <format>

namespace xm::start_patches {

std::string fileOf(std::string_view game)
{
    return std::format("start/{}.txt", game);
}

std::string toText(const Found& found)
{
    std::string text = std::format("{}\t{}\n", found.library, found.build);
    for (const Patch& patch : found.patches)
        text += std::format("{}\t{:X}\t{}\t{}\t{}\n", patch.on ? "on" : "off", patch.at, bytes::toHex(patch.original.data(), patch.original.size()), bytes::toHex(patch.written.data(), patch.written.size()), patch.from);
    return text;
}

std::optional<Found> read(std::string_view text)
{
    if (!text.ends_with('\n')) // cut short, or empty
        return std::nullopt;
    const std::vector<std::string> lines = partsOf(text.substr(0, text.size() - 1), '\n');
    const std::vector<std::string> head = partsOf(lines.front(), '\t');
    if (head.size() != 2 || head[1].empty())
        return std::nullopt;
    Found found{head[0], head[1], {}};
    for (std::size_t i = 1; i < lines.size(); ++i) {
        constexpr std::size_t kFields = 5;
        const std::vector<std::string> fields = partsOf(lines[i], '\t');
        if (fields.size() != kFields || (fields[0] != "on" && fields[0] != "off"))
            return std::nullopt;
        std::uint32_t at = 0;
        auto original = bytes::ofHex(fields[2]), written = bytes::ofHex(fields[3]);
        if (!readNumber(fields[1], at, 16) || !original || original->empty() || !written || written->size() != original->size())
            return std::nullopt;
        found.patches.push_back({fields[0] == "on", at, std::move(*original), std::move(*written), fields[4]});
    }
    return found;
}

std::optional<detour::Patched> put(std::uintptr_t library, const Patch& patch, bool on)
{
    const std::vector<std::uint8_t>&wanted = on ? patch.written : patch.original, &expected = on ? patch.original : patch.written;
    std::vector<std::uint8_t> there(expected.size());
    if (there.empty() || !own_memory::readBytes(library + patch.at, there.data(), there.size()) || there != expected || there == wanted)
        return std::nullopt;
    return detour::writePatch(library + patch.at, wanted.data(), wanted.size());
}

} // namespace xm::start_patches
