// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The texts read from the game, kept as a file: a first line with the format, then one line per text, "key<TAB>text",
// tabs, line breaks and backslashes escaped in both (a row's id is a string of the game's). Pure: the tests read and write it without a game.

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xm::unreal {

inline constexpr std::string_view kTextCacheFormat = "pausewand texts 1";

// The texts of a saved cache; none if its first line is another format ("... texts 12" is not read as this one).
inline std::unordered_map<std::string, std::string> readTextCache(std::string_view saved)
{
    std::unordered_map<std::string, std::string> texts;
    if (saved.substr(0, saved.find('\n')) != kTextCacheFormat)
        return texts;
    std::size_t at = saved.find('\n');
    while (at != std::string_view::npos && at + 1 < saved.size()) {
        const std::size_t end = saved.find('\n', at + 1);
        const std::string_view line = saved.substr(at + 1, end == std::string_view::npos ? std::string_view::npos : end - at - 1);
        at = end;
        const std::size_t tab = line.find('\t');
        if (tab == std::string_view::npos)
            continue;
        const auto unescape = [](std::string_view escaped) {
            std::string text;
            for (std::size_t i = 0; i < escaped.size(); ++i)
                if (escaped[i] == '\\' && i + 1 < escaped.size()) {
                    const char next = escaped[++i];
                    text += next == 't' ? '\t' : next == 'n' ? '\n' : next;
                } else {
                    text += escaped[i];
                }
            return text;
        };
        texts.emplace(unescape(line.substr(0, tab)), unescape(line.substr(tab + 1)));
    }
    return texts;
}

// The file for `texts`, sorted by key.
inline std::string writeTextCache(const std::unordered_map<std::string, std::string>& texts)
{
    std::vector<const std::pair<const std::string, std::string>*> sorted;
    for (const auto& entry : texts)
        sorted.push_back(&entry);
    std::ranges::sort(sorted, {}, [](const auto* entry) { return entry->first; });
    std::string file(kTextCacheFormat);
    const auto escape = [&file](std::string_view text) {
        for (const char c : text)
            file += c == '\t' ? std::string("\\t") : c == '\n' ? std::string("\\n") : c == '\\' ? std::string("\\\\") : std::string(1, c);
    };
    for (const auto* entry : sorted) {
        file += '\n';
        escape(entry->first);
        file += '\t';
        escape(entry->second);
    }
    return file;
}

} // namespace xm::unreal
