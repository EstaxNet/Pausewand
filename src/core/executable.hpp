// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A module of this process (the game's executable, a DLL) as Windows loaded it: its headers, sections and extent, read in
// place. Header only; for sources that include windows.h without its min and max macros.

#include "pattern.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace xm::executable {

// Every module of this process; none when Windows does not list them.
inline std::vector<HMODULE> modules()
{
    constexpr std::size_t kMostModules = 1024;
    std::vector<HMODULE> all(kMostModules);
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), all.data(), static_cast<DWORD>(all.size() * sizeof(HMODULE)), &bytes))
        bytes = 0;
    all.resize(std::min<std::size_t>(all.size(), bytes / sizeof(HMODULE))); // `bytes`: what all would take
    return all;
}

// The game's executable, or another module by its name; 0 when it is not loaded.
inline std::uintptr_t base(const wchar_t* module = nullptr)
{
    return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(module));
}

inline const IMAGE_NT_HEADERS64* headers(std::uintptr_t base)
{
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}

inline std::span<const IMAGE_SECTION_HEADER> sections(std::uintptr_t base)
{
    const IMAGE_NT_HEADERS64* nt = headers(base);
    return {IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections};
}

// The module's first address and the one past its last; none (0, 0) for no module.
inline std::pair<std::uintptr_t, std::uintptr_t> extent(std::uintptr_t base)
{
    return {base, base ? base + headers(base)->OptionalHeader.SizeOfImage : 0};
}

// The module's code, region by region, until `visit(bytes)` returns true: a protection can leave holes in a section, whose
// read would fault (a guard page, one that only runs).
template <typename Visit>
void eachCodeRegion(std::uintptr_t base, Visit visit)
{
    for (const IMAGE_SECTION_HEADER& section : sections(base)) {
        if (!(section.Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        const std::uintptr_t end = base + section.VirtualAddress + section.Misc.VirtualSize;
        MEMORY_BASIC_INFORMATION info{};
        for (std::uintptr_t at = base + section.VirtualAddress; at < end;
             at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
            if (!VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof(info)))
                break;
            const std::uintptr_t regionEnd = std::min<std::uintptr_t>(end, reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize);
            const bool readable = info.State == MEM_COMMIT && info.Protect && !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                                  (info.Protect & 0xFF) != PAGE_EXECUTE;
            if (readable && visit(std::span(reinterpret_cast<const std::uint8_t*>(at), regionEnd - at)))
                return;
        }
    }
}

// The first match of a signature ("48 8B ?? 05") in the module's code; 0 without one.
// shortcut: one straddling two regions is not found, fine while sections stay in one block.
inline std::uintptr_t find(std::uintptr_t base, std::string_view signature)
{
    const std::vector<int> pattern = parsePattern(signature);
    const std::uint8_t* found = nullptr;
    if (base && !pattern.empty())
        eachCodeRegion(base, [&](std::span<const std::uint8_t> code) {
            found = findPattern(code, pattern);
            return found != nullptr;
        });
    return reinterpret_cast<std::uintptr_t>(found);
}

// The signature's only match in the module's code; 0 without one, or with a second: nothing tells which is meant.
inline std::uintptr_t findOnly(std::uintptr_t base, std::string_view signature)
{
    const std::vector<int> pattern = parsePattern(signature);
    const std::uint8_t* found = nullptr;
    bool twice = false;
    if (base && !pattern.empty())
        eachCodeRegion(base, [&](std::span<const std::uint8_t> code) {
            const std::uint8_t* const first = findPattern(code, pattern);
            twice = first && (found || findPattern(code.subspan(static_cast<std::size_t>(first - code.data()) + 1), pattern));
            found = first ? first : found;
            return twice;
        });
    return twice ? 0 : reinterpret_cast<std::uintptr_t>(found);
}

} // namespace xm::executable
