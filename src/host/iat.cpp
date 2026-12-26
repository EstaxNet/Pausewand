// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/iat.hpp"

#include "core/imports.hpp"
#include "host/log.hpp"

#include <windows.h>

#include <cstring>

namespace xm {

bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original, void* module)
{
    const bool patched = replaceImport(dll, name, ordinal, replacement, original, module);
    if (patched && module) {
        char path[MAX_PATH] = "?";
        GetModuleFileNameA(static_cast<HMODULE>(module), path, MAX_PATH);
        const char* file = std::strrchr(path, '\\');
        log("{} hooked in the imports of {} ({})", name, file ? file + 1 : path, dll);
    } else if (patched) {
        log("{} hooked in the game imports ({})", name, dll);
    }
    return patched;
}

} // namespace xm
