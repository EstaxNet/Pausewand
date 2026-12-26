// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The lines of one label under one row: a kind's group, found again by its label or made with it (kept in a deque: the menu
// points into them), and the switch every kind's groups of that label share.

#include "unreal/holder.hpp"
#include "../common/module.hpp"
#include "../common/page_rows.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <utility>

// The element of `rows` with that label; `made` is given a new one, its label set, when there is none yet.
template <typename Rows, typename Made>
typename Rows::value_type& rowNamed(Rows& rows, const std::string& label, Made made)
{
    if (const auto found = std::ranges::find(rows, label, &Rows::value_type::label); found != rows.end())
        return *found;
    auto& row = rows.emplace_back();
    row.label = label;
    made(row);
    return row;
}

// The switch of a label on a page: its row made with the first line that asks for it, whatever its kind (`text` describes it
// when the manifest does not), then shared by the others' groups. Lives as long as the process: the menu points to it.
inline bool* switchOf(const PwHost* host, PwPage* page, const std::string& label, const char* text)
{
    static std::map<std::pair<PwPage*, std::string>, bool> switches;
    const auto [at, made] = switches.try_emplace({page, label}, false);
    if (made) {
        host->toggle(page, label.c_str(), &at->second);
        host->describe(page, xm::modules::describedOr(label, text));
    }
    return &at->second;
}

// `apply` run on the holder's thread, one at a time: `group.queued` says it waits there.
template <typename Group>
void applyOnHolder(xm::unreal::Holder& holder, Group& group, void (*apply)(Group&, const xm::unreal::Reader&))
{
    group.queued = true;
    holder.run([&group, apply](const xm::unreal::Reader& ue, std::uintptr_t) {
        apply(group, ue);
        group.queued = false;
    });
}

// Whether a group's switch is on, as the menu's thread wrote it; never for a group without one (a choice).
inline bool switchedOn(bool* on) { return on && std::atomic_ref(*on).load(); }

// rowNamed for a switch the game keeps something for: the group's `on` is its label's.
template <typename Groups>
typename Groups::value_type& switchNamed(Groups& groups, const PwHost* host, PwPage* page, const std::string& label)
{
    return rowNamed(groups, label, [&](auto& group) {
        group.on = switchOf(host, page, label, xm::modules::kGameKeepsLine);
    });
}
