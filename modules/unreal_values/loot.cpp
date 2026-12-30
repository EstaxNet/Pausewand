// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "loot.hpp"

#include "objects.hpp"

#include "../common/auto_loot.hpp"
#include "../common/module.hpp"
#include "core/lower_case.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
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
xm::unreal::Inventory* g_inventory = nullptr;
std::vector<std::string> g_types;           // the page's, but Miscellaneous
std::string g_weightField, g_priceField;    // the detail lines', of an item's definition
struct Known {
    std::size_t type = 0; // g_types' index, or its size: none the page lists
    std::uintptr_t definition = 0; // the object holding its figures
    std::uintptr_t item = 0;       // its definition in the inventory's lists
};
std::unordered_map<std::string, Known> g_known; // by id in small letters, the engine's names ignoring case; the holder's thread only
std::unordered_map<std::string, Known> g_knownClasses; // the same by the name of the item's class; the holder's thread only

// What the character carries, by the items' definitions: the inventory's list, and what was taken since its reading began.
// The holder's thread, or the game's while the holder waits.
class Carrying {
public:
    static constexpr std::uintptr_t kUnlisted = 0; // an item the catalog lacks: never counted
    static constexpr std::uintptr_t kUnread = 1;   // one of a catalog not read yet: none carried is known

    // Before a look; without the inventory, nothing is counted. `around`: a list read long ago does.
    void count(xm::unreal::Inventory* inventory, bool around)
    {
        constexpr auto kRecent = std::chrono::seconds(10); // several times the pace the list is read at while asked for
        if (!inventory) {
            counted_ = false;
            countedAt_ = {};
            since_.clear();
            return;
        }
        inventory->refresh();
        const auto at = inventory->carriedAt();
        counted_ = at != Clock::time_point{} && (around || Clock::now() - at < kRecent);
        if (std::exchange(countedAt_, at) == at)
            return;
        bag_.counts.clear();
        for (const xm::unreal::CarriedItem& item : inventory->carried())
            bag_.counts[item.definition] += item.count;
        std::erase_if(since_, [&](const Taken& taken) { return taken.at < at; });
        for (const Taken& taken : since_)
            bag_.counts[taken.definition] += taken.count;
    }

    void spare(std::optional<float> room) { bag_.room = room; }

    // Whether the rules let an item through, what is carried of it counted.
    bool lets(const xm::loot::Rules& rules, xm::loot::Item item, std::uintptr_t definition)
    {
        asked_ = item;
        askedOf_ = definition;
        if (definition != kUnlisted && counted_)
            return bag_.lets(rules, item, definition);
        item.room = bag_.room;
        if (definition != kUnlisted)
            item.carried = rules.mostEach; // not counted yet: left until then
        return rules.takes(item);
    }

