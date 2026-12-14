#pragma once

// The running executable's own path, apart from manifest_start (which needs the pack keys first).

#include <windows.h>

#include <filesystem>
#include <string>

namespace xm::modules {

inline std::filesystem::path executablePath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

// A path from a manifest (UTF-8, relative to the executable's folder) made whole.
inline std::filesystem::path besideExecutable(const std::string& relative)
{
    return executablePath().parent_path() / std::filesystem::path(std::u8string(relative.begin(), relative.end()));
}

} // namespace xm::modules
