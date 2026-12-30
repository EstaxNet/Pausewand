// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Auto loot for games read through their memory: the worker finds what lies within reach and what the player's choices
// let through, then the game's own function takes it, on the game's thread.

#include "auto_loot.hpp"

#include "../common/auto_loot.hpp"
#include "catalog.hpp"
#include "core/detour.hpp"
#include "core/guarded.hpp"
#include "game.hpp"
#include "marks.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace autoloot {
namespace {

using namespace game;
using xm::memory::Loot;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMostNodes = 4096;     // a longer list is none: a wrong place
constexpr std::uint32_t kMostItems = 64;     // of one node, the same
constexpr std::size_t kMostChained = 64;     // nodes taken together, the same
constexpr std::size_t kMostPerLook = 16;     // taken by auto loot in one frame of the game, the rest at its next look
constexpr auto kToldGathered = std::chrono::seconds(5); // a plant tried and still to gather after that was not gathered
constexpr auto kAnswerWait = std::chrono::seconds(6); // a job the game has not run by then was dropped (a load)

xm::modules::AutoLootPage g_page;
std::function<bool()> g_saveLoaded;          // set once by addPage
std::atomic<bool> g_around{false};           // "Loot around me" pressed: one look, auto loot off too
std::atomic<int> g_taken{0};                 // by auto loot, not told yet
std::atomic<Clock::time_point> g_busyUntil{}; // a job is with the game: no other look until it ends
std::atomic<DWORD> g_pressing{0};            // the thread now gathering: the game's "was it pressed?" answers yes on it
std::atomic<bool> g_pressed{false};          // and was asked

// What was tried and is still there (the inventory full), or not told as gathered yet: not tried again. Written by the
// game's thread, read and cleaned by the worker.
struct Tried {
    std::set<std::uint32_t> nodes;                     // by id
    std::map<std::uintptr_t, Clock::time_point> plants; // by object, when
};
std::mutex g_triedLock;
Tried g_tried; // under g_triedLock

// What a look found on the lists, taken or not: what was tried and is no longer there is forgotten.
struct There {
    std::set<std::uint32_t> nodes;
    std::set<std::uintptr_t> plants;
};

// One thing to take: a node's id, or a plant's object, and how many items it holds.
struct Find {
    const Loot* line = nullptr;
    std::uint32_t node = 0;
    std::uintptr_t plant = 0;
    int items = 1;
};

// Each node of the line's lists that can be taken, by its address.
template <typename Each>
void eachNode(const Loot& line, std::uintptr_t manager, Each each)
{
    for (const std::uint32_t list : line.lists) {
        auto node = readPointer(manager + list);
        for (std::size_t seen = 0; node && *node && seen < kMostNodes; ++seen) {
            const auto ready = readAs<std::uint8_t>(*node + line.readyAt);
            if (ready && (*ready & line.readyBit) != 0)
                each(*node);
            node = readPointer(*node);
        }
    }
}

std::optional<std::uintptr_t> managerOf(const Loot& line)
{
    const auto at = addressOf(*line.manager);
    const auto manager = at ? readPointer(*at) : std::nullopt;
    return manager && *manager ? manager : std::nullopt;
}

// Whether the rules let an item through; one no items line names is of the type of the others.
bool takes(const xm::loot::Rules& rules, const Loot& line, const std::optional<catalog::Known>& known)
{
    xm::loot::Item item{.type = xm::loot::kOtherItems};
    if (known) {
        if (!known->group.empty())
            item.type = known->group;
        item.value = known->value;
        item.weight = known->weight;
        item.quest = std::ranges::contains(line.quest, known->group);
    }
    return rules.takes(item);
}

// The first node of that one's chain.
std::uintptr_t chainStart(const Loot& line, std::uintptr_t node)
{
    for (std::size_t back = 0; line.chain && back < kMostChained; ++back) {
        const auto before = readPointer(node + line.chain->first);
        if (!before || !*before)
            break;
        node = *before;
    }
    return node;
}

// How many items the game takes with that node: its own and its chain's. None when the rules hold one of them back, or
// when they do not read.
std::optional<int> takenWith(const Loot& line, const xm::loot::Rules& rules, std::uintptr_t node)
{
    node = chainStart(line, node);
    int items = 0;
    for (std::size_t seen = 0; node && seen < kMostChained; ++seen) {
        const auto count = readAs<std::uint32_t>(node + line.count);
        if (!count || *count > kMostItems)
            return std::nullopt;
        for (std::uint32_t i = 0; i < *count; ++i) {
            const auto item = readAs<std::uint32_t>(node + line.items + i * line.itemSize);
            if (!item || !takes(rules, line, catalog::known(*item)))
                return std::nullopt;
        }
        items += static_cast<int>(*count);
        node = line.chain ? readPointer(node + line.chain->second).value_or(0) : 0;
    }
    return items > 0 ? std::optional(items) : std::nullopt;
}

// The nodes within reach the rules let through.
void findNodes(const Loot& line, const xm::loot::Rules& rules, const Tried& tried, There& there, std::vector<Find>& found)
{
    const auto manager = managerOf(line);
    if (!manager)
        return;
    const auto own = marks::standing(); // once: a list may hold hundreds
    eachNode(line, *manager, [&](std::uintptr_t node) {
        const auto id = readAs<std::uint32_t>(node + line.id), area = readAs<std::uint32_t>(node + line.area);
        const auto place = readAs<std::array<float, 3>>(node + line.position);
        if (!id || !area || !place)
            return;
        there.nodes.insert(*id);
        const auto metres = !own || tried.nodes.contains(*id) ? std::nullopt : marks::metresFrom(*own, *area, *place);
        if (!metres || *metres > rules.distance)
            return;
        if (const auto items = takenWith(line, rules, node))
            found.push_back({.line = &line, .node = *id, .items = *items});
    });
}

void findPlants(const Loot& line, const xm::loot::Rules& rules, const Tried& tried, There& there, std::vector<Find>& found)
{
    for (const marks::Plant& plant : marks::plantsNear(rules.distance)) {
        there.plants.insert(plant.object);
        if (!tried.plants.contains(plant.object) && takes(rules, line, catalog::known(plant.item)))
            found.push_back({.line = &line, .plant = plant.object});
    }
}

// ---- On the game's thread: its own functions called, a fault in them caught.

using TakeFunction = void (*)(std::uintptr_t manager, std::uint32_t node);
using GatherFunction = void (*)(std::uintptr_t part);

// The game's "was it pressed?", asked by its own code: yes while we gather, on that thread alone.
bool pressed()
{
    if (g_pressing.load(std::memory_order_relaxed) != GetCurrentThreadId())
        return false;
    g_pressed = true;
    return true;
}

void sayFault(const Loot& line)
{
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
        say(std::format("auto loot: the game's function {} failed", line.function));
}

bool nodeThere(const Loot& line, std::uintptr_t manager, std::uint32_t id)
{
    bool there = false;
    eachNode(line, manager, [&](std::uintptr_t node) { there = there || readAs<std::uint32_t>(node + line.id) == id; });
    return there;
}

// A node taken: it was there, and is no longer.
bool takeNode(const Find& find)
{
    const std::uintptr_t code = baseNamed(find.line->function);
    const auto manager = managerOf(*find.line);
    if (!code || !manager || !nodeThere(*find.line, *manager, find.node)) // with its chain already, or by the player
        return false;
    if (!xm::guarded([&] { reinterpret_cast<TakeFunction>(code)(*manager, find.node); }))
        sayFault(*find.line);
    return !nodeThere(*find.line, *manager, find.node);
}

// A plant gathered, still there since the worker saw it: its part starts with the object's own address.
bool gather(const Find& find)
{
    const std::uintptr_t code = baseNamed(find.line->function);
    const auto part = readPointer(find.plant + find.line->part);
    if (!code || !part || !*part || readPointer(*part) != find.plant || !marks::toGather(find.plant))
        return false;
    g_pressed = false;
    g_pressing = GetCurrentThreadId();
    const bool called = xm::guarded([&] { reinterpret_cast<GatherFunction>(code)(*part); });
    g_pressing = 0;
    if (!called)
        sayFault(*find.line);
    return called && g_pressed;
}

int takeAll(const std::vector<Find>& finds)
{
    if (!g_saveLoaded())
        return 0;
    int taken = 0;
    for (const Find& find : finds) {
        const bool done = find.plant ? gather(find) : takeNode(find);
        const std::lock_guard lock(g_triedLock);
        if (find.plant)
            g_tried.plants[find.plant] = Clock::now(); // gathered or not: the object says so a moment later
        else if (!done)
            g_tried.nodes.insert(find.node);
        if (done)
            taken += find.items;
    }
    return taken;
}

// The function asking whether the button was pressed detoured, at the first look for plants; false when it cannot be.
bool canGather(const Loot& line)
{
    static std::optional<bool> hooked; // the worker's
    if (!hooked) {
        const std::uintptr_t code = baseNamed(line.button);
        const std::string failed = code ? xm::detour::answerFor(code, pressed) : "its signature was not found";
        hooked = failed.empty();
        say(failed.empty() ? "auto loot: " + line.button + " detoured" : "auto loot: " + line.button + " not detoured (plants left): " + failed);
    }
    return *hooked;
}

bool fighting(const Loot& line)
{
    return line.combat && valueAt(*line.combat, xm::memory::Kind::Byte).value_or(0) != 0;
}

// What the player's choices let through within reach. What was tried is forgotten once it is no longer there.
std::vector<Find> look(const xm::loot::Rules& rules, bool asked)
{
    Tried tried;
    {
        const std::lock_guard lock(g_triedLock);
        if (asked) { // there may be room again
            g_tried.nodes.clear();
            std::erase_if(g_tried.plants, [now = Clock::now()](const auto& plant) { return now - plant.second > kToldGathered; });
        }
        tried = g_tried;
    }
    There there;
    std::vector<Find> found;
    for (const Loot& line : g_manifest->loots) {
        if (!rules.sources[line.source] || (!asked && !rules.inCombat && fighting(line)))
            continue;
        if (line.manager)
            findNodes(line, rules, tried, there, found);
        else if (canGather(line))
            findPlants(line, rules, tried, there, found);
    }
    {
        const std::lock_guard lock(g_triedLock);
        std::erase_if(g_tried.nodes, [&](std::uint32_t node) { return !there.nodes.contains(node); });
        std::erase_if(g_tried.plants, [&](const auto& plant) { return !there.plants.contains(plant.first); });
    }
    if (!asked && found.size() > kMostPerLook) // asked: no next look
        found.resize(kMostPerLook);
    return found;
}

// Another save's things may bear the same numbers.
void forgetTried()
{
    const std::lock_guard lock(g_triedLock);
    g_tried = {};
}

} // namespace

