// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "loot.hpp"

#include "objects.hpp"

#include "../common/auto_loot.hpp"
#include "../common/module.hpp"
#include "core/lower_case.hpp"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace autoloot {
namespace {

// The manifest's detail lines the limits go by.
constexpr const char* kWeight = "Weight";
constexpr const char* kPrice = "Base price";

xm::modules::AutoLootPage g_page;
std::unordered_map<std::string, xm::loot::Item> g_items; // a listed catalog's, by id; its types are the manifest's texts
std::atomic<bool> g_ready = false; // add done: the page and what add fills only read from then on

// A catalog the game's tables make (items with fields): read once the game has them.
Catalog g_catalog;
std::vector<std::string> g_types;           // the page's, but Miscellaneous
std::string g_weightField, g_priceField;    // the detail lines', of an item's definition
struct Known {
    std::size_t type = 0; // g_types' index, or its size: none the page lists
    std::uintptr_t definition = 0;
};
std::unordered_map<std::string, Known> g_known; // by id in small letters, the engine's names ignoring case; the holder's thread only

void addTypes(std::vector<std::string>& types, const std::vector<std::string>& more)
{
    for (const std::string& type : more)
        if (!std::ranges::contains(types, type))
            types.push_back(type);
}

// Whether a bool of the object's, or of what its path leads to, is true, or an array there holds something; none when unread.
std::optional<bool> flagOf(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& field)
{
    const auto at = objects::fieldAt(ue, *xm::modules::g_host, object, field);
    if (at && at->field.type == "ArrayProperty") {
        std::int32_t count = 0; // after the elements' pointer
        return objects::readGame(at->address + sizeof(std::uintptr_t), &count, sizeof count) ? std::optional(count > 0) : std::nullopt;
    }
    return at && at->field.type == "BoolProperty" ? objects::boolAt(*xm::modules::g_host, at->address, at->field) : std::nullopt;
}

// What the lines with loot= can tell apart.
xm::modules::LootOffer offerOf(const std::vector<xm::ManifestEach>& lines)
{
    xm::modules::LootOffer offer;
    for (const xm::ManifestEach& line : lines) {
        if (!line.loot)
            continue;
        const xm::EachLoot& loot = *line.loot;
        offer.line(loot.source, !loot.owned.empty(), static_cast<float>(line.nearMetres));
        offer.full = offer.full || !loot.full.empty();
        offer.combat = offer.combat || !loot.combat.empty();
        addTypes(offer.types, loot.types);
        if (!loot.type.empty())
            addTypes(offer.types, {loot.type});
        if (!loot.grades.empty())
            offer.grades = loot.grades;
    }
    return offer;
}

// A listed catalog's types, into `types`, and its items; and each item's figures, listed too or a field of its definition.
void readInventory(const xm::ManifestInventory& inventory, std::vector<std::string>& types)
{
    for (const xm::ManifestKind& kind : inventory.kinds) {
        addTypes(types, {kind.category});
        for (const xm::ManifestListed& item : kind.items)
            g_items[item.id].type = kind.category;
    }
    for (const xm::ManifestDetail& detail : inventory.details) {
        const bool weight = detail.label == kWeight;
        if (!weight && detail.label != kPrice)
            continue;
        if (detail.values.empty() && !detail.fields.empty())
            (weight ? g_weightField : g_priceField) = detail.fields.front();
        for (const auto& [id, number] : detail.values) { // an id no kind lists may have figures all the same
            xm::loot::Item& item = g_items.try_emplace(id, xm::loot::Item{.type = xm::loot::kOtherItems}).first->second;
            (weight ? item.weight : item.value) = static_cast<float>(number);
        }
    }
}

// Whether a figure is told, by a field of the items' definitions or for one of the items listed.
bool told(const std::string& field, std::optional<float> xm::loot::Item::*figure)
{
    return !field.empty() || std::ranges::any_of(g_items, [&](const auto& item) { return (item.second.*figure).has_value(); });
}

// The catalog's items by id, once it is read.
void readCatalog()
{
    for (const xm::unreal::CatalogItem& item : g_catalog()) {
        const auto type = std::ranges::find(g_types, item.category) - g_types.begin();
        g_known[xm::lowered(item.tag)] = {static_cast<std::size_t>(type), item.defaults ? item.defaults : item.definition};
    }
}

// The quality of an item by its definition: a byte, 1 the lowest; none for another number (a type without qualities).
std::optional<int> gradeOf(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t definition)
{
    const auto at = loot.grades.empty() ? std::nullopt : objects::fieldAt(ue, *xm::modules::g_host, definition, loot.gradeField);
    std::uint8_t byte = 0;
    return at && objects::readGame(at->address, &byte, 1) && byte >= 1 && byte <= loot.grades.size() ? std::optional<int>(byte) : std::nullopt;
}

} // namespace

void add(const PwHost* host, const std::vector<xm::ManifestEach>& lines, const std::optional<xm::ManifestInventory>& inventory, Catalog catalog,
         std::function<void()> around)
{
    xm::modules::LootOffer offer = offerOf(lines);
    if (!offer.any())
        return;
    if (inventory)
        readInventory(*inventory, offer.types);
    std::ranges::sort(offer.types);
    g_types = offer.types;
    g_catalog = std::move(catalog);
    if (!g_items.empty())
        offer.types.emplace_back(xm::loot::kOtherItems);
    offer.weight = told(g_weightField, &xm::loot::Item::weight);
    offer.value = told(g_priceField, &xm::loot::Item::value);
    g_page.add(host, std::move(offer), std::move(around));
    g_ready = true;
}

xm::loot::Rules rules()
{
    return g_ready ? g_page.rules() : xm::loot::Rules{};
}

xm::loot::Item itemOf(const std::string& id)
{
    const auto found = g_items.find(id);
    return found == g_items.end() ? xm::loot::Item{.type = xm::loot::kOtherItems} : found->second;
}

bool fighting(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t pawn)
{
    return !loot.combat.empty() && flagOf(ue, pawn, loot.combat).value_or(false);
}

bool takes(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object, const xm::loot::Rules& rules)
{
    if (!loot.owned.empty() && !rules.theft && flagOf(ue, object, loot.owned).value_or(true)) // unread: perhaps a theft
        return false;
    if (!loot.type.empty())
        return rules.takes({.type = loot.type});
    const auto at = objects::fieldAt(ue, *xm::modules::g_host, object, loot.item);
    std::uint32_t name[2] = {}; // an FName: its index, its number
    if (!at || at->field.type != "NameProperty" || !objects::readGame(at->address, name, sizeof name) || !name[0])
        return false;
    if (g_known.empty())
        readCatalog();
    if (g_known.empty())
        return false; // the catalog not read yet: looked at again
    const auto known = g_known.find(xm::lowered(ue.name(name[0], name[1])));
    if (known == g_known.end())
        return rules.takes({.type = xm::loot::kOtherItems});
    const auto [type, definition] = known->second;
    // shortcut: a definition the game freed is left, its catalog read once a session; read it again if a game frees them.
    if (!ue.itemOf(definition)) {
        g_known.clear();
        return false;
    }
    const auto figure = [&](const std::string& field) {
        return field.empty() ? std::nullopt : objects::numberOf(ue, *xm::modules::g_host, definition, field);
    };
    return rules.takes({.type = type < g_types.size() ? std::string_view(g_types[type]) : std::string_view(xm::loot::kOtherItems),
                        .value = figure(g_priceField), .weight = figure(g_weightField), .grade = gradeOf(ue, loot, definition)});
}

} // namespace autoloot
