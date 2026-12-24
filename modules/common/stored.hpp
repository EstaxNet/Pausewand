// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The files of Pausewand.pak a module reads, through its host (the player's own copy first, as the host reads them).

#include <pausewand.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace xm::modules {

// A file of Pausewand.pak, or nullopt.
inline std::optional<std::string> stored(const PwHost* host, const std::string& name)
{
    const std::size_t size = host->fileRead(name.c_str(), nullptr, 0);
    if (size == static_cast<std::size_t>(-1))
        return std::nullopt;
    std::string content(size, '\0');
    host->fileRead(name.c_str(), content.data(), content.size());
    return content;
}

// `text` cut at each `separator`, empty parts kept.
inline std::vector<std::string> partsOf(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    for (std::size_t at = 0; at <= text.size();) {
        const std::size_t end = std::min(text.find(separator, at), text.size());
        parts.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return parts;
}

// The lines of a file of Pausewand.pak, none when it is absent; the last may be empty.
inline std::vector<std::string> storedLines(const PwHost* host, const std::string& name)
{
    const std::optional<std::string> text = stored(host, name);
    return text ? partsOf(*text, '\n') : std::vector<std::string>{};
}

inline std::vector<std::string> storedNames(const PwHost* host, const std::string& prefix)
{
    std::vector<std::string> names;
    host->fileList(prefix.c_str(), [](const char* name, void* user) { static_cast<std::vector<std::string>*>(user)->push_back(name); },
                   &names);
    return names;
}

} // namespace xm::modules
