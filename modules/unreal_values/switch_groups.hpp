// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The lines of one label under one row: found again by its label, or made with its row. Kept in a deque: the menu points
// into them.

#include "descriptions.hpp"

#include <pausewand.h>

#include <algorithm>
#include <string>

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

// The same for a switch the game keeps something for: its row is on `page`, bound to the group's `on`.
template <typename Groups>
typename Groups::value_type& switchNamed(Groups& groups, const PwHost* host, PwPage* page, const std::string& label)
{
    return rowNamed(groups, label, [&](auto& group) {
        host->toggle(page, label.c_str(), &group.on);
        host->describe(page, descriptions::of(label, "The game keeps this while it is on."));
    });
}
