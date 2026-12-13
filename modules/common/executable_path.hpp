#pragma once

// The running executable's own path, apart from manifest_start (which needs the pack keys first).

#include <windows.h>

#include <filesystem>

namespace xm::modules {

inline std::filesystem::path executablePath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

} // namespace xm::modules
