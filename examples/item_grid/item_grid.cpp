// SPDX-License-Identifier: MIT (examples/LICENSE): copy it into a module of any license.
// Example module: an item grid with two commands, a live value, a decorated page and a setting kept in Pausewand.pak.
// Its "inventory" is a table of its own: it touches no game data. See docs/sdk.md.

#include <pausewand.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

const PwHost* g_host = nullptr;

struct Item {
    const char* title;
    const char* group;
    int carried;
};

Item g_items[] = {
    {"Healing Potion", "Potions", 3}, {"Stamina Potion", "Potions", 0}, {"Longsword", "Weapons", 1},
    {"Hunting Bow", "Weapons", 0},    {"Leather Armor", "Armor", 1},    {"Iron Ore", "Materials", 12},
};
constexpr std::size_t kItems = sizeof(g_items) / sizeof(g_items[0]);

char g_name[32] = "Hero";           // a text the player types, kept in Pausewand.pak
constexpr const char* kSettings = "settings/item_grid.txt";

// The grid's tiles, in the order the commands get their indexes back.
void fillItems(PwPage* page, void*)
{
    for (const Item& item : g_items) {
        char note[16] = "";
        if (item.carried > 0)
            std::snprintf(note, sizeof(note), "x %d", item.carried);
        g_host->tile(page, item.title, item.group, note, nullptr, false);
    }
}

void change(const std::size_t* tiles, std::size_t count, int quantity, int sign)
{
    for (std::size_t i = 0; i < count; ++i)
        if (tiles[i] < kItems) {
            Item& item = g_items[tiles[i]];
            item.carried = item.carried + sign * quantity < 0 ? 0 : item.carried + sign * quantity;
        }
    char text[64];
    std::snprintf(text, sizeof(text), "%s %d item(s) x %d", sign > 0 ? "Added" : "Removed", static_cast<int>(count), quantity);
    g_host->notify(text);
}

void addItems(void*, const std::size_t* tiles, std::size_t count, int quantity) { change(tiles, count, quantity, +1); }
void removeItems(void*, const std::size_t* tiles, std::size_t count, int quantity) { change(tiles, count, quantity, -1); }

// A value shown live: called each time the row is drawn, so it only formats what is already known.
void carriedCount(void*, char* buffer, std::size_t size)
{
    int total = 0;
    for (const Item& item : g_items)
        total += item.carried;
    std::snprintf(buffer, size, "%d", total);
}

void saveName(void*)
{
    g_host->fileWrite(kSettings, g_name, std::strlen(g_name));
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR)
        return false;
    g_host = host;

    // The setting kept from the last session, if any.
    char saved[sizeof(g_name)] = {};
    const std::size_t size = host->fileRead(kSettings, saved, sizeof(saved) - 1);
    if (size != static_cast<std::size_t>(-1) && size < sizeof(saved))
        std::memcpy(g_name, saved, size + 1);

    PwPage* page = host->page(host->root, "Item grid example");
    host->decorate(page, "inventory", "A grid, a live value, a kept setting");
    host->info(page, "Items carried", carriedCount, nullptr);
    host->text(page, "Hero name", g_name, sizeof(g_name), saveName, nullptr);
    host->describe(page, "Kept in Pausewand.pak for the next session.");
    PwPage* grid = host->grid(page, "Items", "Add", fillItems, addItems, nullptr);
    host->alternate(grid, "Remove", removeItems, nullptr);
    return true;
}
