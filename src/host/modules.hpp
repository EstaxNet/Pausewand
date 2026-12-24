// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/menu.hpp"

#include <filesystem>

namespace xm {

// Loads each DLL of Pausewand.pak's modules/ folder that exports pw_module_start, and lets it fill the menu. Windows
// loads DLLs from files only: each is copied first into `cache` (rewritten only when it changed).
// Returns the number of modules started.
int loadModules(Menu& menu, const std::filesystem::path& cache);

} // namespace xm
