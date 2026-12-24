// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The build of a game's executable: a manifest records the one it was made on, so that a game updated since is told
// (to the player at start, to the creator by the test bench).

#include <filesystem>
#include <string>

namespace xm {

// The link time its PE header records and the file's size, "6754A3F1-123456789"; an update changes one or the other.
// "" if the file cannot be read or is not an executable.
std::string exeBuild(const std::filesystem::path& exe);

} // namespace xm
