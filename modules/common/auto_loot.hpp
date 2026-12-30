// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Auto loot page, the same in every kit: what the player wants picked up as they walk by (core/loot_rules.hpp says
// what each choice does). A kit gives what its game can tell, then reads the rules at each of its looks. Header only.

#include "core/i18n.hpp"
#include "core/loot_rules.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xm::modules {

// What the game's auto loot can tell apart: a row only for what it can.
struct LootOffer {
    std::array<bool, loot::kSources.size()> sources{};
    std::vector<std::string> types;  // Add items' groups
    std::vector<std::string> grades; // the qualities' names, the lowest first
    bool theft = false, quest = false, value = false, weight = false, combat = false, full = false;
    bool carried = false; // how many of an item the character has
    bool room = false;    // with `full`, the weight still to spare: what would overload is left too
    float distance = 5; // metres, until the player says otherwise

    // A line taking from a source, `within` metres; whether it says what belongs to someone, and what is a quest's.
    void line(std::size_t source, bool tellsTheft, bool tellsQuest, float within)
    {
        sources[source] = true;
        theft = theft || tellsTheft;
        quest = quest || tellsQuest;
        distance = within;
    }
    bool any() const { return std::ranges::contains(sources, true); }
    void addType(std::string_view type) // each once
    {
        if (!std::ranges::contains(types, type))
            types.emplace_back(type);
    }
    // Once they are all there: in order, what no group takes last.
    void sortTypes()
    {
        std::ranges::sort(types);
        std::ranges::stable_partition(types, [](const std::string& type) { return type != loot::kOtherItems; });
    }
    // The types of a manifest's groups (each kind of item, its group), then those no group takes.
    template <typename Groups>
    void typesOf(const Groups& groups)
    {
        for (const auto& [kind, group] : groups)
            addType(group);
        addType(loot::kOtherItems);
        sortTypes();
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
        host->decorate(page_, "loot", "What is picked up as you walk by");

        if (around_) {
            host->action(page_, "Loot around me", [](void* user) { static_cast<AutoLootPage*>(user)->around_(); }, this);
            row(kTitle, "Loot around me", "Picks up at once what the choices below let through, even with auto loot off.");
        }
        host->toggle(page_, kTitle, &on_);
        row(kTitle, kTitle, "What you chose below is picked up as you walk by.");
        if (around_)
            toggle(kTitle, "Say what is picked up", says_, "A short message with how many items were picked up.");

        addSources();
        addTypes();
        addLimits();
        addConditions();
    }

    // What the player chose, now. Any thread.
    loot::Rules rules() const
    {
        const auto now = [](auto& value) { return std::atomic_ref(value).load(); };
        loot::Rules rules{.on = now(on_), .theft = now(theft_), .quest = now(quest_), .inCombat = now(inCombat_),
                          .whenFull = now(whenFull_), .distance = now(distance_)};
        for (std::size_t i = 0; i < sources_.size(); ++i)
            rules.sources[i] = now(sources_[i]);
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            if (const int taken = now(types_[i]); taken == kNeverTaken)
                rules.refused.insert(offer_.types[i]);
            else if (taken == kAlwaysTaken)
                rules.always.insert(offer_.types[i]);
        rules.leastValue = kValues[static_cast<std::size_t>(now(value_))];
        rules.mostWeight = kWeights[static_cast<std::size_t>(now(weight_))];
        rules.leastPerWeight = kValues[static_cast<std::size_t>(now(perWeight_))];
        rules.leastGrade = now(grade_); // 0 is Any, 1 the lowest quality
        rules.alwaysGrade = now(alwaysGrade_);
        rules.mostEach = kCounts[static_cast<std::size_t>(now(mostEach_))];
        return rules;
    }

    // The end of "Loot around me": how many items it took. Any thread.
    void answer(int taken) const
    {
        host_->notify(taken > 0 ? pickedUp(taken).c_str() : xm::tr("Nothing to take around you"));
    }
    // Auto loot's, at each of the kit's looks: what it took, said together once a look takes nothing more. Whether some is
    // still to say: to call again, auto loot off since or not. One thread.
    bool tell(int taken)
    {
        constexpr auto kQuiet = std::chrono::seconds(1);
        const auto now = std::chrono::steady_clock::now();
        if (taken > 0) {
            untold_ += taken;
            takenAt_ = now;
        } else if (untold_ > 0 && now - takenAt_ >= kQuiet) {
            const int all = std::exchange(untold_, 0);
            if (std::atomic_ref(says_).load())
                host_->notify(pickedUp(all).c_str());
        }
        return untold_ > 0;
    }

private:
    static constexpr const char* kTitle = "Auto loot";
    static constexpr const char* kAny = "Any";
    static constexpr const char* kNever = "Never";
    static constexpr const char* kAlways = "Always";
    enum TypeChoice : int { kNeverTaken, kTaken, kAlwaysTaken }; // a type's options: kTaken within the limits, or the last when it has none
    static constexpr float kFurthest = 30; // metres
    static constexpr std::array<float, 11> kValues{0, 5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000};
    static constexpr std::array<const char*, kValues.size()> kValueNames{kAny, "5", "10", "25", "50", "100", "250", "500", "1000", "2500", "5000"};
    static constexpr std::array<float, 7> kWeights{0, 0.5f, 1, 2, 5, 10, 20};
    static constexpr std::array<const char*, kWeights.size()> kWeightNames{kAny, "0.5", "1", "2", "5", "10", "20"};

