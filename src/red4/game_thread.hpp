// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The game's thread: work run on it after each of the running state's ticks.

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace xm::red4 {

// Hooks the running state's OnTick, at `onTick`, once for the module's life; "" on success (or hooked already), else what
// failed. Several modules may: each chains after the one before.
std::string hookTick(std::uintptr_t onTick);

// `job` run on the game's thread at its next tick; false when no tick took it within `timeout` (then it never runs: it
// refers to the caller's stack). Once started, it is waited out. Inside such a job: run at once.
bool onGameThread(std::function<void()> job, std::chrono::milliseconds timeout, std::string& error);

} // namespace xm::red4
