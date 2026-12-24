// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/iat.hpp"
#include "host/log.hpp"

#include <windows.h>

#include <cstring>

namespace xm {

bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original, void* module)
{
    auto* base = static_cast<BYTE*>(module ? module : GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imports.VirtualAddress)
        return false;

    bool patched = false;
    for (auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress); desc->Name; ++desc) {
        if (_stricmp(reinterpret_cast<const char*>(base + desc->Name), dll) != 0 || !desc->OriginalFirstThunk)
            continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            const bool match = IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)
                ? IMAGE_ORDINAL(names->u1.Ordinal) == ordinal
                : std::strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name, name) == 0;
            DWORD protection = 0;
            if (!match || !VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &protection))
                continue;
            if (!*original)
                *original = reinterpret_cast<void*>(slots->u1.Function);
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
            VirtualProtect(&slots->u1.Function, sizeof(void*), protection, &protection);
            patched = true;
        }
    }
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
