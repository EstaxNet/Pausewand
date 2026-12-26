// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for Chrome Engine games: the Player, World, Summon and Overlay pages from a manifest of a few
// signatures and lists, the rest asked of the engine by its functions' names (chrome/engine, chrome/manifest). The
// counterpart of the other engines' modules.

#include "chrome/engine.hpp"
#include "chrome/manifest.hpp"
#include "core/i18n.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/found_bases.hpp"
#include "../common/held_place.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/module.hpp"
#include "../common/overlay.hpp"
#include "../common/page_rows.hpp"
#include "../common/positions.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using xm::modules::describedOr;
using xm::modules::g_host;
using xm::modules::g_work;
using xm::modules::later;
using xm::modules::say;
using xm::modules::sayChanged;
const xm::chrome::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

xm::modules::FoundBases g_bases; // looked for in the game's library once it is loaded, by the worker

std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place)
{
    return g_bases.addressOf(place);
}

// ---- Held values (hold lines).

struct HeldState {
    bool on = false;                             // the menu's switch (read through atomic_ref)
    xm::modules::HeldValue<std::uint32_t> value; // the worker's
};
std::unique_ptr<HeldState[]> g_held;

void applyHolds()
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i)
        xm::modules::holdAt(g_manifest->holds[i], g_held[i].value, std::atomic_ref(g_held[i].on).load(), addressOf);
}

void addHolds(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i)
        if (const xm::memory::Hold& line = g_manifest->holds[i]; line.world == world) {
            host->toggle(page, line.label.c_str(), &g_held[i].on);
            host->describe(page, describedOr(line.label, xm::modules::kHeldLine));
        }
}

// ---- Saved positions (common/positions): the character's place, by level; the worker's.

std::optional<xm::modules::positions::Place> characterPlace()
{
    xm::chrome::Here here;
    std::string why;
    if (!xm::chrome::readHere(here, why))
        return std::nullopt;
    return xm::modules::positions::Place{here.level, here.at[0], here.at[1], here.at[2]};
}

bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    return xm::chrome::teleport({static_cast<float>(place.x), static_cast<float>(place.y), static_cast<float>(place.z)}, why);
}

// ---- Summon (summon lines): their tiles, each character asked of the game in front of the view.

void fillSummons(PwPage* page, void*)
{
    g_host->decorate(page, "summon", "");
    for (const xm::chrome::Summon& line : g_manifest->summons) {
        g_host->tile(page, xm::tr(line.label.c_str()), xm::tr(line.group.c_str()), "", "", false);
        g_host->describe(page, xm::tr(describedOr("Summon a character", "Comes a few metres in front of you.")));
    }
}

void summonTiles(void*, const size_t* tiles, size_t count, int quantity)
{
    const int n = std::clamp(quantity, 1, xm::modules::kMostSummonedAtOnce);
    xm::modules::eachPicked(tiles, count, g_manifest->summons, [n](const xm::chrome::Summon& line) {
        later([&line, n] {
            std::string why;
            const bool came = xm::chrome::summon(line.character, n, xm::modules::kSummonSpacing, why);
            if (!came)
                say("summon " + line.character + ": " + why);
            xm::modules::sayOutcome(g_host, "Summon", xm::trf("Summoned: {}", xm::modules::counted(xm::tr(line.label.c_str()), n)), came);
        });
    });
}

// ---- The Overlay page: the mark lines' characters, through the game's view.

// A place or a direction of the game's (y up) as the overlay's (z up): the two swapped, which leaves the page's axes
// left-handed (overlayView says so).
void toPage(const xm::chrome::Vec3& game, double* page)
{
    page[0] = game[0];
    page[1] = game[2];
    page[2] = game[1];
}

std::optional<overlay::View> overlayView(std::string& error)
{
    xm::chrome::Camera camera; // read at a tick of the game: paced by it
    if (!xm::chrome::readCamera(camera, error))
        return std::nullopt;
    overlay::View view{};
    toPage(camera.place, view.place);
    toPage(camera.ahead, view.ahead);
    toPage(camera.up, view.up);
    view.fov = camera.fov * std::numbers::pi / 180;
    view.leftHanded = true;
    return view;
}

// A character's name: its summon tile's, "" for one no tile offers.
std::string titleOf(std::string_view presets)
{
    const std::string_view name = xm::chrome::characterName(presets);
    const auto tile = std::ranges::find_if(g_manifest->summons, [&](const xm::chrome::Summon& line) {
        return !name.empty() && std::string_view(line.character).substr(0, line.character.find(';')) == name;
    });
    return tile == g_manifest->summons.end() ? "" : xm::tr(tile->label.c_str());
}

bool overlayPoints(std::size_t line, double range, int, std::vector<overlay::Point>& points, std::string& error)
{
    constexpr double kAboveFeet = 0.9; // metres: a mark at a character's middle, an object's place being on the ground
    const xm::chrome::MarkLine& mark = g_manifest->marks[line];
    std::vector<xm::chrome::Found> around;
    if (!xm::chrome::readAround(mark, static_cast<float>(range), around, error))
        return false;
    for (const xm::chrome::Found& found : around) {
        overlay::Point point;
        double at[3];
        toPage(found.at, at);
        point.x = at[0], point.y = at[1], point.z = at[2] + kAboveFeet;
        point.id = std::format("{:x}", found.id);
        point.title = titleOf(found.presets);
        point.line = line;
        point.hostile = mark.hostile;
        point.treasure = mark.treasure;
        point.bar = mark.hostile ? found.health : -1;
        points.push_back(std::move(point));
    }
    return true;
}

