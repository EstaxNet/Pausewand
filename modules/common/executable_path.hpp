// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The running executable's own path, apart from manifest_start (which needs the pack keys first).

#include <windows.h>

#include <filesystem>
#include <string>

namespace xm::modules {

// A module's own file, the running executable's without one. A path longer than the buffer comes back cut, filling it, and
// is asked again.
inline std::filesystem::path modulePath(HMODULE module)
{
    constexpr std::size_t kLongest = 32768; // Windows' own limit
    std::wstring path(MAX_PATH, L' ');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()))) >= path.size() && path.size() < kLongest)
        path.resize(path.size() * 2);
    path.resize(length);
    return path;
}

inline std::filesystem::path executablePath()
{
    return modulePath(nullptr);
}

// A path from a manifest (UTF-8, relative to the executable's folder) made whole.
inline std::filesystem::path besideExecutable(const std::string& relative)
{
    return executablePath().parent_path() / std::filesystem::path(std::u8string(relative.begin(), relative.end()));
}

} // namespace xm::modules
