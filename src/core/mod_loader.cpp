// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/mod_loader.hpp"

#include <windows.h>

#include <algorithm>

namespace xm {
namespace {

constexpr const wchar_t* kConfigVariable = L"ME3_ATTACH_CONFIG";
constexpr std::size_t kPackageDepth = 3; // a package's own keys: in its object, in the packages array, in the whole

} // namespace

std::optional<ModLoader> modLoaderOf(std::string_view config)
{
    if (!config.starts_with('{'))
        return std::nullopt;
    ModLoader loader;
    std::size_t depth = 0;
    std::string section, key, path; // the top object's key read last, the innermost one's, the package's folder
    bool enabled = true, value = false; // the package's; whether a key's value comes next
    for (std::size_t i = 0; i < config.size(); ++i) {
        const char c = config[i];
        if (c == '"') {
            std::string text;
            for (++i; i < config.size() && config[i] != '"'; ++i) {
                if (config[i] == '\\' && i + 1 < config.size()) // a path's backslashes; its other characters come as they are
                    ++i;
                text += config[i];
            }
            if (value && depth == kPackageDepth && section == "packages" && key == "path")
                path = text;
            if (!value)
                (depth == 1 ? section : key) = text;
        } else if (c == ':') {
            value = true;
            if (depth == 1 && section == "start_online")
                loader.online = config.substr(i + 1).starts_with("true");
            if (depth == kPackageDepth && section == "packages" && key == "enabled")
                enabled = !config.substr(i + 1).starts_with("false");
        } else if (c == ',') {
            value = false;
        } else if (c == '{' || c == '[') {
            ++depth;
            value = false;
        } else if ((c == '}' || c == ']') && depth > 0) {
            if (depth == kPackageDepth && c == '}' && section == "packages") {
                if (enabled && !path.empty())
                    loader.packages.push_back(path);
                path.clear();
                enabled = true;
            }
            --depth;
            value = false;
        }
    }
    if (depth != 0) // cut short
        return std::nullopt;
    std::ranges::reverse(loader.packages);
    return loader;
}

std::optional<ModLoader> modLoader()
{
    const DWORD size = GetEnvironmentVariableW(kConfigVariable, nullptr, 0);
    if (!size)
        return std::nullopt;
    std::wstring wide(size, L'\0');
    wide.resize(GetEnvironmentVariableW(kConfigVariable, wide.data(), size));
    std::string config(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), config.data(), static_cast<int>(config.size()), nullptr, nullptr);
    return modLoaderOf(config);
}

} // namespace xm
