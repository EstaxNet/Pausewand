// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Auto loot page, the same in every kit: what the player wants picked up as they walk by (core/loot_rules.hpp says
// what each choice does). A kit gives what its game can tell, then reads the rules at each of its looks. Header only.

#include "core/loot_rules.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace xm::modules {

// "Loot around me" found nothing it may take.
inline constexpr const char* kNothingAround = "Nothing to take around you";

// What the game's auto loot can tell apart: a row only for what it can.
struct LootOffer {
    std::array<bool, loot::kSources.size()> sources{};
    std::vector<std::string> types;  // Add items' groups
    std::vector<std::string> grades; // the qualities' names, the lowest first
    bool theft = false, value = false, weight = false, combat = false, full = false;
    float distance = 5; // metres, until the player says otherwise

    // A line taking from a source, `within` metres; `tellsTheft`: it says what belongs to someone.
    void line(std::size_t source, bool tellsTheft, float within)
    {
        sources[source] = true;
        theft = theft || tellsTheft;
        distance = within;
    }
    bool any() const { return std::ranges::contains(sources, true); }
    // The types of a manifest's groups (each kind of item, its group), then those no group takes.
    template <typename Groups>
    void typesOf(const Groups& groups)
    {
        std::set<std::string> each;
        for (const auto& [kind, group] : groups)
            each.insert(group);
        types.assign(each.begin(), each.end());
        types.emplace_back(loot::kOtherItems);
    }
};

class AutoLootPage {
public:
    AutoLootPage() = default;
    // Not moved: the host writes into it.
    AutoLootPage(const AutoLootPage&) = delete;
    AutoLootPage& operator=(const AutoLootPage&) = delete;

    // The page, on the module's start; `around` is what its button does, on the render thread (none: no button, the
    // game itself does the picking up).
    void add(const PwHost* host, LootOffer offer, std::function<void()> around)
    {
        offer_ = std::move(offer);
        around_ = std::move(around);
        page_ = host->page(host->root, kTitle);
        host_ = host;
        host->decorate(page_, "loot", "What is picked up as you walk by; quest items never are");

        if (around_) {
            host->action(page_, "Loot around me", [](void* user) { static_cast<AutoLootPage*>(user)->around_(); }, this);
            row(kTitle, "Loot around me", "Picks up at once what the choices below let through, even with auto loot off.");
        }
        host->toggle(page_, kTitle, &on_);
        row(kTitle, kTitle, "What you chose below is picked up as you walk by.");

        constexpr const char* kWhere = "Where to take from";
        for (std::size_t i = 0; i < loot::kSources.size(); ++i) {
            sources_[i] = loot::kSources[i].atFirst;
            if (offer_.sources[i])
                toggle(kWhere, loot::kSources[i].label, sources_[i], "");
        }
        if (offer_.theft)
            toggle(kWhere, "Things that belong to someone", theft_, "Off: what would be stealing is left alone.");

        constexpr const char* kTypes = "Item types";
        // The boxes before the buttons that fill them: a host's pointer never moves.
        types_ = std::make_unique<bool[]>(offer_.types.size());
        setTypes(true);
        host->action(page_, "Take every type", [](void* user) { static_cast<AutoLootPage*>(user)->setTypes(true); }, this);
        row(kTypes, "Take every type", "");
        host->action(page_, "Take no type", [](void* user) { static_cast<AutoLootPage*>(user)->setTypes(false); }, this);
        row(kTypes, "Take no type", "");
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            toggle(kTypes, offer_.types[i].c_str(), types_[i], "");

        constexpr const char* kLimits = "Limits";
        if (offer_.value)
            choice(kLimits, "Minimum value", value_, kValueNames, "Items worth less are left, except money.");
        if (offer_.weight)
            choice(kLimits, "Maximum weight", weight_, kWeightNames, "Heavier items are left.");
        if (!offer_.grades.empty()) {
            std::vector<const char*> names{kAny};
            for (const std::string& grade : offer_.grades)
                names.push_back(grade.c_str());
            choice(kLimits, "Minimum quality", grade_, names, "Items of a lower quality are left.");
        }

        constexpr const char* kWhen = "Conditions";
        distance_ = offer_.distance;
        host->slider(page_, "Pick-up distance", &distance_, 1, kFurthest, 1);
        row(kWhen, "Pick-up distance", "In metres around you.");
        if (offer_.combat)
            toggle(kWhen, "Loot during combat", inCombat_, "Off: nothing is picked up until the fight is over.");
        if (offer_.full)
            toggle(kWhen, "Loot when overloaded", whenFull_, "Off: nothing more is picked up while you carry too much.");
    }

    // What the player chose, now. Any thread.
    loot::Rules rules() const
    {
        const auto now = [](auto& value) { return std::atomic_ref(value).load(); };
        loot::Rules rules{.on = now(on_), .theft = now(theft_), .inCombat = now(inCombat_), .whenFull = now(whenFull_),
                          .distance = now(distance_)};
        for (std::size_t i = 0; i < sources_.size(); ++i)
            rules.sources[i] = now(sources_[i]);
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            if (!now(types_[i]))
                rules.refused.insert(offer_.types[i]);
        rules.leastValue = kValues[static_cast<std::size_t>(now(value_))];
        rules.mostWeight = kWeights[static_cast<std::size_t>(now(weight_))];
        rules.leastGrade = now(grade_); // 0 is Any, 1 the lowest quality
        return rules;
    }

private:
    static constexpr const char* kTitle = "Auto loot";
    static constexpr const char* kAny = "Any";
    static constexpr float kFurthest = 30; // metres
    static constexpr std::array<float, 8> kValues{0, 5, 10, 25, 50, 100, 250, 500};
    static constexpr std::array<const char*, 8> kValueNames{kAny, "5", "10", "25", "50", "100", "250", "500"};
    static constexpr std::array<float, 7> kWeights{0, 0.5f, 1, 2, 5, 10, 20};
    static constexpr std::array<const char*, 7> kWeightNames{kAny, "0.5", "1", "2", "5", "10", "20"};

    // The last row added, filed under its section and explained.
    void row(const char* section, const char* label, const char* about)
    {
        if (*about)
            host_->describe(page_, about);
        if (PW_HAS(host_, section))
            host_->section(page_, section, label);
    }

    void toggle(const char* section, const char* label, bool& value, const char* about)
    {
        host_->toggle(page_, label, &value);
        row(section, label, about);
    }

    template <typename Names>
    void choice(const char* section, const char* label, int& chosen, const Names& names, const char* about)
    {
        host_->choice(page_, label, &chosen, names.data(), static_cast<int>(names.size()));
        row(section, label, about);
    }

    void setTypes(bool taken)
    {
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            std::atomic_ref(types_[i]).store(taken);
    }

    const PwHost* host_ = nullptr;
    PwPage* page_ = nullptr;
    LootOffer offer_;
    std::function<void()> around_;
    // The menu's, read through atomic_ref (std::atomic_ref takes no const).
    mutable bool on_ = false, theft_ = false, inCombat_ = false, whenFull_ = false;
    mutable std::array<bool, loot::kSources.size()> sources_{};
    std::unique_ptr<bool[]> types_;
    mutable float distance_ = 0;
    mutable int value_ = 0, weight_ = 0, grade_ = 0;
};

} // namespace xm::modules
