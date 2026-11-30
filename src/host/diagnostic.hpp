#pragma once

#include "core/menu.hpp"

#include <filesystem>

namespace xm {

// A text file the player can join to a request for help: the game's executable (size and date, which tell its
// version), Pausewand's build, the modules installed, the settings kept and the end of the log. Written in
// <dir>\Pausewand\diagnostics; nothing is sent anywhere. Returns its path, or an empty path if it cannot be written.
std::filesystem::path writeDiagnostic(const std::filesystem::path& dir, const Menu& menu);

} // namespace xm
