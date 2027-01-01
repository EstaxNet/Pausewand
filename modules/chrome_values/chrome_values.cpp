// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for Chrome Engine games: the Player, World, Summon and Overlay pages from a manifest of a few
// signatures and lists, the rest asked of the engine by its functions' names (chrome/engine, chrome/manifest). The
// counterpart of the other engines' modules.

#include "chrome/city_map.hpp"
#include "chrome/engine.hpp"
#include "chrome/manifest.hpp"
#include "core/game_window.hpp"
#include "core/i18n.hpp"
#include "core/lower_case.hpp"
#include "core/own_memory.hpp"
#include "cry/pak.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif

#include "../common/auto_loot.hpp"
#include "../common/action_choice.hpp"
#include "../common/code_patches.hpp"
#include "../common/found_bases.hpp"
#include "../common/fov.hpp"
#include "../common/free_camera.hpp"
#include "../common/grid_refresh.hpp"
#include "../common/held_place.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/map_page.hpp"
#include "../common/module.hpp"
#include "../common/multiplied_value.hpp"
#include "../common/overlay.hpp"
#include "../common/page_rows.hpp"
#include "../common/positions.hpp"
#include "../common/title_state.hpp"
#include "../common/view_row.hpp"
#include "world_map.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using xm::modules::describedOr;
using xm::modules::g_host;
using xm::modules::g_work;
using xm::modules::labelOn;
using xm::modules::later;
using xm::modules::say;
using xm::modules::sayChanged;
using xm::modules::switchOf;
const xm::chrome::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

xm::modules::FoundBases g_bases; // looked for in the game's library once it is loaded, by the worker

std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place)
{
    return g_bases.addressOf(place, xm::chrome::readPointer);
}

// What lies there now; none while nothing does.
template <typename T>
std::optional<T> valueAt(const xm::memory::Place& place)
{
    const auto at = addressOf(place);
    return at ? xm::own_memory::readAs<T>(*at) : std::nullopt;
}

// Where a place lies, asked each time, for the engine's thread: 0 while nothing is there. The place lives as long as the manifest.
auto whereIs(const xm::memory::Place& place)
{
    return [&place]() -> std::uintptr_t { return addressOf(place).value_or(0); };
}

// What was asked of the game told to the player under its row's name, `text` when done; in the log why when not.
void tell(bool done, const std::string& row, const std::string& text, const std::string& asked, const std::string& why)
{
    if (!done)
        say(asked + ": " + why);
    xm::modules::sayOutcome(g_host, row, text, done);
}

// ---- Held values (hold lines).

struct HeldState {
    bool on = false;                             // the menu's switch (read through atomic_ref)
    xm::modules::HeldValue<std::uint32_t> value; // the worker's
};
std::unique_ptr<HeldState[]> g_held;

xm::modules::AutoLootPage g_autoLoot; // the hold lines with loot= or type=: the game's own auto loot

// What one of the game's auto loot settings is held at, by the player's choices.
std::uint32_t lootValue(const xm::memory::Hold& line, const xm::loot::Rules& rules)
{
    if (line.loot == xm::memory::Hold::kLootDistance)
        return std::bit_cast<std::uint32_t>(rules.distance);
    if (const auto source = xm::loot::sourceNamed(line.loot))
        return rules.sources[*source];
    return line.type.empty() || !rules.refused.contains(line.type);
}

void applyHolds()
{
    const xm::loot::Rules rules = g_autoLoot.rules();
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i) {
        const xm::memory::Hold& line = g_manifest->holds[i];
        if (!line.autoLoot()) {
            xm::modules::holdAt(line, g_held[i].value, labelOn(g_manifest->holds, g_held.get(), i), addressOf);
            continue;
        }
        xm::memory::Hold chosen = line;
        chosen.value = lootValue(line, rules);
        xm::modules::holdAt(chosen, g_held[i].value, rules.on, addressOf);
    }
}

// The Auto loot page, when a hold line is one of its settings.
void addAutoLoot(const PwHost* host)
{
    xm::modules::LootOffer offer;
    bool any = false;
    for (const xm::memory::Hold& line : g_manifest->holds) {
        any = any || line.autoLoot();
        if (line.loot == xm::memory::Hold::kLootDistance)
            offer.distance = std::bit_cast<float>(line.value);
        else if (const auto source = xm::loot::sourceNamed(line.loot))
            offer.sources[*source] = true;
        else if (!line.type.empty())
            offer.types.push_back(line.type);
    }
    std::ranges::sort(offer.types);
    if (any)
        g_autoLoot.add(host, std::move(offer), {});
}

// ---- Code patches (patch lines).

std::unique_ptr<xm::modules::PatchState[]> g_patches;

void applyPatches()
{
    for (std::size_t i = 0; i < g_manifest->patches.size(); ++i)
        xm::modules::applyPatch(g_manifest->patches[i], g_patches[i], labelOn(g_manifest->patches, g_patches.get(), i), addressOf);
}

