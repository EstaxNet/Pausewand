// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

namespace xm {

// Replaces a function in a module's import table (the game executable's by default), by name or by ordinal (0: none).
// *original is set before the game can call the replacement. Returns true if an import was replaced.
// shortcut: only calls from that module's own code are seen (a game whose code is in a DLL names that DLL), switch to
// SafetyHook if a game calls through yet another DLL.
bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original, void* module = nullptr);

template <class Fn>
bool hookImport(const char* dll, const char* name, unsigned short ordinal, Fn replacement, Fn& original, void* module = nullptr)
{
    return patchImport(dll, name, ordinal, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original), module);
}

} // namespace xm
