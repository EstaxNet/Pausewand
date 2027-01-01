// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 3: the game's own console commands (its scripts' exec functions), run on the game's thread.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace xm::red3 {

// Finds the console's command executor and hooks the engine's tick the first time; "" when ready, else what is missing.
std::string install();

// Runs one console command ("addmoney(1000)") at the engine's next tick; `out` gets what the console printed, or why it
// could not run. False when no tick took it within `timeoutMs` (then it never runs), or the console said it failed.
// Once a tick has taken it, it is waited for to its end, however long it runs.
bool run(const std::string& command, std::string& out, int timeoutMs);
// Runs `work` (native code: the engine's own functions) on the game's thread at the engine's next tick, as run() does
// a command; false when no tick took it within `timeoutMs` (then it never runs), or it faulted (caught: the game goes on).
bool runNative(std::function<void()> work, std::string& out, int timeoutMs);

// Several commands run one after the other at the same tick, the same frame ("removefact(x)" then "addfact(x)": no
// frame sees neither); false at the first the console said failed, `out` what it printed.
bool run(const std::vector<std::string>& commands, std::string& out, int timeoutMs);

// How many times the engine stopped ticking for a while since the hook: a save or a world loading (the game's thread
// busy with it, 14 s for a save, seen 2026-12-05), or the game paused. What the game holds may have changed since.
unsigned stalls();
// How many times the engine ticked since the hook: a tick is a picture, none while it is stalled.
unsigned ticks();

} // namespace xm::red3