// The switches of both, on the Player page or (`world`) the World page; their states made before.
void addSwitches(const PwHost* host, PwPage* page, bool world)
{
    const auto here = [&](const auto& line) { return line.world == world ? page : nullptr; };
    const auto held = [&](const xm::memory::Hold& line) { return line.autoLoot() ? nullptr : here(line); };
    xm::modules::addLabelSwitches(host, held, g_manifest->holds, g_held.get());
    const auto patched = [&](const xm::memory::CodePatch& line) { return line.pausewand ? nullptr : here(line); };
    xm::modules::addLabelSwitches(host, patched, g_manifest->patches, g_patches.get());
}

// The patches of the menu's own page (`patch pausewand`).
void addMenuSwitches(const PwHost* host)
{
    const auto menu = [&](const xm::memory::CodePatch& line) { return line.pausewand ? xm::modules::menuPage(host) : nullptr; };
    xm::modules::addLabelSwitches(host, menu, g_manifest->patches, g_patches.get());
}

// ---- The view (hold pausewand lines): the game's own third person, asked for as its code would.

std::vector<xm::modules::HeldValue<std::uint32_t>> g_viewHeld; // the worker's, one a value

// Whether the third person was asked of the game; none without a character.
std::optional<bool> outsideAsked()
{
    const auto player = addressOf(*g_manifest->position);
    const auto asked = player ? xm::own_memory::readAs<std::uint8_t>(*player + g_manifest->view->asked) : std::nullopt;
    return asked ? std::optional(*asked != 0) : std::nullopt;
}

void applyView()
{
    if (!g_manifest->view)
        return;
    const xm::chrome::ViewRow& line = *g_manifest->view;
    const bool wanted = xm::modules::otherViewWanted();
    const std::uintptr_t function = g_bases.named(line.function);
    // Never chosen, a third person there is another mod's: left alone. Without the function, no way back from it.
    if (!function || (!wanted && std::ranges::none_of(g_viewHeld, &xm::modules::HeldValue<std::uint32_t>::given)))
        return;
    const auto hold = [&](bool on) {
        for (std::size_t i = 0; i < line.values.size(); ++i)
            xm::modules::holdAt(line.values[i], g_viewHeld[i], on, addressOf);
    };
    const auto asked = outsideAsked();
    if (wanted || asked.value_or(false))
        hold(true); // before: read as the view changes, either way
    std::string why;
    if (asked && *asked != wanted && xm::chrome::ready()) // while the game stands still, a call would hold up the worker
        xm::chrome::askView(function, wanted, why);
    static std::string last; // the worker's
    sayChanged(last, why.empty() ? "" : line.label + ": " + why);
    if (!wanted && outsideAsked() == false)
        hold(false); // after, a character there: without them the game changes its view no more, back neither
}

// ---- Factors (choice lines): the float there kept at the game's own times the factor chosen.

struct ChoiceState {
    xm::modules::FactorChoice row;
    xm::modules::MultipliedValue value; // the worker's, as what follows (rows=)
    std::uintptr_t list = 0;            // where the list lay when its rows were found
    std::vector<std::pair<std::uintptr_t, xm::modules::MultipliedValue>> fields; // of each row kept
};
std::unique_ptr<ChoiceState[]> g_choices;

// The float there kept at the game's own times the factor; `at` none: not there now.
void multiply(xm::modules::MultipliedValue& value, std::optional<std::uintptr_t> at, float factor, bool bonus)
{
    value.pass(
        factor, bonus, [&] { return at ? xm::own_memory::readAs<std::uint32_t>(*at) : std::nullopt; },
        [&](std::uint32_t bits) { return at && xm::own_memory::writeBytes(*at, &bits, sizeof(bits)); });
}

// A rows= line's fields: those above 0 only (below it, a row's time is no time).
void applyRows(const xm::memory::Multiplier& line, ChoiceState& state, float factor)
{
    const auto place = addressOf(line.place);
    const auto list = place ? xm::chrome::readPointer(*place) : std::nullopt;
    if (!list)
        return;
    if (*list != state.list) { // found once, whole only when a character is there: while it fills, its rows move, those written too
        if (factor == xm::modules::kOwnFactor || !xm::chrome::ready())
            return;
        state.fields.clear();
        for (const std::uintptr_t row : xm::chrome::rowsNamed(*place, line.rows->size, line.rows->names))
            for (const xm::memory::TableField& field : line.fields)
                if (xm::own_memory::readAs<float>(row + field.at).value_or(0) > 0)
                    state.fields.emplace_back(row + field.at, xm::modules::MultipliedValue{});
        state.list = *list;
        if (state.fields.empty())
            say("choice " + line.label + ": no row of the game's list has one of its names");
    }
    for (auto& [at, value] : state.fields)
        multiply(value, at, factor, false);
}

