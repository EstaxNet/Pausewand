// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/iat.hpp"
#include "host/log.hpp"
#include "core/executable.hpp"

#include <windows.h>

#include <cstring>

namespace xm {
namespace {

// The slot written with `replacement`; false when it cannot be.
bool writeSlot(IMAGE_THUNK_DATA& slot, void* replacement)
{
    DWORD protection = 0;
    if (!VirtualProtect(&slot.u1.Function, sizeof(void*), PAGE_READWRITE, &protection))
        return false;
    slot.u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
    VirtualProtect(&slot.u1.Function, sizeof(void*), protection, &protection);
    return true;
}

// `each(slot)` for every import of that name, or ordinal, between those names and slots.
template <typename Each>
void eachNamed(BYTE* base, DWORD namesAt, DWORD slotsAt, const char* name, unsigned short ordinal, Each each)
{
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + namesAt);
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + slotsAt);
    for (; names->u1.AddressOfData; ++names, ++slots)
        if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)
                ? IMAGE_ORDINAL(names->u1.Ordinal) == ordinal
                : std::strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name, name) == 0)
            each(*slots);
}

// The same among the imports a module binds at their first call (an engine's gamepad functions): the slot may hold the
// code that binds it, which would write the real function over the replacement, so the original is asked of Windows.
bool patchDelayed(BYTE* base, const IMAGE_DATA_DIRECTORY& imports, const char* dll, const char* name, unsigned short ordinal,
                  void* replacement, void** original)
{
    if (!imports.VirtualAddress)
        return false;
    bool patched = false;
    for (auto* desc = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + imports.VirtualAddress); desc->DllNameRVA; ++desc) {
        if (!desc->Attributes.RvaBased || _stricmp(reinterpret_cast<const char*>(base + desc->DllNameRVA), dll) != 0)
            continue;
        eachNamed(base, desc->ImportNameTableRVA, desc->ImportAddressTableRVA, name, ordinal, [&](IMAGE_THUNK_DATA& slot) {
            if (!*original)
                if (const HMODULE library = LoadLibraryExA(dll, nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS))
                    *original = reinterpret_cast<void*>(GetProcAddress(library, name));
            patched |= *original && writeSlot(slot, replacement);
        });
    }
    return patched;
}

} // namespace

bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original, void* module)
{
    auto* base = static_cast<BYTE*>(module ? module : GetModuleHandleW(nullptr));
    const auto* nt = executable::headers(reinterpret_cast<std::uintptr_t>(base));
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    bool patched = patchDelayed(base, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT], dll, name, ordinal, replacement, original);
    for (auto* desc = imports.VirtualAddress ? reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress) : nullptr;
         desc && desc->Name; ++desc) {
        if (_stricmp(reinterpret_cast<const char*>(base + desc->Name), dll) != 0 || !desc->OriginalFirstThunk)
            continue;
        eachNamed(base, desc->OriginalFirstThunk, desc->FirstThunk, name, ordinal, [&](IMAGE_THUNK_DATA& slot) {
            if (!*original)
                *original = reinterpret_cast<void*>(slot.u1.Function);
            patched |= writeSlot(slot, replacement);
        });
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
