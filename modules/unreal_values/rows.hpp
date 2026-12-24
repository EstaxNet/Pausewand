// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Player page's rows, gathered from every part of the module, then given to the menu in one order (the values shown,
// the buttons and typed amounts, the switches; within each, as the manifest's order lines say); the rows its world
// lines name go to the World page.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct PwHost;
struct PwPage;

namespace rows {

// A host like `real` (which outlives the module), whose Player page rows are kept for show(); anything else goes through.
const PwHost* recorder(const PwHost* real);
// The buttons of these labels are options of an action choice (their pick=, syntax::knownPick) rather than rows: one row
// for each pick, where the first of them is. Before the recorder sees them. `run`: what such a button does, given its
// own `user` and `again` (ChoiceAction); `world`: see xm::modules::ChoiceAgain; `lost`: ChoiceAction's, none when null.
void picks(const std::map<std::string, std::string>& byLabel, void (*run)(void* user, bool again), std::uint64_t (*world)(),
           bool (*lost)(void* user));
// A choice row of that label goes with the switches rather than with the buttons (a factor, as a slider did).
void asSwitch(const std::string& label);
// The rows kept, on `page` of the real host; those named by `world` kept for showWorld().
void show(PwPage* page, const std::vector<std::string>& order, const std::vector<std::string>& world);
// The rows the world lines named, on the World page: the values shown (`values`, at its top), or the others.
void showWorld(PwPage* world, bool values);

} // namespace rows
