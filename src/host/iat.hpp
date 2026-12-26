// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

namespace xm {

// core/imports' replaceImport, said in the log.
bool patchImport(const char* dll, const char* name, unsigned short ordinal, void* replacement, void** original, void* module = nullptr);

template <class Fn>
bool hookImport(const char* dll, const char* name, unsigned short ordinal, Fn replacement, Fn& original, void* module = nullptr)
{
    return patchImport(dll, name, ordinal, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original), module);
}

} // namespace xm
