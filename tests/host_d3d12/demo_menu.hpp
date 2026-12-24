// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include "core/i18n.hpp"
#include "core/menu.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <vector>

namespace xm {

// Fake content for the test host. In a game, modules fill the menu.
struct DemoState {
    bool god = false;
    bool stamina = true;
    bool freeze = false;
    float speed = 1.0f;
    float gameSpeed = 1.0f;
    int weather = 1;
    std::string camp = "Blockout Valley";
    std::map<std::string, int> carried;
    std::vector<std::string> shown; // the Inventory tiles, in order
};

inline void fillDemo(Menu& menu, DemoState& state)
{
    auto& player = menu.page(tr("Player"));
    player.decorate("player", "Survival and movement");
    player.toggle("Infinite health", &state.god);
    player.describe("Health lost comes back at once.");
    player.toggle("Infinite stamina", &state.stamina);
    player.info("Level", [] { return std::string("16"); });
    player.slider("Run speed", &state.speed, 0.1f, 4.0f, 0.1f);
    player.action("Heal", [] {});
    // Sections, as a manifest's section lines give them: Run speed, named by none, goes under "Other".
    player.section("Character", "Level");
    for (const char* row : {"Infinite health", "Infinite stamina", "Heal"})
        player.section("Survival", row);

    auto& world = menu.page("World");
    world.decorate("world", "Time and weather");
    world.slider("Game speed", &state.gameSpeed, 0.25f, 2.0f, 0.25f);
    world.toggle("Freeze time", &state.freeze);
    world.choice("Weather", &state.weather, {"Clear", "Rain", "Snow", "Storm"});
    world.text("Name", [&state] { return state.camp; }, [&state](std::string value) { state.camp = std::move(value); }, 40);

    // Items: a catalog to add from, and what is carried, as a game module would give them.
    static const std::pair<const char*, const char*> catalog[] = {
        {"Healing Potion", "Potions"}, {"Greater Healing Potion", "Potions"}, {"Supreme Healing Potion", "Potions"},
        {"Fire Resistance Potion", "Potions"}, {"Antitoxin", "Potions"}, {"Stamina Potion", "Potions"},
        {"Scimitar", "Weapons"}, {"Longsword", "Weapons"}, {"Hunting Bow", "Weapons"}, {"Iron Mace", "Weapons"},
        {"Leather Armor", "Armor"}, {"Chain Mail", "Armor"}, {"Round Shield", "Armor"},
        {"Wolfsbane", "Ingredients"}, {"Garlic", "Ingredients"}, {"Berries", "Ingredients"}, {"Pearl", "Ingredients"},
        {"Poor Quality Wood", "Materials"}, {"Quality Wood", "Materials"}, {"Iron Ore", "Materials"},
        {"Crypt Key", "Quest"}, {"Adventurer's Journal", "Quest"},
    };
    state.carried = {{"Healing Potion", 5}, {"Wolfsbane", 5}, {"Garlic", 6}, {"Poor Quality Wood", 17},
                     {"Scimitar", 1}, {"Leather Armor", 1}, {"Crypt Key", 1}, {"Pearl", 2}};
    menu.root().grid(tr("Add items"), tr("Add"), [&state](Page& page) {
        page.decorate("add", std::format("{} items in the catalog", std::size(catalog)));
        page.loading("Loading pictures 12/22");
        for (const auto& [title, group] : catalog) {
            const auto found = state.carried.find(title);
            page.tile({title, group, found == state.carried.end() ? "" : std::format("x {}", found->second)});
            if (title == std::string_view("Garlic")) // a description, as a game's: shown on hover and when focused
                page.describe("Weight: 0.1\nBase price: 4\n\nKeeps the night's hunters at bay, for a while.");
        }
    }, [&state](const std::vector<std::size_t>& tiles, int quantity) {
        for (const std::size_t tile : tiles)
            state.carried[catalog[tile].first] += quantity;
    });
    auto& carried = menu.root().grid(tr("Inventory"), tr("Add"), [&state](Page& page) {
        page.decorate("inventory", std::format("{} items carried", state.carried.size()));
        state.shown.clear();
        for (const auto& [title, count] : state.carried) {
            const auto entry = std::ranges::find(catalog, std::string_view(title), [](const auto& item) { return std::string_view(item.first); });
            const bool quest = entry != std::end(catalog) && std::string_view(entry->second) == "Quest";
            page.tile({title, entry == std::end(catalog) ? "Other" : entry->second, std::format("x {}", count), quest ? "QUEST" : "", quest});
            state.shown.push_back(title);
        }
    }, [&state](const std::vector<std::size_t>& tiles, int quantity) {
        for (const std::size_t tile : tiles)
            state.carried[state.shown[tile]] += quantity;
    });
    carried.alternate(tr("Remove"), [&state](const std::vector<std::size_t>& tiles, int quantity) {
        for (const std::size_t tile : tiles)
            if (int& count = state.carried[state.shown[tile]]; (count -= quantity) <= 0)
                state.carried.erase(state.shown[tile]);
    });
    // A grid still loading, to see the spinner.
    menu.root().grid("Loading", "Add", [](Page& page) { page.loading("Reading the items carried"); }, [](const std::vector<std::size_t>&, int) {});
    menu.root().action("Close", [&menu] { menu.toggleOpen(); });
}

} // namespace xm