void applyChoices()
{
    for (std::size_t i = 0; i < g_manifest->choices.size(); ++i) {
        const xm::memory::Multiplier& line = g_manifest->choices[i];
        const float factor = g_choices[switchOf(g_manifest->choices, i)].row.factor();
        if (line.rows)
            applyRows(line, g_choices[i], factor);
        else
            multiply(g_choices[i].value, addressOf(line.place), factor, line.bonus);
    }
}

void addChoices(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->choices.size(); ++i)
        if (const xm::memory::Multiplier& line = g_manifest->choices[i]; line.world == world && switchOf(g_manifest->choices, i) == i) {
            g_choices[i].row.add(host, page, line.label, line.factors);
            host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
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

xm::modules::pictures::Store g_pictures; // the summons' and the items'

void fillSummons(PwPage* page, void*)
{
    g_host->decorate(page, "summon", "");
    for (const xm::chrome::Summon& line : g_manifest->summons) {
        g_host->tile(page, xm::tr(line.label.c_str()), xm::tr(line.group.c_str()), "", "", false);
        g_pictures.show(g_host, page, line.picture);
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
            tell(came, "Summon", xm::trf("Summoned: {}", xm::modules::counted(xm::tr(line.label.c_str()), n)), "summon " + line.character, why);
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

// Where a mark is drawn, on the page's axes: at a character's middle, an object's place being on the ground.
std::array<double, 3> overFeet(const xm::chrome::Vec3& game)
{
    constexpr double kAboveFeet = 0.9; // metres
    std::array<double, 3> at{};
    toPage(game, at.data());
    at[2] += kAboveFeet;
    return at;
}

bool g_freeCamera = false; // the menu's switch (read through atomic_ref)
std::atomic<bool> g_gameStopped{false}; // the level's time stands still (most of the game's menus), as the last view read said

std::optional<overlay::View> overlayView(std::string& error)
{
    xm::chrome::Camera camera; // read at a tick of the game: paced by it
    if (!xm::chrome::readCamera(camera, error))
        return std::nullopt;
    g_gameStopped = camera.stopped;
    overlay::View view{};
    toPage(camera.place, view.place);
    toPage(camera.ahead, view.ahead);
    toPage(camera.up, view.up);
    view.fov = camera.fov * std::numbers::pi / 180;
    view.leftHanded = true;
    if (xm::modules::otherViewWanted() && !std::atomic_ref(g_freeCamera).load())
        view.here = overFeet(camera.player); // distances, the radar: the character's, not the view's behind them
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

// The marker set on the game's map; none without one.
std::optional<xm::chrome::Vec3> mapMarker()
{
    const auto at = addressOf(g_manifest->mapMarker->at);
    const auto shown = at ? xm::own_memory::readAs<std::uint8_t>(*at + g_manifest->mapMarker->shown) : std::nullopt;
    return shown.value_or(0) != 0 ? xm::own_memory::readAs<xm::chrome::Vec3>(*at) : std::nullopt;
}

bool overlayPoints(std::size_t line, double range, int, std::vector<overlay::Point>& points, std::string& error)
{
    if (line == g_manifest->marks.size()) { // the map's marker
        if (const auto marker = mapMarker()) {
            const auto [x, y, z] = overFeet(*marker);
            points.push_back(overlay::mapMarkerPoint(x, y, z, line));
        }
        return true;
    }
    const xm::chrome::MarkLine& mark = g_manifest->marks[line];
    constexpr double kAtHand = 10; // metres: a thing is taken from nearer; the engine drops those lying some 50 m away
    std::vector<xm::chrome::Found> around;
    if (!xm::chrome::readAround(mark, static_cast<float>(range), around, error))
        return false;
    for (const xm::chrome::Found& found : around) {
        const auto [x, y, z] = overFeet(found.at);
        overlay::Point point{x, y, z};
        point.id = std::format("{:x}", found.id);
        point.placeAt = found.placeAt;
        point.title = titleOf(found.presets);
        point.line = line;
        point.hostile = mark.hostile;
        point.treasure = mark.treasure;
        point.bar = mark.hostile ? found.health : -1;
        if (!mark.health) // a character can be killed from afar
            point.countedWithin = kAtHand;
        points.push_back(std::move(point));
    }
    return true;
}

// Whether the game says that one of its menus is open or a cutscene plays (overlayhide lines): plain memory reads.
bool gameHides()
{
    return std::ranges::any_of(g_manifest->overlayHides, [](const xm::chrome::Manifest::OverlayHide& line) {
        return (line.byte ? valueAt<std::uint8_t>(line.place).value_or(0) : valueAt<std::uint32_t>(line.place).value_or(0)) != 0;
    });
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

// To the known place nearest to the map's marker, which keeps the character's height, not the ground's.
void goToMarker(void*)
{
    later([] {
        const auto marker = mapMarker();
        if (!marker) {
            g_host->notify(xm::tr(xm::modules::positions::kNoMarker));
            return;
        }
        std::string name;
        if (const auto place = worldmap::nearestPlace((*marker)[0], (*marker)[2], name))
            xm::modules::positions::teleport(*place, name);
        else
            g_host->notify(xm::tr(mappage::kMapNotRead));
    });
}

void startOverlay(const PwHost* host)
{
    if (g_manifest->marks.empty())
        return;
    overlay::Source source;
    for (const xm::chrome::MarkLine& mark : g_manifest->marks)
        source.marks.push_back(overlay::markOfLine(mark));
    if (g_manifest->mapMarker)
        source.marks.push_back({overlay::kMapMarker, "pin", false, overlay::kMapMarkerLine});
    source.view = overlayView;
    source.points = overlayPoints;
    source.placeNow = [](std::uintptr_t placeAt) {
        return xm::chrome::placeKept(placeAt).transform(overFeet);
    };
    source.ready = [] { return worldNow() != 0; };
    source.hidesNow = [] { return g_gameStopped.load() || gameHides(); };
    source.threat = std::ranges::any_of(g_manifest->marks, &xm::chrome::MarkLine::hostile);
    source.minimap = g_manifest->worldMap.has_value();
    overlay::start(host, std::move(source));
}

// ---- The view (the Pausewand page's Field of view, the World page's Free camera), driven from its own thread about 60
// times a second.

namespace freecam = xm::modules::freecam;

// The player's keys, from the game's own list; each one's code on the line where the list has none.
freecam::Keys cameraKeys()
{
    const xm::chrome::FreeCamera& line = *g_manifest->freeCamera;
    struct List {
        std::uintptr_t items;
        std::uint32_t size;
    };
    const auto list = valueAt<List>(line.list);
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(static_cast<HWND>(g_host->window()), nullptr));
    freecam::Keys keys;
    std::vector<int>* const each[] = {&keys.forward, &keys.back, &keys.left, &keys.right, &keys.up, &keys.down, &keys.fast};
    static_assert(std::size(each) == std::size(xm::chrome::kCameraKeys));
    for (std::size_t i = 0; i < std::size(each); ++i) {
        const xm::chrome::FreeCamera::Key& key = line.keys[i];
        if (!key.scan)
            continue; // not on the line (fast): the free camera's own key
        const auto own = list && key.at < list->size ? xm::own_memory::readAs<std::uint32_t>((list->items & xm::chrome::kAddressBits) + key.at * sizeof(std::uint32_t))
                                                     : std::nullopt;
        constexpr unsigned kExtended = 0x80, kExtendedPrefix = 0xE000; // a second key of the same code, as Windows says it
        const unsigned scan = own && *own ? *own : key.scan;
        const unsigned code = scan & kExtended ? kExtendedPrefix | (scan & ~kExtended) : scan;
        if (const UINT held = MapVirtualKeyExW(code, MAPVK_VSC_TO_VK_EX, layout))
            each[i]->push_back(static_cast<int>(held));
    }
    return keys;
}

// The camera's axes (freecam: z up, right-handed) and the game's (y up, right-handed): x turned round, y and z swapped.
template <typename V>
xm::chrome::Vec3 swapped(const V& v)
{
    return {-v[0], v[2], v[1]};
}

struct FreeView {
    float x = 0, y = 0, z = 0, yaw = 0, pitch = 0; // degrees
};

FreeView viewOf(const xm::chrome::Camera& camera)
{
    const xm::chrome::Vec3 place = swapped(camera.place), ahead = swapped(camera.ahead);
    return {place[0], place[1], place[2], std::atan2(-ahead[0], ahead[1]) / freecam::kRadiansPerDegree,
            std::asin(std::clamp(ahead[2], -1.0f, 1.0f)) / freecam::kRadiansPerDegree};
}

void driveView()
{
    freecam::Frames frames;
    freecam::Keys keys;
    FreeView view;
    std::uint64_t world = 0; // the one the camera flies in; 0: off
    for (;;) {
        const float seconds = frames.next();
        long dx = 0, dy = 0;
        g_host->pointerMotion(&dx, &dy); // taken even when unused: no jump when the menu closes
        const bool wanted = std::atomic_ref(g_freeCamera).load();
        if (world && (!wanted || worldNow() != world)) {
            world = 0;
            freecam::giveInputBack(*g_host);
            if (wanted) { // a load, a death
                std::atomic_ref(g_freeCamera).store(false);
                g_host->notify(xm::tr(freecam::kTakenBack));
            }
        } else if (wanted && !world) { // not at the title screen: a switch saved on waits for the character
            const std::uint64_t now = worldNow();
            xm::chrome::Camera camera;
            std::string why;
            if (now && xm::chrome::readCamera(camera, why)) {
                world = now;
                view = viewOf(camera);
                keys = cameraKeys();
                freecam::takeInput(*g_host);
            }
        }
        const auto window = static_cast<HWND>(g_host->window());
        if (world && !g_host->menuOpen() && xm::gameInFront(window))
            freecam::moveView(view, freecam::heldMotion(window, keys), dx, dy, seconds);
        const freecam::Axes axes = freecam::axesOf(view.yaw, view.pitch);
        xm::chrome::changeView({static_cast<float>(xm::modules::fov::degreesOf(xm::modules::fov::chosen())), world != 0,
                                swapped(std::array{view.x, view.y, view.z}), swapped(axes.ahead), swapped(axes.right), swapped(axes.up)});
    }
}

// ---- Buttons (button lines): the time of day, the weather, the game's own functions.

// A base's function; 0, with `why`, when it was not found.
std::uintptr_t functionNamed(const std::string& base, std::string& why)
{
    const std::uintptr_t function = g_bases.named(base);
    if (!function)
        why = base + " not found";
    return function;
}

// What the button asks of the game; false, with `why`, when it did not.
bool act(const xm::chrome::Button& line, std::string& why)
{
    if (line.call && gameHides()) { // the call may open one more, over it
        why = "one of the game's menus is open, or a cutscene plays";
        return false;
    }
    if (line.each) {
        const std::uintptr_t function = functionNamed(line.each->function, why);
        return function && xm::chrome::callOnAll(function, whereIs(line.place), *line.each, why);
    }
    if (line.forget)
        return xm::chrome::forgetBought(*line.forget, whereIs(line.place), why);
    if (line.order) {
        const std::uintptr_t function = functionNamed(line.order->function, why);
        const std::uintptr_t ask = line.order->ask.empty() ? 0 : functionNamed(line.order->ask, why);
        const bool found = function && (ask || line.order->ask.empty());
        return found && xm::chrome::callWith(function, ask, whereIs(line.place), line.order->with, why);
    }
    if (line.call)
        return xm::chrome::callOf(whereIs(line.place), line.call, why);
    return line.hour ? xm::chrome::setHour(*line.hour, why) : xm::chrome::setWeather(line.weather, why);
}

void press(const xm::chrome::Button& line, bool again)
{
    later([&line, again] {
        std::string why;
        const bool done = act(line, why);
        tell(done, line.label, xm::modules::doneText(line.label, again), line.label, why);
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

// ---- The Add items page (catalog, group, exclude and give lines), the Inventory's (carried) and the amounts typed
// (amount lines).

struct CatalogItem {
    std::string id, title, group, detail;
    std::string picture;
    int count = 0; // of a carried one
};

std::mutex g_itemsLock;

// A page of items: what the worker read of the game, and what its grid was filled from.
struct ItemsPage {
    std::vector<CatalogItem> items;   // under g_itemsLock, by group then name; the worker's to fill
    bool read = false;                // under g_itemsLock; written by the worker alone
    xm::modules::GridRefresh refresh; // the page is open: a reading asked, then again while the game refuses
    std::vector<CatalogItem> shown;   // what the grid's tiles were filled from (render thread)

    void fill(std::vector<CatalogItem> now)
    {
        const std::lock_guard lock(g_itemsLock);
        items = std::move(now);
        read = true;
    }
};
ItemsPage g_catalog; // Add items: read once
ItemsPage g_carried; // Inventory

// The group line that takes an item, null for one no line takes.
const xm::chrome::Group* groupOf(const xm::chrome::Item& item)
{
    const auto group = std::ranges::find_if(g_manifest->groups, [&](const xm::chrome::Group& line) { return line.takes(item.type, item.id); });
    return group != g_manifest->groups.end() ? &*group : nullptr;
}

// The pictures kept in larger textures, by name; none without the catalog's atlas=, or when it does not read (said).
std::unordered_map<std::string, xm::chrome::Cut> atlasCuts(const xm::chrome::Catalog& line)
{
    if (line.atlas.empty())
        return {};
    xm::cry::Pak pak;
    std::string error;
    const auto file = pak.open(xm::modules::besideExecutable(line.atlasPak), error) ? pak.read(line.atlas) : std::nullopt;
    if (!file)
        say("pictures: " + line.atlas + " not read " + error);
    return file ? xm::chrome::readAtlas(*file) : std::unordered_map<std::string, xm::chrome::Cut>{};
}

// What takes a picture read: empty, with the error, when it could not be.
using TakePicture = std::function<void(const std::string& icon, std::vector<std::uint8_t> rgba, int width, int height, std::string& error)>;

// Pictures by their names among the catalog's, made small. On a thread of the caller's: the game's resource pack is only
// read, and an exception, said, stops there (it would close the game).
void readPictures(const std::vector<std::string>& icons, const TakePicture& take)
try {
    constexpr int kPictureSize = 128; // pixels each way: a thousand of them held
    const auto give = [&](const std::string& icon, std::vector<std::uint8_t> rgba, int width, int height, std::string& error) {
        xm::modules::pictures::shrink(rgba, width, height, kPictureSize);
        take(icon, std::move(rgba), width, height, error);
    };
    const xm::chrome::Catalog& line = *g_manifest->catalog;
    xm::chrome::ResourcePack pack;
    std::string error;
    if (!pack.open(xm::modules::besideExecutable(line.pack), error))
        say("pictures: " + error); // each is then said missing
    const auto cuts = atlasCuts(line);
    std::map<std::string, std::vector<std::pair<std::string, xm::chrome::Cut>>> shared; // those without a texture of their own, by the larger one
    for (const std::string& icon : icons) {
        int width = 0, height = 0;
        error.clear();
        std::vector<std::uint8_t> rgba = pack.picture(xm::syntax::fill(line.textures, {{"name", icon}}), 0, width, height, error);
        if (const auto cut = cuts.find(xm::lowered(icon)); rgba.empty() && cut != cuts.end())
            shared[cut->second.texture].emplace_back(icon, cut->second);
        else
            give(icon, std::move(rgba), width, height, error);
    }
    for (const auto& [texture, parts] : shared) { // each read once
        int width = 0, height = 0;
        error.clear();
        const std::vector<std::uint8_t> whole = pack.picture(texture, 0, width, height, error);
        for (const auto& [icon, cut] : parts)
            give(icon, xm::chrome::cutOut(whole, width, height, cut), cut.width, cut.height, error);
    }
} catch (const std::exception& failure) {
    say(std::string("pictures not read: ") + failure.what());
}

// The items' pictures, on a thread of their own.
void loadPictures(std::vector<std::string> icons)
{
    g_pictures.expect(icons.size());
    readPictures(icons, [](const std::string& icon, std::vector<std::uint8_t> rgba, int width, int height, const std::string& error) {
        g_pictures.add(icon, std::move(rgba), width, height, error);
    });
    say("pictures: " + g_pictures.tally());
}

// The summons', on a thread of their own: the tiles show them once there.
void loadSummonPictures(std::vector<std::string> names)
{
    readPictures(names, [](const std::string& name, std::vector<std::uint8_t> rgba, int width, int height, std::string& error) {
        if (!g_pictures.keep(name, std::move(rgba), width, height, error))
            say("summon picture " + name + ": " + error);
    });
}

// The pictures of every item a group names: those left out of the catalog too, they can be carried.
void askPictures(const std::vector<xm::chrome::Item>& items)
{
    if (g_manifest->catalog->pack.empty())
        return;
    std::set<std::string> icons;
    for (const xm::chrome::Item& item : items)
        if (!item.icon.empty() && groupOf(item))
            icons.insert(item.icon);
    std::thread(loadPictures, std::vector(icons.begin(), icons.end())).detach();
}

// On the worker, once the page is open. The items a group names, one a name: the best rank (the shortest id among equals:
// the item itself, not a variant of it).
void readCatalog()
{
    g_catalog.refresh.read();
    std::vector<xm::chrome::Item> items;
    std::string why;
    static std::string lastWhy; // the worker's
    if (!xm::chrome::readItems(items, why)) {
        sayChanged(lastWhy, "catalog: " + why);
        return;
    }
    std::map<std::pair<std::string, std::string>, const xm::chrome::Item*> best;
    const auto order = [](const xm::chrome::Item& item) { return std::tuple(-item.rank, item.id.size(), std::string_view(item.id)); };
    for (const xm::chrome::Item& item : items) {
        const xm::chrome::Group* group = groupOf(item);
        if (!group || item.title.empty() ||
            std::ranges::any_of(g_manifest->excluded, [&](const std::string& text) { return item.id.find(text) != std::string::npos; }))
            continue;
        const xm::chrome::Item*& kept = best[{group->label, item.title}];
        if (!kept || order(item) < order(*kept))
            kept = &item;
    }
    std::vector<CatalogItem> catalog;
    for (const auto& [shown, item] : best)
        catalog.push_back({item->id, shown.second, shown.first, item->detail, item->icon});
    say(std::format("catalog: {} items described, {} shown", items.size(), catalog.size()));
    askPictures(items);
    g_catalog.fill(std::move(catalog));
}

// On the worker, while the page is open: what is carried of the catalog's groups, one tile an id.
void readCarried()
{
    g_carried.refresh.read();
    std::vector<xm::chrome::Item> items;
    std::string why;
    static std::string lastWhy; // the worker's
    if (!xm::chrome::readCarried(*g_manifest->carried, whereIs(g_manifest->carried->place), items, why)) {
        sayChanged(lastWhy, "inventory: " + why);
        return;
    }
    std::map<std::tuple<std::string, std::string, std::string>, CatalogItem> byName; // group, name, id
    for (const xm::chrome::Item& item : items)
        if (const xm::chrome::Group* group = groupOf(item)) {
            const std::string& title = item.title.empty() ? item.id : item.title;
            CatalogItem& tile = byName.try_emplace({group->label, title, item.id}, item.id, title, group->label, item.detail, item.icon).first->second;
            tile.count += std::max(item.count, 1);
        }
    std::vector<CatalogItem> carried;
    for (auto& [name, tile] : byName)
        carried.push_back(std::move(tile));
    g_carried.fill(std::move(carried));
}

void fillCatalog(PwPage* page, void*)
{
    {
        const std::lock_guard lock(g_itemsLock);
        if (!g_catalog.read) {
            xm::modules::showReading(g_host, page, "add", "Reading the catalog");
            g_catalog.refresh.ask();
            return;
        }
        if (g_catalog.shown.size() != g_catalog.items.size())
            g_catalog.shown = g_catalog.items;
    }
    xm::modules::showItems(g_host, page, g_pictures, "add", xm::later("Items in the catalog: {}", g_catalog.shown.size()), g_catalog.shown,
                           [](const CatalogItem& item) { return xm::modules::ItemTile{item.title, item.group, "", item.detail, item.picture}; });
}

void fillCarried(PwPage* page, void*)
{
    g_carried.refresh.ask();
    {
        const std::lock_guard lock(g_itemsLock);
        if (!g_catalog.read) // its reading brings the pictures
            g_catalog.refresh.ask();
        if (!g_carried.read) {
            xm::modules::showReading(g_host, page, "inventory", "Reading the items carried");
            return;
        }
        g_carried.shown = g_carried.items;
    }
    xm::modules::showItems(g_host, page, g_pictures, "inventory", xm::later("Items carried: {}", g_carried.shown.size()), g_carried.shown,
                           [](const CatalogItem& item) {
                               return xm::modules::ItemTile{item.title, item.group, xm::modules::tileCount(item.count), item.detail, item.picture};
                           });
}

void removeItems(void*, const size_t* tiles, size_t count, int quantity)
{
    xm::modules::eachPicked(tiles, count, g_carried.shown, [&](const CatalogItem& item) {
        later([id = item.id, title = item.title, n = std::clamp(quantity, 1, item.count)] {
            std::string why;
            const bool done = xm::chrome::removeItem(id, n, why);
            tell(done, "Inventory", xm::trf("Removed {}", xm::modules::counted(title, n)), "remove " + id, why);
            g_carried.refresh.readAtOnce();
        });
    });
}

void giveTiles(const std::vector<CatalogItem>& shown, const size_t* tiles, size_t count, int quantity)
{
    xm::modules::eachPicked(tiles, count, shown, [&](const CatalogItem& item) {
        later([id = item.id, title = item.title, n = std::max(quantity, 1)] {
            std::string why;
            const bool done = xm::chrome::giveItem(id, n, g_manifest->give->holder, why);
            tell(done, "Add items", xm::trf("Added {}", xm::modules::counted(title, n)), "give " + id, why);
            g_carried.refresh.readAtOnce();
        });
    });
}

void giveItems(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(g_catalog.shown, tiles, count, quantity);
}

// The Inventory's Enter, as in the other kits: more of the carried items picked.
void giveCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    giveTiles(g_carried.shown, tiles, count, quantity);
}

void giveAmount(const xm::chrome::Amount& line, int amount)
{
    later([&line, amount] {
        int added = 0;
        std::string why;
        const bool done = xm::chrome::addAmount(line, whereIs(line.place), amount, added, why);
        tell(done, line.label, std::format("{} {:+}", xm::tr(line.label.c_str()), added), line.label, why);
    });
}

// ---- Kill nearby enemies (the kill line).

void killNearby(void*)
{
    later([] {
        const auto mark = std::ranges::find(g_manifest->marks, g_manifest->kill->mark, &xm::chrome::MarkLine::label);
        int killed = 0;
        std::string why;
        const bool done = xm::chrome::killAround(*mark, g_manifest->kill->call, static_cast<float>(xm::modules::kKillRange), killed, why);
        tell(done, "Kill nearby enemies", xm::trf("Characters killed nearby: {}", killed), "kill nearby enemies", why);
    });
}

// ---- The worker.

float g_speed = xm::modules::kSpeedNormal; // the menu's (read through atomic_ref), kept between sessions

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
    if (const auto& give = g_manifest->give) {
        parts.give = g_bases.named(give->function);
        parts.remove = g_bases.named(give->remove);
    }
    if (g_manifest->catalog) {
        parts.catalog = &*g_manifest->catalog;
        parts.items = whereIs(g_manifest->catalog->place);
    }
    if (const auto& clock = g_manifest->clock) {
        parts.setHour = g_bases.named(clock->setHour);
        parts.clock = whereIs(clock->place);
        parts.clockDay = clock->day, parts.clockChangedDay = clock->changedDay;
    }
    if (g_manifest->position)
        parts.player = whereIs(*g_manifest->position);
    xm::chrome::setGameParts(std::move(parts));
}

// ---- Shown values (show lines).

xm::modules::ShownValues g_shown;

void readShown()
{
    if (g_manifest->shows.empty() || !g_shown.due())
        return;
    g_shown.read(g_manifest->shows, [](const xm::memory::Show& show) {
        std::uint32_t bits = 0;
        const auto at = addressOf(show.place);
        const bool read = at && xm::own_memory::readBytes(*at, &bits, xm::memory::sizeOf(show.kind));
        return read ? xm::memory::valueText(show.kind, bits) : std::string();
    });
}

// The title screen (the title line) told to the menu, for its logo.
void tellTitle()
{
    static xm::modules::TitleState title; // the worker's
    if (const auto session = g_manifest->title ? valueAt<std::uintptr_t>(*g_manifest->title) : std::nullopt)
        title.tell(g_host, *session == 0);
}

void work()
{
    constexpr auto kPass = std::chrono::milliseconds(200); // the switches looked at, the values held written again
    findGame();
    for (;;) {
        g_work.runNext(kPass);
        tellTitle();
        readShown();
        applyHolds();
        applyView();
        applyPatches();
        applyChoices();
        if (!g_catalog.read && g_catalog.refresh.due())
            readCatalog();
        if (g_manifest->carried && g_carried.refresh.due())
            readCarried();
        xm::chrome::setSpeed(xm::modules::speedWanted(g_host, g_speed));
    }
}

void addPages(const PwHost* host)
{
    const xm::chrome::Manifest& manifest = *g_manifest;
    g_held = std::make_unique<HeldState[]>(manifest.holds.size());
    g_patches = std::make_unique<xm::modules::PatchState[]>(manifest.patches.size());
    PwPage* player = xm::modules::playerPage(host, manifest.game, manifest.sections);
    g_shown.add(host, player, manifest.shows);
    if (manifest.kill) {
        host->action(player, "Kill nearby enemies", killNearby, nullptr);
        host->describe(player, xm::tr(xm::modules::kKillNearbyLine));
    }
    addSwitches(host, player, false);
    addMenuSwitches(host);
    if (manifest.view) {
        g_viewHeld.resize(manifest.view->values.size());
        xm::modules::addViewRow(host, manifest.view->label, xm::modules::View::FirstPerson);
    }
    g_choices = std::make_unique<ChoiceState[]>(manifest.choices.size());
    addChoices(host, player, false);
    addButtons(host, player, false);
    for (const xm::chrome::Amount& line : manifest.amounts)
        xm::modules::addAmount(host, player, line.label, line.amount, xm::modules::kGivesAmount, [&line](int amount) { giveAmount(line, amount); });
    if (manifest.carried)
        xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, giveCarried, removeItems);
    if (manifest.give)
        xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, giveItems);
    addAutoLoot(host);
    if (!manifest.summons.empty())
        xm::modules::addGrid(host, "Summon", "Summon", "summon", fillSummons, summonTiles);
    std::set<std::string> pictures; // the summons', each once
    for (const xm::chrome::Summon& line : manifest.summons)
        if (!line.picture.empty())
            pictures.insert(line.picture);
    if (!pictures.empty())
        std::thread(loadSummonPictures, std::vector(pictures.begin(), pictures.end())).detach();
    if (!manifest.position && std::ranges::none_of(manifest.holds, &xm::memory::Hold::world) &&
        std::ranges::none_of(manifest.patches, &xm::memory::CodePatch::world) &&
        std::ranges::none_of(manifest.choices, &xm::memory::Multiplier::world))
        return; // the other rows of the world need the character
    PwPage* world = xm::modules::worldPage(host, manifest.sections);
    if (manifest.position)
        xm::modules::addSpeedRow(host, world, &g_speed, describedOr("Game speed", xm::modules::kSpeedLine));
    if (manifest.freeCamera) {
        host->toggle(world, "Free camera", &g_freeCamera);
        host->describe(world, freecam::kLine);
    }
    if (!manifest.teleport.empty())
        xm::modules::positions::add(*host, world, xm::modules::gameFile("teleport", manifest.exe), {characterPlace, moveCharacter, later});
    if (manifest.mapMarker)
        mappage::addGoToMarker(host, world, goToMarker);
    addButtons(host, world, true);
    addSwitches(host, world, true);
    addChoices(host, world, true);
}

// The map's: which of these items the player ever collected.
bool collected(const std::vector<std::string>& ids, std::vector<bool>& taken, std::string& why)
{
    return xm::chrome::readTaken(*g_manifest->carried, whereIs(g_manifest->carried->place), ids, taken, why);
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
    if (g_manifest->position) {
        xm::modules::fov::addRow(host);
        std::thread(driveView).detach();
    }
    startOverlay(host);
    worldmap::add(host, host->root, {later, xm::modules::positions::moveOnMap, collected}, *g_manifest);
    std::thread(work).detach();
    return true;
}
