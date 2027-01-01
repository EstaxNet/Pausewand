// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// First or third person, one row of the menu's own page, the same in every game: the game's own view at first, the other one
// for the kit to make. Header only.

#include "module.hpp"

#include <pausewand.h>

#include <array>
#include <atomic>
#include <string>
#include <utility>

namespace xm::modules {

enum class View { FirstPerson, ThirdPerson };

inline int g_viewChosen = 0; // the row's option, 0 the game's own: written by the menu (read through atomic_ref)

// The row of a manifest's view line, in a game seen in `own`. Once.
inline void addViewRow(const PwHost* host, const std::string& label, View own)
{
    std::array options{"First person", "Third person"};
    if (own == View::ThirdPerson)
        std::swap(options[0], options[1]);
    PwPage* const page = menuPage(host);
    host->choice(page, label.c_str(), &g_viewChosen, options.data(), static_cast<int>(options.size()));
    host->describe(page, describedOr(label, ""));
}

// Whether the player asks for the other view than the game's own. Any thread.
inline bool otherViewWanted() { return std::atomic_ref(g_viewChosen).load() != 0; }

} // namespace xm::modules
