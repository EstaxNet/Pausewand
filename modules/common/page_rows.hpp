// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The pages and rows every kit has, the same in each: the Player and World pages' headings, the shown values, an amount typed, the game's speed, an item grid's
// tiles. Header only.

#include "pictures.hpp"
#include "sections.hpp"

#include "core/i18n.hpp"

#include <pausewand.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xm::modules {

// ---- The two first tabs, with the manifest's sections.

inline PwPage* playerPage(const PwHost* host, const std::string& game, const std::vector<xm::syntax::Section>& sections)
{
    PwPage* page = host->page(host->root, "Player");
    host->decorate(page, "player", xm::later("{}: what the character controlled keeps", game).c_str());
    giveSections(host, page, sections);
    return page;
}

inline PwPage* worldPage(const PwHost* host, const std::vector<xm::syntax::Section>& sections)
{
    PwPage* page = host->page(host->root, "World");
    host->decorate(page, "world", "");
    giveSections(host, page, sections);
    return page;
}

// A row the game refused, said on screen (the log has why).
inline void sayRefused(const PwHost* host, const std::string& label)
{
    host->notify(xm::trf("{}: the game refused it", xm::tr(label.c_str())).c_str());
}

// What a button says once done, for sayOutcome: its label, or nothing when given `again` by itself (ChoiceAction: a
// weather after a load).
inline std::string doneText(const std::string& label, bool again)
{
    return again ? std::string{} : std::string(xm::tr(label.c_str()));
}

// How a row's action went, said on screen: `done` (in the player's language) once it worked, else the game's refusal.
// Nothing with an empty `done`.
inline void sayOutcome(const PwHost* host, const std::string& label, const std::string& done, bool worked)
{
    if (done.empty())
        return;
    if (worked)
        host->notify(done.c_str());
    else
        sayRefused(host, label);
}

// Under a switch that holds a value, when the manifest says nothing.
inline constexpr const char* kHeldLine = "Kept while on, after each load too; the game's own given back when off.";
// Under one the game itself keeps, and under a button, by what it goes through.
inline constexpr const char* kGameKeepsLine = "The game keeps this while it is on.";
inline constexpr const char* kThroughFunction = "Through the game's own function: its interface and saves follow.";
inline constexpr const char* kThroughFunctions = "Done through the game's own functions.";
inline constexpr const char* kThroughConsole = "Through the game's own console command.";
// Kill nearby enemies: how far, in metres, as its description says.
inline constexpr double kKillRange = 40;
inline constexpr const char* kKillNearbyLine = "Every enemy within 40 m dies, through the game's own death.";

// ---- Shown values (show lines): read by the module's worker, shown by the menu's thread. One set per module.

inline constexpr auto kShownEvery = std::chrono::seconds(1); // read again

class ShownValues {
public:
    // A row for each of `shows` (their labels outlive the module), empty until read.
    template <typename Show>
    void add(const PwHost* host, PwPage* page, const std::vector<Show>& shows)
    {
        for (std::size_t i = 0; i < shows.size(); ++i)
            host->info(page, shows[i].label.c_str(), [](void* user, char* buffer, std::size_t size) {
                const Row& row = *static_cast<const Row*>(user);
                const std::lock_guard lock(row.values->lock_);
                const std::vector<std::string>& read = row.values->read_;
                std::snprintf(buffer, size, "%s", row.at < read.size() ? read[row.at].c_str() : "");
            }, &rows_.emplace_back(Row{this, i}));
    }

    // Whether it is time to read them again: once each kShownEvery. The kit's worker only.
    bool due()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_)
            return false;
        next_ = now + kShownEvery;
        return true;
    }

    // Each row's text now, as `textOf` gives its line's ("" when it does not read). Any thread.
    template <typename Show, typename TextOf>
    void read(const std::vector<Show>& shows, TextOf textOf)
    {
        std::vector<std::string> values;
        for (const Show& show : shows)
            values.push_back(textOf(show));
        const std::lock_guard lock(lock_);
        read_ = std::move(values);
    }

private:
    struct Row {
        ShownValues* values;
        std::size_t at;
    };
    std::deque<Row> rows_; // at stable addresses: the host points to them
    std::mutex lock_;
    std::vector<std::string> read_; // under lock_
    std::chrono::steady_clock::time_point next_; // the worker's
};

// Creatures or characters brought by one press on a tile, at most, whatever the quantity: 999 would bring 999.
inline constexpr int kMostSummonedAtOnce = 10;
// Metres between those that come together.
inline constexpr float kSummonSpacing = 1.5f;

// The first of the lines of that one's label: lines of one label make one row (a place each).
template <typename Line>
std::size_t switchOf(const std::vector<Line>& lines, std::size_t i)
{
    for (std::size_t first = 0; first < i; ++first)
        if (lines[first].label == lines[i].label)
            return first;
    return i;
}

// ---- An amount typed: given at each Enter, the one typed kept in the player's files for the next times.

