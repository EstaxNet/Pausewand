// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The files of Pausewand.pak a module reads, through its host (the player's own copy first, as the host reads them).

#include "core/text_pieces.hpp"

#include <pausewand.h>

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