void addPage(const PwHost* host, std::function<bool()> saveLoaded)
{
    if (g_manifest->loots.empty())
        return;
    g_saveLoaded = std::move(saveLoaded);
    xm::modules::LootOffer offer;
    std::set<std::string> quest;
    for (const Loot& line : g_manifest->loots) {
        offer.line(line.source, false, !line.quest.empty(), line.within);
        offer.combat = offer.combat || line.combat.has_value();
        quest.insert(line.quest.begin(), line.quest.end());
    }
    for (const xm::memory::ItemGroup& group : g_manifest->items) {
        if (!quest.contains(group.group)) // a quest item's type holds nothing back
            offer.addType(group.group);
        offer.value = offer.value || group.value.has_value();
        offer.weight = offer.weight || group.weight.has_value();
    }
    offer.addType(xm::loot::kOtherItems);
    offer.sortTypes();
    g_page.add(host, std::move(offer), [] { g_around = true; });
}

void pass()
{
    if (g_manifest->loots.empty())
        return;
    g_page.tell(g_taken.exchange(0));
    const bool asked = g_around;
    // The menu open: the game may be paused, and each job would let it run a moment.
    if (Clock::now() < g_busyUntil.load() || (!asked && g_host->menuOpen()))
        return;
    const xm::loot::Rules rules = g_page.rules();
    if (!asked && !rules.on)
        return;
    const bool loaded = g_saveLoaded();
    if (!loaded)
        forgetTried();
    if (!loaded || !catalog::isRead() || !tickHooked()) {
        if (g_around.exchange(false))
            xm::modules::sayNoSave();
        return;
    }
    g_around = false;
    std::vector<Find> found = look(rules, asked);
    if (found.empty()) {
        if (asked)
            g_page.answer(0);
        return;
    }
    g_busyUntil = Clock::now() + kAnswerWait;
    onGameThread([found = std::move(found), asked] {
        const int taken = takeAll(found);
        if (asked)
            g_page.answer(taken);
        else
            g_taken += taken;
        g_busyUntil = Clock::time_point{};
    }, asked ? NotTaken::Say : NotTaken::Drop);
}

} // namespace autoloot