// ---- Which world the character is in: another number after each load, 0 in none (a load, the title screen). Asked of the
// game at most once a second: the overlay's threads ask before each read.

std::uint64_t worldNow()
{
    constexpr auto kReadyKept = std::chrono::seconds(1);
    static std::mutex lock; // guards all three
    static std::chrono::steady_clock::time_point asked;
    static std::uint64_t worlds = 0;
    static bool ready = false;
    const std::lock_guard guard(lock);
    if (const auto now = std::chrono::steady_clock::now(); now - asked > kReadyKept) {
        if (!std::exchange(ready, xm::chrome::ready()) && ready)
            ++worlds;
        asked = std::chrono::steady_clock::now(); // the answer may have been waited for: a load
    }
    return ready ? worlds + xm::chrome::stalls() : 0; // a load that held the game's thread between two looks
}

void startOverlay(const PwHost* host)
{
    if (g_manifest->marks.empty())
        return;
    overlay::Source source;
    for (const xm::chrome::MarkLine& mark : g_manifest->marks)
        source.marks.push_back(overlay::markOfLine(mark.label, mark.icon));
    source.view = overlayView;
    source.points = overlayPoints;
    source.ready = [] { return worldNow() != 0; };
    source.threat = std::ranges::any_of(g_manifest->marks, &xm::chrome::MarkLine::hostile);
    overlay::start(host, std::move(source));
}

// ---- Buttons (button lines): the time of day, the weather.

void press(const xm::chrome::Button& line, bool again)
{
    later([&line, again] {
        std::string why;
        const bool done = line.hour ? xm::chrome::setHour(*line.hour, why) : xm::chrome::setWeather(line.weather, why);
        if (!done)
            say(line.label + ": " + why);
        xm::modules::sayOutcome(g_host, line.label, xm::modules::doneText(line.label, again), done);
    });
}

void addButtons(const PwHost* host, PwPage* page, bool world)
{
    static std::vector<xm::chrome::Button> lines[2]; // this page's, apart: the page's own (never changed once built)
    auto& here = lines[world ? 1 : 0];
    std::ranges::copy_if(g_manifest->buttons, std::back_inserter(here), [world](const xm::chrome::Button& line) { return line.world == world; });
    xm::modules::addActions(host, page, here, worldNow, [](const std::string& label) { return describedOr(label, xm::modules::kThroughFunction); },
                            [](const xm::chrome::Button& line, bool again) { press(line, again); });
}

// ---- The worker.

// The engine's libraries awaited (the game loads its own a moment after it starts), then what the manifest names in them.
void findGame()
{
    constexpr auto kLook = std::chrono::milliseconds(500);
    std::optional<std::string> failed;
    while (!(failed = xm::chrome::install()))
        std::this_thread::sleep_for(kLook);
    say("engine: " + (failed->empty() ? "asked by its functions' names" : *failed));
    if (!g_bases.look(xm::chrome::findInGame))
        g_bases.sayMissing();
    xm::chrome::GameParts parts;
    parts.teleport = g_bases.named(g_manifest->teleport);
    parts.summoner = g_bases.named(g_manifest->summoner);
    if (const auto& clock = g_manifest->clock) {
        parts.setHour = g_bases.named(clock->setHour);
        parts.clock = [] { return addressOf(g_manifest->clock->place).value_or(0); };
        parts.clockDay = clock->day, parts.clockChangedDay = clock->changedDay;
    }
    if (g_manifest->position)
        parts.player = [] { return addressOf(*g_manifest->position).value_or(0); };
    xm::chrome::setGameParts(std::move(parts));
}

void work()
{
    constexpr auto kPass = std::chrono::milliseconds(200); // the switches looked at, the values held written again
    findGame();
    for (;;) {
        g_work.runNext(kPass);
        applyHolds();
    }
}

void addPages(const PwHost* host)
{
    const xm::chrome::Manifest& manifest = *g_manifest;
    g_held = std::make_unique<HeldState[]>(manifest.holds.size());
    PwPage* player = xm::modules::playerPage(host, manifest.game, manifest.sections);
    addHolds(host, player, false);
    addButtons(host, player, false);
    if (!manifest.summons.empty())
        xm::modules::addGrid(host, "Summon", "Summon", "summon", fillSummons, summonTiles);
    if (manifest.teleport.empty() && std::ranges::none_of(manifest.holds, &xm::memory::Hold::world) &&
        std::ranges::none_of(manifest.buttons, &xm::chrome::Button::world))
        return;
    PwPage* world = xm::modules::worldPage(host, manifest.sections);
    if (!manifest.teleport.empty())
        xm::modules::positions::add(*host, world, xm::modules::gameFile("teleport", manifest.exe), {characterPlace, moveCharacter, later});
    addButtons(host, world, true);
    addHolds(host, world, true);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    g_manifest = xm::modules::startModule(host, "Chrome Engine ", xm::chrome::parseManifest, xm::modules::engineIs("engine chrome"));
    if (!g_manifest)
        return false;
    xm::modules::sayIfUpdated(host, xm::modules::executablePath(), g_manifest->build);
    g_bases.of(g_manifest->bases); // before the rows that read them and the worker that finds them
    addPages(host);
    startOverlay(host);
    std::thread(work).detach();
    return true;
}