    static constexpr std::array<int, 9> kCounts{0, 1, 3, 5, 10, 20, 50, 100, 200};
    static constexpr std::array<const char*, kCounts.size()> kCountNames{kAny, "1", "3", "5", "10", "20", "50", "100", "200"};

    static std::string pickedUp(int items) { return std::format("{}: {}", xm::tr("Items picked up"), items); }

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

    void addSources()
    {
        constexpr const char* kWhere = "Where to take from";
        for (std::size_t i = 0; i < loot::kSources.size(); ++i) {
            sources_[i] = loot::kSources[i].atFirst;
            if (offer_.sources[i])
                toggle(kWhere, loot::kSources[i].label, sources_[i], "");
        }
        if (offer_.theft)
            toggle(kWhere, "Things that belong to someone", theft_, "Off: what would be stealing is left alone.");
        if (offer_.quest)
            toggle(kWhere, "Quest items", quest_, "Off: they are left for you. On: taken whatever their type, value or weight.");
    }

    void addTypes()
    {
        constexpr const char* kTypes = "Item types";
        // The choices before the buttons that fill them: a host's pointer never moves.
        types_ = std::make_unique<int[]>(offer_.types.size());
        setTypes(true);
        host_->action(page_, "Take every type", [](void* user) { static_cast<AutoLootPage*>(user)->setTypes(true); }, this);
        row(kTypes, "Take every type", "");
        host_->action(page_, "Take no type", [](void* user) { static_cast<AutoLootPage*>(user)->setTypes(false); }, this);
        row(kTypes, "Take no type", "");
        const bool limits = offer_.value || offer_.weight || offer_.carried || !offer_.grades.empty();
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            if (limits && offer_.types[i] != loot::kMoney)
                choice(kTypes, offer_.types[i].c_str(), types_[i], std::array{kNever, "Within the limits", kAlways},
                       "Within the limits: those set below. Always: whatever the value, weight and quality.");
            else
                choice(kTypes, offer_.types[i].c_str(), types_[i], std::array{kNever, kAlways}, "");
    }

    void addLimits()
    {
        constexpr const char* kLimits = "Limits";
        if (offer_.value)
            choice(kLimits, "Minimum value", value_, kValueNames, "Items worth less are left, except money.");
        if (offer_.weight)
            choice(kLimits, "Maximum weight", weight_, kWeightNames, "Heavier items are left.");
        if (offer_.value && offer_.weight)
            choice(kLimits, "Minimum value for the weight", perWeight_, kValueNames,
                   "Items worth less than this for each unit of weight are left.");
        if (!offer_.grades.empty()) {
            std::vector<const char*> names{kAny};
            for (const std::string& grade : offer_.grades)
                names.push_back(grade.c_str());
            choice(kLimits, "Minimum quality", grade_, names, "Items of a lower quality are left.");
            names.front() = kNever;
            choice(kLimits, "Always take from quality", alwaysGrade_, names,
                   "From this quality, no limit on value or weight. A type on Never is still left.");
        }

        if (offer_.carried)
            choice(kLimits, "Maximum of each item", mostEach_, kCountNames, "Once you carry that many of an item, the others are left, except money.");
    }

    void addConditions()
    {
        constexpr const char* kWhen = "Conditions";
        distance_ = offer_.distance;
        host_->slider(page_, "Pick-up distance", &distance_, 1, kFurthest, 1);
        row(kWhen, "Pick-up distance", "In metres around you.");
        if (offer_.combat)
            toggle(kWhen, "Loot during combat", inCombat_, "Off: nothing is picked up until the fight is over.");
        if (offer_.full)
            toggle(kWhen, "Loot when overloaded", whenFull_,
                   offer_.room ? "Off: nothing that would make you carry too much is picked up." : "Off: nothing more is picked up while you carry too much.");
    }

    void setTypes(bool taken)
    {
        for (std::size_t i = 0; i < offer_.types.size(); ++i)
            std::atomic_ref(types_[i]).store(taken ? kTaken : kNeverTaken);
    }

    const PwHost* host_ = nullptr;
    PwPage* page_ = nullptr;
    LootOffer offer_;
    std::function<void()> around_;
    // The menu's, read through atomic_ref (std::atomic_ref takes no const).
    mutable bool on_ = false, theft_ = false, quest_ = false, inCombat_ = false, whenFull_ = false, says_ = true;
    mutable std::array<bool, loot::kSources.size()> sources_{};
    std::unique_ptr<int[]> types_; // a TypeChoice each
    mutable float distance_ = 0;
    mutable int value_ = 0, weight_ = 0, perWeight_ = 0, grade_ = 0, alwaysGrade_ = 0, mostEach_ = 0;
    int untold_ = 0; // items tell() has not said yet, the last taken at
    std::chrono::steady_clock::time_point takenAt_{};
};

} // namespace xm::modules
