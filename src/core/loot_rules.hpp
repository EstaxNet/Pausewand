// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What auto loot takes and leaves, the same in every kit: where things lie, what the player chose, and the rule on one
// item. Apart from the game and the menu so that the tests run it.

#include <array>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace xm::loot {

// Where a thing to take lies: its word in a manifest (loot=<word>), its row's label, whether it is taken from until the
// player says otherwise (a chest may be a scene's: theirs to ask for).
struct Source {
    std::string_view word;
    const char* label;
    bool atFirst;
};
inline constexpr std::array<Source, 4> kSources{{
    {"ground", "Items on the ground", true},
    {"bodies", "Bodies", true},
    {"plants", "Plants", true},
    {"chests", "Chests and containers", false},
}};

// A source by its word; nothing for another word.
inline std::optional<std::size_t> sourceNamed(std::string_view word)
{
    for (std::size_t i = 0; i < kSources.size(); ++i)
        if (kSources[i].word == word)
            return i;
    return std::nullopt;
}

// The type (a manifest's group) no limit holds for: a coin is worth one.
inline constexpr std::string_view kMoney = "Money";
// The type of an item no group takes, last on the page.
inline constexpr const char* kOtherItems = "Miscellaneous";

// One item found, with what the game tells of it; what it does not tell refuses nothing.
struct Item {
    std::string_view type;              // its group in Add items
    std::optional<float> value, weight; // of one
    std::optional<int> grade;           // its quality, 1 the lowest; none for a type the quality limit leaves alone
    bool quest = false;                 // a quest's: theirs to ask for, then no type nor limit holds it back
};

// What the player chose, at one moment.
struct Rules {
    bool on = false, theft = false, quest = false, inCombat = false, whenFull = false;
    std::array<bool, kSources.size()> sources{};
    std::set<std::string, std::less<>> refused; // the types never taken: one the page does not list is taken
    std::set<std::string, std::less<>> always;  // the types no limit holds for
    float distance = 0;     // metres
    float leastValue = 0;   // 0: any
    float mostWeight = 0;   // 0: any
    float leastPerWeight = 0; // value for one unit of weight; 0: any
    int leastGrade = 0;     // 0: any
    int alwaysGrade = 0;    // from this quality no limit holds; 0: never

    bool operator==(const Rules&) const = default;

    bool takes(const Item& item) const
    {
        if (item.quest)
            return quest;
        if (refused.contains(item.type))
            return false;
        if (item.type == kMoney || always.contains(item.type) || (alwaysGrade > 0 && item.grade && *item.grade >= alwaysGrade))
            return true;
        if (leastPerWeight > 0 && item.value && item.weight && *item.value < leastPerWeight * *item.weight)
            return false;
        return !(leastValue > 0 && item.value && *item.value < leastValue) && !(mostWeight > 0 && item.weight && *item.weight > mostWeight) &&
               !(item.grade && *item.grade < leastGrade);
    }
};

} // namespace xm::loot