// `label` and `description` outlive the module; `give` is called on the menu's thread, never with 0.
inline void addAmountRow(const PwHost* host, PwPage* page, const char* label, std::string file, std::string_view first,
                         const char* description, std::function<void(int)> give)
{
    struct Row {
        const PwHost* host;
        std::string file;
        std::function<void(int)> give;
        char text[16] = {};
    };
    static std::deque<Row> rows; // at stable addresses: the host points to them
    Row& row = rows.emplace_back(Row{host, std::move(file), std::move(give)});
    std::snprintf(row.text, sizeof(row.text), "%.*s", static_cast<int>(first.size()), first.data());
    char kept[sizeof(row.text)] = {};
    if (const std::size_t size = host->fileRead(row.file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
        std::memcpy(row.text, kept, sizeof(kept));
    host->text(page, label, row.text, sizeof(row.text), [](void* user) {
        const Row& row = *static_cast<const Row*>(user);
        if (const int count = std::atoi(row.text))
            row.give(count);
        row.host->fileWrite(row.file.c_str(), row.text, std::strlen(row.text));
    }, &row);
    host->describe(page, description);
}

inline constexpr const char* kFirstAmount = "1000"; // a gold row's, until another is typed

// ---- The game's speed: the World page's choice, its texts and values, and the pause while the menu is open.

inline constexpr float kSpeedSteps[] = {0.25f, 0.5f, 1, 2, 4};
inline constexpr float kSpeedNormal = 1;
inline constexpr const char* kSpeedLine = "Slows the whole game down or speeds it up. Set again after each load.";

// The world almost stopped; not 0: a game may stop answering the menu then; Unreal's lowest.
inline constexpr float kSpeedPaused = 0.0001f;

inline constexpr const char* kMenuPausesLabel = "Pause while the menu is open";
inline bool g_menuPauses = false; // its switch, the menu's (read through atomic_ref)

inline bool menuPauses(const PwHost* host)
{
    return std::atomic_ref(g_menuPauses).load(std::memory_order_relaxed) && host->menuOpen();
}

// The speed the game is to have now: the player's choice (read through atomic_ref), or kSpeedPaused.
inline float speedWanted(const PwHost* host, float& chosen)
{
    return menuPauses(host) ? kSpeedPaused : std::atomic_ref(chosen).load(std::memory_order_relaxed);
}

// As a speed line's {speed}: never "1e-04", which a game's console may not read.
inline std::string speedValue(float speed)
{
    return speed == kSpeedPaused ? "0.0001" : std::format("{}", speed);
}

// The pause while the menu is open, then the speed.
inline void addSpeedRow(const PwHost* host, PwPage* page, float* chosen, const char* description = kSpeedLine)
{
    host->toggle(page, kMenuPausesLabel, &g_menuPauses);
    host->describe(page, "Open this menu and the game stops, fights too; close it and it goes on.");
    host->factor(page, "Game speed", chosen, kSpeedSteps, static_cast<int>(std::size(kSpeedSteps)));
    host->describe(page, description);
}

// A choice's row: `chosen`, the place of the one chosen among `options`, is the module's and stays; the menu copies the texts.
inline void addChoice(const PwHost* host, PwPage* page, const std::string& label, int* chosen, const std::vector<std::string>& options)
{
    std::vector<const char*> texts;
    for (const std::string& option : options)
        texts.push_back(option.c_str());
    host->choice(page, label.c_str(), chosen, texts.data(), static_cast<int>(texts.size()));
}

// ---- Item grids (Inventory, Add items, Summon).

// What a banner names: "Apple", or "Apple x3" for more than one.
inline std::string counted(const std::string& title, long long count)
{
    return count > 1 ? std::format("{} x{}", title, count) : title;
}

using GridFill = void (*)(PwPage* page, void* user);
using GridRun = void (*)(void* user, const size_t* tiles, size_t count, int quantity);

// A grid's tab: `run` on Enter (`verb`), `remove` on Delete when there is one.
inline PwPage* addGrid(const PwHost* host, const char* title, const char* verb, const char* icon, GridFill fill, GridRun run,
                       GridRun remove = nullptr)
{
    PwPage* page = host->grid(host->root, title, verb, fill, run, nullptr);
    if (remove)
        host->alternate(page, "Remove", remove, nullptr);
    host->decorate(page, icon, "");
    return page;
}

// `act` on each item of the tiles picked, `shown` being what the grid was filled from.
template <typename Item, typename Act>
void eachPicked(const size_t* tiles, size_t count, const std::vector<Item>& shown, Act act)
{
    for (size_t i = 0; i < count; ++i)
        if (tiles[i] < shown.size())
            act(shown[tiles[i]]);
}

// A grid whose items are not read yet: `why` in place of its tiles.
inline void showReading(const PwHost* host, PwPage* page, const char* icon, const char* why)
{
    host->decorate(page, icon, "");
    host->loading(page, why);
}

// The count shown on a tile: "x 3", nothing for none.
inline std::string tileCount(long long count)
{
    return count > 0 ? std::format("x {}", count) : std::string();
}

struct ItemTile { // for showItems, while its item lives
    const std::string& title;
    const std::string& group; // in English: translated here
    std::string count;        // tileCount's
    std::string description;
    const std::string& picture; // its key, "" for none
};

// A grid's heading, then a tile per item (`tileOf(item)`), with its picture once read.
template <typename Items, typename TileOf>
void showItems(const PwHost* host, PwPage* page, pictures::Store& pictures, const char* icon, const std::string& heading, const Items& items,
               TileOf tileOf)
{
    host->decorate(page, icon, heading.c_str());
    for (const auto& item : items) {
        const ItemTile tile = tileOf(item);
        host->tile(page, tile.title.c_str(), xm::tr(tile.group.c_str()), tile.count.c_str(), "", false);
        if (!tile.description.empty())
            host->describe(page, tile.description.c_str());
        pictures.show(host, page, tile.picture);
    }
    pictures.loading(host, page);
}

} // namespace xm::modules