    // The item last asked about was taken.
    void took()
    {
        bag_.took(asked_, askedOf_);
        if (counted_ && askedOf_ != kUnlisted)
            since_.push_back({askedOf_, asked_.count, Clock::now()});
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Taken {
        std::uintptr_t definition = 0;
        int count = 0;
        Clock::time_point at;
    };
    xm::loot::Bag<std::uintptr_t> bag_;
    Clock::time_point countedAt_; // the list bag_ counts
    bool counted_ = false;        // it is there, and recent
    std::deque<Taken> since_;     // that list's reading
    xm::loot::Item asked_;
    std::uintptr_t askedOf_ = kUnlisted;
};
Carrying g_carrying;

bool lets(const xm::loot::Rules& rules, const xm::loot::Item& item, std::uintptr_t definition = Carrying::kUnlisted)
{
    return g_carrying.lets(rules, item, definition);
}

// Whether a bool of the object's, or of what its path leads to, is true, a whole number there not 0, or an array holding
// something; none when unread.
std::optional<bool> flagOf(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& field)
{
    const auto at = objects::fieldAt(ue, *xm::modules::g_host, object, field);
    if (at && (at->field.type == "ArrayProperty" || at->field.type == "MapProperty")) {
        std::int32_t count = 0; // after the elements' pointer; a map's with its holes
        return objects::readGame(at->address + sizeof(std::uintptr_t), &count, sizeof count) ? std::optional(count > 0) : std::nullopt;
    }
    if (at && (at->field.type == "ByteProperty" || at->field.type == "IntProperty")) {
        std::int32_t number = 0;
        const std::size_t size = at->field.type == "ByteProperty" ? 1 : sizeof number;
        return objects::readGame(at->address, &number, size) ? std::optional(number != 0) : std::nullopt;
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
        offer.line(loot.source, !loot.owned.empty(), loot.allQuest || loot.quest || loot.questIs || !loot.rows.empty(), static_cast<float>(line.nearMetres));
        offer.full = offer.full || loot.full.has_value();
        offer.room = offer.room || loot.limit;
        offer.combat = offer.combat || !loot.combat.empty();
        for (const std::string& type : loot.types)
            offer.addType(type);
        if (!loot.type.empty())
            offer.addType(loot.type);
        if (loot.money)
            offer.addType(xm::loot::kMoney);
        if (!loot.grades.empty())
            offer.grades = loot.grades;
    }
    return offer;
}

// A listed catalog's types, into `offer`, and its items; and each item's figures, listed too or a field of its definition.
void readInventory(const xm::ManifestInventory& inventory, xm::modules::LootOffer& offer)
{
    for (const xm::ManifestKind& kind : inventory.kinds) {
        offer.addType(kind.category);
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

// The catalog's items by id and by class, once it is read; false until then: looked at again.
bool readCatalog(const xm::unreal::Reader& ue)
{
    if (!g_known.empty())
        return true;
    if (!g_inventory)
        return false;
    for (const xm::unreal::CatalogItem& item : g_inventory->catalog()) {
        const auto type = std::ranges::find(g_types, item.category) - g_types.begin();
        const Known known{static_cast<std::size_t>(type), item.defaults ? item.defaults : item.definition, item.definition};
        g_known[xm::lowered(item.tag)] = known;
        g_knownClasses[ue.nameOf(item.definition)] = known;
    }
    return !g_known.empty();
}

// A byte of an item's definition; none when it has no such field.
std::optional<int> byteOf(const xm::unreal::Reader& ue, std::uintptr_t definition, const std::string& field)
{
    const auto at = objects::fieldAt(ue, *xm::modules::g_host, definition, field);
    std::uint8_t byte = 0;
    return at && objects::readGame(at->address, &byte, 1) ? std::optional<int>(byte) : std::nullopt;
}

// The quality of an item by its definition: a byte, 1 the lowest; none for another number (a type without qualities).
std::optional<int> gradeOf(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t definition)
{
    const auto grade = loot.grades.empty() ? std::nullopt : byteOf(ue, definition, loot.gradeField);
    return grade && *grade >= 1 && *grade <= static_cast<int>(loot.grades.size()) ? grade : std::nullopt;
}

// Whether the player's choices let `count` of an item of the catalog be taken.
bool takesKnown(const xm::unreal::Reader& ue, const xm::EachLoot& loot, const Known& known, int count, const xm::loot::Rules& rules)
{
    const auto [type, definition, listed] = known;
    // shortcut: a definition the game freed is left, its catalog read once a session; read it again if a game frees them.
    if (!ue.itemOf(definition)) {
        g_known.clear();
        g_knownClasses.clear();
        return false;
    }
    const auto is = [&](const std::optional<xm::EachLoot::ByteIs>& asked) {
        return asked && byteOf(ue, definition, asked->field) == asked->value;
    };
    if (is(loot.money))
        return lets(rules, {.type = xm::loot::kMoney});
    const auto figure = [&](const std::string& field) {
        return field.empty() ? std::nullopt : objects::numberOf(ue, *xm::modules::g_host, definition, field);
    };
    return lets(rules, {.type = type < g_types.size() ? std::string_view(g_types[type]) : std::string_view(xm::loot::kOtherItems),
                        .value = figure(g_priceField), .weight = figure(g_weightField), .grade = gradeOf(ue, loot, definition),
                        .quest = is(loot.questIs), .count = count}, listed);
}

} // namespace

void add(const PwHost* host, const std::vector<xm::ManifestEach>& lines, const std::optional<xm::ManifestInventory>& inventory, xm::unreal::Inventory* carried,
         std::function<void()> around)
{
    xm::modules::LootOffer offer = offerOf(lines);
    if (!offer.any())
        return;
    if (inventory)
        readInventory(*inventory, offer);
    if (!g_items.empty())
        offer.addType(xm::loot::kOtherItems);
    offer.sortTypes();
    g_types = offer.types;
    g_inventory = carried;
    offer.carried = carried != nullptr;
    offer.weight = told(g_weightField, &xm::loot::Item::weight);
    offer.value = told(g_priceField, &xm::loot::Item::value);
    g_page.add(host, std::move(offer), std::move(around));
    g_ready = true;
}

xm::loot::Rules rules()
{
    return g_ready ? g_page.rules() : xm::loot::Rules{};
}

void answer(int taken)
{
    g_page.answer(taken);
}

bool tell(int taken)
{
    return g_page.tell(taken);
}

void count(const xm::unreal::Reader& ue, const xm::loot::Rules& rules, bool around)
{
    g_carrying.count(rules.mostEach > 0 && readCatalog(ue) ? g_inventory : nullptr, around);
}

void spare(std::optional<float> room)
{
    g_carrying.spare(room);
}

void took()
{
    g_carrying.took();
}

bool takesListed(const std::string& id, bool quest, int count, const xm::loot::Rules& rules)
{
    const auto found = g_items.find(id);
    xm::loot::Item item = found == g_items.end() ? xm::loot::Item{.type = xm::loot::kOtherItems} : found->second;
    item.quest = quest;
    item.count = count;
    const auto known = g_known.find(xm::lowered(id));
    return lets(rules, item, known != g_known.end() ? known->second.item : g_known.empty() ? Carrying::kUnread : Carrying::kUnlisted);
}

bool says(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& field)
{
    return object && !field.empty() && flagOf(ue, object, field).value_or(false);
}

bool theft(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object)
{
    return !loot.owned.empty() && flagOf(ue, object, loot.owned).value_or(true);
}

bool leaves(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object)
{
    return std::ranges::any_of(loot.leave, [&](const std::string& field) { return flagOf(ue, object, field).value_or(true); });
}

bool takesNamed(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t itemClass, int count, const xm::loot::Rules& rules)
{
    if (!readCatalog(ue))
        return false;
    const auto known = g_knownClasses.find(ue.nameOf(itemClass));
    return known == g_knownClasses.end() ? lets(rules, {.quest = true}) : takesKnown(ue, loot, known->second, count, rules);
}

bool takes(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object, const xm::loot::Rules& rules)
{
    if (loot.allQuest)
        return lets(rules, {.quest = true});
    if (!loot.type.empty())
        return lets(rules, {.type = loot.type});
    const auto several = loot.count ? objects::numberOf(ue, *xm::modules::g_host, object, loot.count->field) : std::nullopt;
    const int count = std::max(1, static_cast<int>(several.value_or(1)));
    const auto at = objects::fieldAt(ue, *xm::modules::g_host, object, loot.item);
    if (std::uintptr_t definition = 0; at && at->field.type == "ObjectProperty")
        return objects::readGame(at->address, &definition, sizeof definition) && definition && takesNamed(ue, loot, definition, count, rules);
    std::uint32_t name[2] = {}; // an FName: its index, its number
    if (!at || at->field.type != "NameProperty" || !objects::readGame(at->address, name, sizeof name) || !name[0])
        return false;
    if (!readCatalog(ue))
        return false;
    const auto known = g_known.find(xm::lowered(ue.name(name[0], name[1])));
    return known == g_known.end() ? lets(rules, {.type = xm::loot::kOtherItems}) : takesKnown(ue, loot, known->second, count, rules);
}

} // namespace autoloot
