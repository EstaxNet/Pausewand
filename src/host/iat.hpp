#pragma once

namespace xm {

// Replaces a function in the game executable's import table, by name or by ordinal (0: none).
// *original is set before the game can call the replacement. Returns true if an import was replaced.
// shortcut: only calls from the executable are seen, switch to SafetyHook if a game goes through a DLL.
bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original);

template <class Fn>
bool hookImport(const char* dll, const char* name, unsigned short ordinal, Fn replacement, Fn& original)
{
    return patchImport(dll, name, ordinal, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original));
}

} // namespace xm
