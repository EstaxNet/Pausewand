// REDengine 3: the game's own console commands (its scripts' exec functions), run on the game's thread.
#pragma once

#include <string>

namespace xm::red3 {

// Finds the console's command executor and hooks the engine's tick the first time; "" when ready, else what is missing.
std::string install();

// Runs one console command ("addmoney(1000)") at the engine's next tick; `out` gets what the console printed, or why it
// could not run. False when it did not run within `timeoutMs`, or the console said it failed.
bool run(const std::string& command, std::string& out, int timeoutMs);

} // namespace xm::red3
