// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/anticheat.hpp"
#include "core/mod_loader.hpp"
#include "core/build.hpp"
#include "core/bytes.hpp"
#include "core/executable.hpp"
#include "core/i18n.hpp"
#include "core/log_codes.hpp"
#include "unreal/holder.hpp"
#include "unreal/manifest.hpp"
#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "core/replaced.hpp"
#include "core/weights.hpp"
#include "core/menu.hpp"
#include "store/layers.hpp"
#include "store/store.hpp"
#include "core/own_memory.hpp"
#include "core/pattern.hpp"
#include "core/pixels.hpp"
#include "core/report.hpp"
#include "core/scan.hpp"
#include "core/scripts.hpp"
#include "core/start_patches.hpp"
#include "core/theme.hpp"
#include "core/utf16_text.hpp"
#include "pack/pack.hpp"
#include "unreal/reader.hpp"
#include "cry/manifest.hpp"
#include "cry/pak.hpp"
#include "cry/script.hpp"
#include "red3/files.hpp"
#include "red3/bindings.hpp"
#include "red3/manifest.hpp"
#include "memory/landing.hpp"
#include "memory/manifest.hpp"
#include "memory/texts.hpp"
#include "memory/timeact.hpp"
#include "memory/archives.hpp"
#include "memory/mapfiles.hpp"
#include "core/detour.hpp"
#include "red4/bindings.hpp"
#include "red4/manifest.hpp"
#include "red4/native.hpp"
#include "red4/city_map.hpp"
#include "red4/resources.hpp"
#include "../modules/common/multiplied_value.hpp"
#include "../modules/common/factor_choice.hpp"
#include "../modules/common/fov.hpp"
#include "../modules/common/given_choice.hpp"
#include "../modules/common/grid_refresh.hpp"
#include "../modules/common/held_value.hpp"
#include "../modules/common/map_page.hpp"
#include "../modules/common/map_tiles.hpp"
#include "../modules/common/overlay_rules.hpp"
#include "../modules/unreal_values/other_build.hpp"
#include "../modules/common/action_choice.hpp"
#include "core/lower_case.hpp"
#include "core/text_pieces.hpp"
#include "../modules/common/page_rows.hpp"
#include "../modules/common/positions.hpp"
#include "../modules/common/steadied.hpp"
#include "../modules/common/third_person.hpp"
#include "../modules/common/work_queue.hpp"
#include "../modules/unreal_values/place_bytes.hpp"
#include "../modules/unreal_values/rows.hpp"
#include "../modules/unreal_values/unbent.hpp"
#include "chrome/city_map.hpp"
#include "chrome/emptied.hpp"
#include "chrome/manifest.hpp"
#include "core/amount.hpp"
#include "core/class_layout.hpp"
#include "core/tick_queue.hpp"
#include "core/tree_nodes.hpp"
#include "unreal/attachment.hpp"
#include "unreal/outline.hpp"
#include "unreal/containers.hpp"
#include "unreal/details.hpp"
#include "unreal/location.hpp"
#include "unreal/map_entry.hpp"
#include "unreal/enemies.hpp"
#include "unreal/text_cache.hpp"

#include <pausewand.h>

#include <emmintrin.h>
#include <excpt.h>

#include <cmath>
#include <cstdlib>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <format>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <span>
#include <thread>
#include <vector>

#undef near // windows.h's, names used here
#undef far
#undef small

using namespace xm;

static int failures = 0;

// Not assert(): it vanishes in Release.
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);     \
            ++failures;                                                         \
        }                                                                       \
    } while (0)

static bool near(float a, float b) { return std::fabs(a - b) < 0.001f; }

static void navigationWraps()
{
    Menu menu("Root");
    bool a = false, b = false, c = false;
    menu.root().toggle("A", &a);
    menu.root().toggle("B", &b);
    menu.root().toggle("C", &c);
    menu.toggleOpen();

    menu.handle(Nav::Up);
    CHECK(menu.current().selected() == 2);
    menu.handle(Nav::Down);
    CHECK(menu.current().selected() == 0);
    menu.handle(Nav::Down);
    menu.handle(Nav::Select);
    CHECK(!a && b && !c);
    menu.handle(Nav::Left);
    CHECK(b);
}

static void closedMenuIgnoresInput()
{
    Menu menu("Root");
    bool value = false;
    menu.root().toggle("A", &value);
    menu.handle(Nav::Select);
    CHECK(!value);
}

static void emptyPage()
{
    Menu menu("Root");
    menu.toggleOpen();
    menu.handle(Nav::Down);
    menu.handle(Nav::Select);
    CHECK(menu.current().selected() == 0);
    CHECK(menu.isOpen());
}

static void subMenusAndBack()
{
    Menu menu("Root");
    bool value = false;
    menu.page("Player").toggle("A", &value);
    menu.toggleOpen();

    menu.handle(Nav::Select);
    CHECK(menu.current().title() == "Player");
    CHECK(menu.path().size() == 2);
    menu.handle(Nav::Back);
    CHECK(menu.current().title() == "Root");
    CHECK(menu.isOpen());
    menu.handle(Nav::Back);
    CHECK(!menu.isOpen());
}

// A module naming the menu's own page adds to it, and the pages follow the menu's order whenever they come: the menu's
// own page made first, the modules' after, a page the order does not name (a creator's tool) first.
static void sharedPageAndPageOrder()
{
    Menu menu("Root");
    bool a = false, b = false;
    menu.page("Pausewand").toggle("Language", &a);
    menu.root().order({"Player", "World", "Overlay", "Inventory", "Add items", "Summon", "Pausewand"});
    menu.page("Summon");
    menu.page("Inventory");
    menu.page("Discovery");
    menu.page("Overlay");
    menu.page("Player");
    menu.page("Pausewand").toggle("Remove black bars", &b);
    std::vector<std::string> titles;
    for (const auto& row : menu.root().rows())
        titles.push_back(row.label);
    const std::vector<std::string> wanted{"Discovery", "Player", "Overlay", "Inventory", "Summon", "Pausewand"};
    CHECK(titles == wanted);
    CHECK(std::get<Link>(menu.root().rows().back().kind).page->rows().size() == 2);
}

static void sliderClamped()
{
    Menu menu("Root");
    float value = 1.0f;
    menu.root().slider("V", &value, 0.0f, 1.5f, 0.4f);
    menu.toggleOpen();

    menu.handle(Nav::Right);
    CHECK(near(value, 1.4f));
    menu.handle(Nav::Right);
    CHECK(near(value, 1.5f));
    for (int i = 0; i < 10; ++i)
        menu.handle(Nav::Left);
    CHECK(near(value, 0.0f));
    // Enter types a number, within its bounds; whole on a slider that steps by whole numbers (a level).
    const auto type = [&](const char* text) {
        menu.handle(Nav::Select);
        menu.type(text);
        menu.handle(Nav::Select);
        return value;
    };
    CHECK(near(type("1,33"), 1.33f) && near(type("9"), 1.5f) && near(type("-1"), 1.0f)); // no number below 0 here: no sign
    float offset = 0;
    Menu signedMenu("Root");
    signedMenu.root().slider("Offset", &offset, -10, 10, 0.5f);
    signedMenu.toggleOpen();
    signedMenu.handle(Nav::Select);
    signedMenu.type("-2-.5");
    signedMenu.handle(Nav::Select);
    CHECK(near(offset, -2.5f));
    Menu levels("Root");
    float level = 5;
    levels.root().slider("Level", &level, 1, 60, 1);
    levels.toggleOpen();
    levels.handle(Nav::Select);
    levels.type("24.6");
    levels.handle(Nav::Select);
    CHECK(level == 25);
}

// A multiplier: Left and Right go through its steps and stop at the ends, Enter types any number between the least and the
// most of them, its arrows are clicked; a typed number stands between two steps. Saved as a choice of factors was.
static void multiplierTyped()
{
    Menu menu("Root");
    float factor = 1;
    menu.page("Player").factor("Damage dealt", &factor, {1, 1.5f, 2, 5, 10});
    menu.toggleOpen();
    menu.handle(Nav::Select);
    const auto type = [&](const char* text) {
        menu.handle(Nav::Select);
        CHECK(menu.editing() && menu.draft().empty());
        menu.type(text);
        menu.handle(Nav::Select);
        CHECK(!menu.editing());
        return factor;
    };
    menu.handle(Nav::Left);
    CHECK(factor == 1);
    menu.handle(Nav::Right);
    CHECK(factor == 1.5f);
    CHECK(type("1,33") == 1.33f && type("1.33x") == 1.33f && type("7.654") == 7.65f);
    CHECK(type("50") == 10 && type("0") == 1 && type("") == 1); // brought within; nothing typed: kept
    type("4.3");
    CHECK(type(".") == 4.3f && type("1.2.3") == 4.3f && type("abc") == 4.3f); // no number: kept
    menu.handle(Nav::Select);
    menu.type("2");
    menu.handle(Nav::Back);
    CHECK(factor == 4.3f && !menu.editing() && menu.isOpen()); // given up
    menu.handle(Nav::Select);
    menu.type("33");
    menu.handle(Nav::Erase);
    menu.handle(Nav::Select);
    CHECK(factor == 3);
    menu.handle(Nav::Right);
    CHECK(factor == 4.3f); // typed before: kept
    // The numbers typed stay steps, each in its place.
    type("4.3");
    menu.handle(Nav::Left);
    CHECK(factor == 3);
    menu.handle(Nav::Left);
    CHECK(factor == 2);
    menu.handle(Nav::Right);
    menu.handle(Nav::Right);
    CHECK(factor == 4.3f);
    menu.handle(Nav::Right);
    CHECK(factor == 5);
    CHECK(type("1.2") == 1.2f);
    menu.handle(Nav::Right);
    CHECK(factor == 1.33f);
    menu.handle(Nav::Left);
    CHECK(factor == 1.2f);
    // The last ten only: one typed again is the latest, an eleventh takes the oldest's place (7.65).
    for (const char* number : {"6", "7", "8", "9", "1.1", "1.33", "2.5"})
        type(number);
    CHECK(menu.settings().contains("Player/Damage dealt#own\t×3 ×4.3 ×1.2 ×6 ×7 ×8 ×9 ×1.1 ×1.33 ×2.5\n"));
    CHECK(type("2") == 2);
    // Kept with another step chosen, and put back among the steps.
    CHECK(menu.settings().contains("Player/Damage dealt\t×2\n"));
    {
        Menu again("Root");
        float same = 1;
        again.page("Player").factor("Damage dealt", &same, {1, 1.5f, 2, 5, 10});
        CHECK(again.applySettings(menu.settings()) == 11 && same == 2); // the ten and the one chosen
        again.toggleOpen();
        again.handle(Nav::Select);
        again.handle(Nav::Left);
        again.handle(Nav::Left);
        CHECK(same == 1.33f); // 1.33, 1.5, 2
        CHECK(again.settings() == Menu("Root").settings(again.settings())); // unknown to a game without the row: kept
    }
    // The mouse: its arrows step, a click elsewhere on the row types, a right click steps back.
    menu.click(Spot::StepOn, 0, false);
    CHECK(factor == 2.5f);
    menu.click(Spot::StepBack, 0, false);
    CHECK(factor == 2);
    menu.click(Spot::Row, 0, true);
    CHECK(factor == 1.5f && !menu.editing());
    menu.click(Spot::Row, 0, false);
    CHECK(factor == 1.5f && menu.editing()); // typing: nothing changed yet
    menu.handle(Nav::Back);
    menu.play("{Player>Damage dealt=x1.33}");
    CHECK(factor == 1.33f);
    // The settings: what a choice of the same factors wrote, a typed number, one past the steps, none.
    const auto read = [&](const char* value) { return menu.applySettings(std::string("Player/Damage dealt\t") + value + "\n"); };
    CHECK(read("×2") == 1 && factor == 2 && menu.settings().contains("Player/Damage dealt\t×2\n"));
    CHECK(read("×1.33") == 1 && factor == 1.33f && menu.settings().contains("Player/Damage dealt\t×1.33\n"));
    CHECK(read("x4") == 1 && factor == 4 && read("×99") == 1 && factor == 10);
    CHECK(read("nan") == 0 && read("fast") == 0 && factor == 10);
}

// Steps down to 0, out of order, with more decimals than typed: the neighbours in the list, the bounds of the numbers.
static void multiplierOddSteps()
{
    Menu odd("Root");
    float taken = 1, slow = 1;
    odd.root().factor("Taken", &taken, {1, 0.5f, 0, 2, 3});
    odd.root().factor("Time flow", &slow, {1, 0.5f, 0.333f});
    odd.toggleOpen();
    odd.handle(Nav::Select);
    odd.type("0.3");
    odd.handle(Nav::Select);
    CHECK(taken == 0.3f);
    odd.handle(Nav::Right);
    CHECK(taken == 0);
    odd.handle(Nav::Select);
    odd.type("2.5");
    odd.handle(Nav::Select);
    odd.handle(Nav::Left);
    CHECK(taken == 2);
    odd.handle(Nav::Down);
    odd.handle(Nav::Select);
    odd.type("0.1");
    odd.handle(Nav::Select);
    CHECK(slow == 0.333f && odd.settings().contains("Time flow\t×0.333\n"));
    const auto bounds = xm::typedBounds(odd.root().rows()[0]);
    CHECK(bounds && bounds->first == "×0" && bounds->second == "×3");
    odd.root().factor("Empty", &slow, {}); // no steps: no row
    CHECK(odd.root().rows().size() == 2);
}

// A choice row: Left and Right stop at its ends (as a slider's), Enter goes round.
static void choiceEnds()
{
    Menu menu("Root");
    int index = 0;
    menu.root().choice("C", &index, {"a", "b", "c"});
    menu.toggleOpen();

    menu.handle(Nav::Left);
    CHECK(index == 0);
    for (int i = 0; i < 4; ++i)
        menu.handle(Nav::Right);
    CHECK(index == 2);
    menu.handle(Nav::Select);
    CHECK(index == 0);
    // A click goes round as Enter does; a right click steps back and stops at the first.
    menu.click(Spot::Row, 0, false);
    menu.click(Spot::Row, 0, false);
    menu.click(Spot::Row, 0, false);
    CHECK(index == 0);
    menu.click(Spot::Row, 0, true);
    CHECK(index == 0);
}

static void choiceWithoutOptions()
{
    Menu menu("Root");
    int index = 0;
    menu.root().choice("C", &index, {});
    menu.toggleOpen();
    menu.handle(Nav::Right);
    CHECK(index == 0);
}

static void action()
{
    Menu menu("Root");
    int calls = 0;
    menu.root().action("Go", [&] { ++calls; });
    menu.toggleOpen();

    menu.handle(Nav::Right);
    CHECK(calls == 0);
    menu.handle(Nav::Select);
    CHECK(calls == 1);
}

// A drawing page (a map): opened as any page, every key but Back goes to its nav (Backspace too: a search typed
// there), Back leaves it; drawing is the view's; text typed there waits for it.
static void canvasPageGetsTheKeys()
{
    Menu menu("Root");
    std::vector<Nav> got;
    Page& map = menu.root().canvas("Map", [](void*, float, float, float, float, float) {}, [&](Nav nav) { got.push_back(nav); });
    CHECK(map.isCanvas() && !menu.root().isCanvas());
    // A page of rows of the same title is another page: neither takes the other's place.
    CHECK(!menu.root().page("Map").isCanvas() && &menu.root().page("Map") != &map);
    menu.toggleOpen();
    menu.handle(Nav::Select); // opens it
    CHECK(menu.current().isCanvas());
    for (const Nav nav : {Nav::Left, Nav::Up, Nav::More, Nav::Select, Nav::Erase})
        menu.handle(nav);
    CHECK((got == std::vector<Nav>{Nav::Left, Nav::Up, Nav::More, Nav::Select, Nav::Erase}) && menu.current().isCanvas());
    menu.type("cham");
    CHECK(menu.takeCanvasTyped() == "cham" && menu.takeCanvasTyped().empty());
    menu.handle(Nav::Back);
    CHECK(!menu.current().isCanvas() && menu.isOpen() && got.size() == 5);
}

// What the game version lacks: greyed rows and grid commands do nothing, until given back.
static void unavailableDoesNothing()
{
    Menu menu("Root");
    bool on = false;
    int added = 0, removed = 0;
    menu.root().toggle("Infinite Stamina", &on);
    auto& grid = menu.root().grid("Inventory", "Add", [](Page& page) { page.tile({"Sword"}); },
                                  [&](const std::vector<std::size_t>&, int) { ++added; });
    grid.alternate("Remove", [&](const std::vector<std::size_t>&, int) { ++removed; });
    menu.setUnavailable({{"Infinite Stamina", "Not available in this game version"}, {"Remove", "Not available in this game version"}});
    menu.toggleOpen();

    menu.handle(Nav::Select);
    CHECK(!on);
    CHECK(menu.unavailable("Infinite Stamina") && !menu.unavailable("Add"));
    menu.handle(Nav::Down);
    menu.handle(Nav::Select); // opens the grid: a page's entry is never blocked
    menu.handle(Nav::Alternate);
    menu.click(Spot::Command, 1, false);
    CHECK(removed == 0);
    menu.handle(Nav::Select);
    CHECK(added == 1);

    menu.setUnavailable({});
    menu.handle(Nav::Alternate);
    CHECK(removed == 1);
}

// Shortcuts: given with K then a key, used with the menu closed, one row per key, kept in the settings.
static void shortcuts()
{
    CHECK(shortcutName(kCtrl | kShift | 0x7B) == "Ctrl+Shift+F12" && shortcutNamed("Ctrl+Shift+F12") == (kCtrl | kShift | 0x7B));
    CHECK(shortcutName('K').empty() && shortcutName('P').empty() && shortcutName(kCtrl | 'F').empty() && shortcutName(kCtrl | 'S').empty());
    CHECK(shortcutName(kShift | 'K') == "Shift+K" && shortcutName('F') == "F");
    CHECK(shortcutName(0x61) == "Num 1" && shortcutName(0x2D).empty() && shortcutNamed("Insert") == 0); // Insert opens the menu
    // Pausewand.ini's spellings: any case, modifiers in any order, a key holding '+' of its own.
    CHECK(shortcutNamed("f8") == 0x77 && shortcutNamed(" shift + ctrl+F12 ") == (kCtrl | kShift | 0x7B) &&
          shortcutNamed("ctrl+num +") == (kCtrl | 0x6B) && shortcutNamed("Num +") == 0x6B && shortcutNamed("Ctrl+") == 0);
    reserveShortcut(0x77); // F8 opens the menu: no row may take it
    CHECK(shortcutName(0x77).empty() && shortcutName(kCtrl | 0x77) == "Ctrl+F8" && shortcutNamed("F8") == 0);
    reserveShortcut(0);

    const auto build = [](Menu& menu, bool& god, int& heals, float& speed) {
        Page& player = menu.page("Player");
        player.toggle("Infinite Health", &god);
        player.action("Heal", [&heals] { ++heals; });
        player.slider("Speed", &speed, 0, 2, 1);
    };
    Menu menu("Root");
    bool god = false;
    int heals = 0;
    float speed = 1;
    build(menu, god, heals, speed);
    const auto rows = [&] { return menu.current().rows(); };
    {
        // Straight to a row by name, wherever the menu is, opening it if closed; an unknown name stops there.
        Menu named("Root");
        bool namedGod = false;
        int namedHeals = 0;
        float namedSpeed = 1;
        build(named, namedGod, namedHeals, namedSpeed);
        CHECK(!named.play("{Player>Speed}r") && named.isOpen() && namedSpeed == 2 && named.current().title() == "Player");
        CHECK(!named.play("{Player>Heal}s") && namedHeals == 1 && named.play("{Player>Nothing}") == '{');
        CHECK(!named.play("x{Player>Infinite Health}s") && namedGod && !named.play("{Player>Speed}l") && namedSpeed == 1);
        // A value set directly: a switch on or off, a choice by its option's name; anything else refused.
        int mode = 0;
        named.page("World").choice("Game speed", &mode, {"x0.5", "x1", "x2"});
        CHECK(!named.play("{World>Game speed=x2}") && mode == 2 && !named.play("{World>Game speed=x0.5}") && mode == 0);
        CHECK(!named.play("{Player>Infinite Health=off}") && !namedGod && named.play("{World>Game speed=x9}") == '{');
        CHECK(named.play("{Player>Heal=on}") == '{' && namedHeals == 1);
        // A choice of two takes a shortcut, which goes to the other option and back; one of three takes none.
        int view = 0;
        named.page("World").choice("View", &view, {"Third person", "First person"});
        CHECK(!named.play("{World>Game speed}k") && !named.binding() && !named.play("{World>View}k") && named.binding());
        CHECK(named.press(0x71).empty() && named.settings().contains("World/View#shortcut\tF2\n"));
        named.toggleOpen();
        CHECK(named.press(0x71) == "View: First person" && view == 1 && named.press(0x71) == "View: Third person" && view == 0);
        named.toggleOpen();
    }
    menu.toggleOpen();
    CHECK(!menu.play("sk") && menu.binding());
    CHECK(menu.press(kCtrl | 'H').empty() && !menu.binding() && rows()[0].shortcut == (kCtrl | 'H'));
    CHECK(!menu.play("dk"));
    menu.press(0x70);
    CHECK(rows()[1].shortcut == 0x70);
    CHECK(!menu.play("dk") && !menu.binding()); // a slider takes none
    const std::string saved = menu.settings();
    CHECK(saved.contains("Player/Infinite Health#shortcut\tCtrl+H\n") && saved.contains("Player/Heal#shortcut\tF1\n"));

    CHECK(menu.press(0x70).empty() && heals == 0); // menu open: keys are the menu's
    menu.toggleOpen();
    CHECK(menu.press(kCtrl | 'H') == "Infinite Health: ON" && god);
    CHECK(menu.press(0x70) == "Heal" && heals == 1);
    CHECK(menu.press('H').empty() && god); // without Ctrl: another key
    menu.setUnavailable({{"Heal", "Not available in this game version"}});
    CHECK(menu.press(0x70).empty() && heals == 1);
    menu.setUnavailable({});

    menu.toggleOpen();
    CHECK(!menu.play("uk"));
    // Moved to Heal: said, so that the player knows the other row lost it.
    CHECK(menu.press(kCtrl | 'H') == "Ctrl+H moved from Infinite Health");
    CHECK(rows()[0].shortcut == 0 && rows()[1].shortcut == (kCtrl | 'H'));
    CHECK(!menu.play("kb") && !menu.binding() && rows()[1].shortcut == (kCtrl | 'H')); // Esc cancels
    CHECK(!menu.play("ka") && rows()[1].shortcut == 0);                              // Delete removes

    // With the mouse: a click on a row's shortcut cap waits for its key; a right click takes it away.
    menu.click(Spot::Shortcut, 0, false);
    CHECK(menu.binding() && menu.current().selected() == 0);
    CHECK(menu.press(0x71).empty() && rows()[0].shortcut == 0x71);
    menu.click(Spot::Shortcut, 1, false);
    CHECK(menu.binding() && menu.current().selected() == 1);
    menu.press(0x72);
    menu.click(Spot::Shortcut, 0, true);
    CHECK(!menu.binding() && rows()[0].shortcut == 0 && rows()[1].shortcut == 0x72);
    menu.click(Spot::Shortcut, 2, false); // a slider takes none
    CHECK(!menu.binding());

    // Every shortcut given, where it is: for the Shortcuts page; and all of them taken away at once.
    menu.click(Spot::Shortcut, 0, false);
    menu.press(kAlt | 0x70);
    const auto given = menu.shortcuts();
    CHECK(given.size() == 2 && given[0].page == "Player" && given[0].label == "Infinite Health" && given[0].shortcut == (kAlt | 0x70));
    CHECK(given[1].label == "Heal" && given[1].shortcut == 0x72);
    CHECK(menu.clearShortcuts() == 2 && menu.shortcuts().empty() && rows()[1].shortcut == 0);

    Menu again("Root");
    bool god2 = false;
    int heals2 = 0;
    float speed2 = 1;
    build(again, god2, heals2, speed2);
    again.applySettings(saved);
    CHECK(again.press(0x70) == "Heal" && heals2 == 1);
}

// A slider become a choice of factors: the number its settings kept matches no option and is left out (the choice keeps
// ×1); a factor saved since is put back.
static void sliderSettingsOnChoice()
{
    Menu menu("Root");
    int chosen = 0;
    menu.page("Player").choice("Damage dealt", &chosen, {"×1", "×2", "×3"});
    CHECK(menu.applySettings("Player/Damage dealt\t2.5\n") == 0 && chosen == 0);
    CHECK(menu.applySettings("Player/Damage dealt\t×2\n") == 1 && chosen == 1);
}

// A scale's range as a choice's factors: every step from lowest to highest, ×1 the one chosen at first.
static void rangeFactorsChoice()
{
    const std::vector<float> factors = xm::modules::rangeFactors(0, 20, 0.25);
    CHECK(factors.size() == 81 && factors[4] == 1.0f && factors.back() == 20.0f);
    CHECK(xm::modules::rangeFactors(0.1, 2, 0.1)[9] == 1.0f);
    // A number typed between 1 and the next step has left 1, whatever the step; 1 with a float's rounding has not.
    CHECK(offOne(1.33f, 1) && offOne(1.01f, 1) && offOne(0.99f, 0.25) && offOne(1.001f, 0.001));
    CHECK(!offOne(1.0f, 1) && !offOne(1.000001f, 0.25));
    PwHost host{};
    static float* bound = nullptr;
    host.factor = [](PwPage*, const char*, float* value, const float*, int count) { bound = count == 81 ? value : nullptr; };
    xm::modules::FactorChoice row;
    row.add(&host, nullptr, "Damage dealt", factors);
    CHECK(bound && row.factor() == 1.0f);
    *bound = 1.33f;
    CHECK(row.factor() == 1.33f);
    row.show(2.0f);
    CHECK(*bound == 2.0f);
    CHECK(xm::modules::speedValue(xm::modules::kSpeedPaused) == "0.0001" && xm::modules::speedValue(1.33f) == "1.33" && xm::modules::speedValue(2) == "2");
}

// Pins: P on a row, kMaxPinned at most, never a page's entry, kept in the settings.
static void pins()
{
    Menu menu("Root");
    bool values[6] = {};
    Page& player = menu.page("Player");
    for (int i = 0; i < 6; ++i)
        player.toggle(std::format("Switch {}", i), &values[i]);
    menu.toggleOpen();
    CHECK(!menu.play("P") && menu.pinned().empty()); // the home page's entry is a link
    CHECK(!menu.play("sPdPdPdPdP"));                  // five asked, four kept
    CHECK(menu.pinned().size() == kMaxPinned && menu.pinned()[0]->label == "Switch 0" && !menu.current().rows()[4].pinned);
    CHECK(!menu.play("uP") && menu.pinned().size() == kMaxPinned - 1 && !menu.current().rows()[3].pinned); // unpinned
    const std::string saved = menu.settings();
    CHECK(saved.contains("Player/Switch 0#pinned\ton\n") && !saved.contains("Switch 3#pinned"));

    Menu again("Root");
    bool more[6] = {};
    Page& page = again.page("Player");
    for (int i = 0; i < 6; ++i)
        page.toggle(std::format("Switch {}", i), &more[i]);
    again.applySettings(saved);
    CHECK(again.pinned().size() == 3 && again.pinned()[2]->label == "Switch 2");
}

// Favorites (Ctrl+F) and Recent: groups after All, by title, kept in the settings.
static void favoritesAndRecent()
{
    const auto build = [](Menu& menu, std::vector<std::size_t>& ran) -> Page& {
        return menu.root().grid("Items", "Add", [](Page& page) {
            for (const char* title : {"Sword", "Shield", "Potion", "Bread"})
                page.tile({title, "Things"});
        }, [&ran](const std::vector<std::size_t>& tiles, int) { ran = tiles; });
    };
    Menu menu("Root");
    std::vector<std::size_t> ran;
    Page& grid = build(menu, ran);
    menu.toggleOpen();
    CHECK(!menu.play("srrF") && grid.favorite(grid.tiles()[2]) && grid.groups()[1].first == "Favorites");
    CHECK(!menu.play("F") && !grid.favorite(grid.tiles()[2]) && grid.groups()[1].first == "Things"); // unmarked
    CHECK(!menu.play("Fls") && grid.groups()[2].first == "Recent"); // Potion favorite, Shield added
    CHECK(!menu.play("rrrs")); // Bread added after
    CHECK(!menu.play("nn") && grid.groups()[grid.group()].first == "Recent");
    CHECK(grid.visible().size() == 2 && grid.tiles()[grid.visible()[0]].title == "Bread"); // most recent first

    Menu again("Root");
    std::vector<std::size_t> ran2;
    Page& other = build(again, ran2);
    again.applySettings(menu.settings());
    again.toggleOpen();
    CHECK(!again.play("s") && other.groups().size() == 4 && other.groups()[1].first == "Favorites" && other.groups()[2].first == "Recent");
}

// Text rows: Enter starts typing, Backspace erases, Space types a space, Enter keeps, Esc gives up; a page rebuilt on
// opening shows the new text when the player comes back to it.
static void textRows()
{
    std::string name = "Position 1";
    Menu menu("Root");
    menu.root().dynamic("Positions", [&](Page& list) {
        list.dynamic(name, [&](Page& page) {
            page.text("Name", [&] { return name; }, [&](std::string value) { name = std::move(value); }, 12);
        });
    });
    menu.toggleOpen();
    CHECK(!menu.play("sss") && menu.editing() && menu.draft() == "Position 1");
    CHECK(!menu.play("eeeeeeeeee") && menu.draft().empty());
    menu.type("Camp");
    CHECK(!menu.play("c") && menu.draft() == "Camp ");
    menu.type("Valley!!");
    CHECK(menu.draft() == "Camp "); // 13 bytes would pass the 12 allowed: refused whole
    menu.type("Nord");
    CHECK(!menu.play("s") && !menu.editing() && name == "Camp Nord");
    CHECK(!menu.play("s") && menu.editing());
    menu.type("xx");
    CHECK(!menu.play("b") && !menu.editing() && name == "Camp Nord" && menu.path().size() == 3); // Esc gives up only
    CHECK(!menu.play("b") && menu.current().rows()[0].label == "Camp Nord"); // the list, rebuilt

    // A shortcut on a text row keeps its text again as it is, menu closed (an amount of gold added at each press).
    std::string amount = "1000";
    int added = 0;
    Menu gold("Root");
    gold.page("Player").text("Gold to add", [&] { return amount; }, [&](std::string value) { amount = std::move(value); ++added; }, 15);
    gold.toggleOpen();
    CHECK(!gold.play("sk") && gold.binding());
    CHECK(gold.press(0x70).empty() && gold.current().rows()[0].shortcut == 0x70);
    gold.toggleOpen();
    CHECK(gold.press(0x70) == "Gold to add: 1000" && added == 1 && amount == "1000");
    // Kept from one launch to the next, as a switch's or an action's.
    const std::string kept = gold.settings();
    CHECK(kept.contains("Player/Gold to add#shortcut\tF1\n"));
    CHECK(gold.clearShortcuts() == 1 && gold.applySettings(kept) == 1 && gold.press(0x70) == "Gold to add: 1000" && added == 2);
}

// Sorting a grid (Ctrl+S): game order, name, quantity largest first; kept in the settings.
static void gridSort()
{
    Menu menu("Root");
    Page& grid = menu.root().grid("Items", "Add", [](Page& page) {
        page.tile({"Sword", "Things", "x 2"});
        page.tile({"apple", "Things", "x 17"});
        page.tile({"Bread", "Things", ""});
    }, [](const std::vector<std::size_t>&, int) {});
    menu.toggleOpen();
    const auto order = [&] {
        std::string titles;
        for (const std::size_t i : grid.visible())
            titles += grid.tiles()[i].title + ",";
        return titles;
    };
    CHECK(!menu.play("s") && order() == "Sword,apple,Bread," && grid.sort() == std::string("Game order"));
    CHECK(!menu.play("S") && order() == "apple,Bread,Sword,"); // by name, small letters too
    CHECK(!menu.play("S") && order() == "apple,Sword,Bread,"); // by quantity, none last
    Menu again("Root");
    Page& other = again.root().grid("Items", "Add", [](Page&) {}, [](const std::vector<std::size_t>&, int) {});
    again.applySettings(menu.settings());
    CHECK(other.sort() == std::string("Quantity"));
    CHECK(!menu.play("S") && grid.sort() == std::string("Game order"));
}

// Pausewand.pak: files written, saved, read back; compressed when it pays; a damaged file refused, never overwritten.
static void store()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "pausewand_store_test.pak";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    xm::Store first;
    std::string error;
    CHECK(first.open(path, error) && first.list().empty()); // absent: empty
    const std::string big(100000, 'a');
    first.write("modules/a.dll", big);
    first.write("modules/fonts/b.ttf", "tiny");
    first.write("settings/Game.txt", "Player/Infinite health on");
    CHECK(first.dirty() && first.save(error) && !first.dirty());
    CHECK(std::filesystem::file_size(path) < 5000); // 100 kB of one letter, compressed

    xm::Store second;
    CHECK(second.open(path, error) && second.list().size() == 3 && second.read("modules/a.dll") == big);
    CHECK(second.read("modules/fonts/b.ttf") == "tiny" && !second.read("nothing"));
    CHECK(second.list("modules/").size() == 2 && second.remove("modules/") == 2 && second.list().size() == 1);
    second.write("settings/Game.txt", "Player/Infinite health on");
    CHECK(second.save(error));

    // One byte changed: refused.
    std::string bytes;
    {
        std::ifstream in(path, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    bytes[20] ^= 0x55;
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    xm::Store damaged;
    CHECK(!damaged.open(path, error) && error.starts_with("damaged"));
    std::filesystem::remove(path, ignored);

    // A save that fails under a folder no ANSI code page names (a Windows user's): said, not an exception that would end
    // the game.
    const std::filesystem::path foreign = std::filesystem::temp_directory_path() / L"pausewand \u65E5\u672C \u0416";
    std::filesystem::create_directories(foreign / L"player.pak.tmp"); // in the way of the file written first
    // One Windows refuses to look at (here a folder only it reads): not taken for a new one, which a save would write over.
    const std::filesystem::path unseen = L"C:\\System Volume Information\\player.pak";
    if (std::error_code refused; !std::filesystem::exists(unseen, refused) && refused) {
        xm::Store hidden;
        CHECK(!hidden.open(unseen, error) && error.starts_with("cannot be looked at"));
    }
    Store blocked;
    CHECK(blocked.open(foreign / L"player.pak", error));
    blocked.write("a.txt", "a");
    CHECK(!blocked.save(error) && error.contains("\xE6\x97\xA5") && blocked.dirty());
    std::filesystem::remove_all(foreign);
}

// Paks found faulty by code review (2026-11-28), their checksum right: nothing of them is loaded, nothing throws.
static void reviewedStoreCases()
{
    const auto fnv = [](std::string_view bytes) {
        std::uint32_t hash = 2166136261u;
        for (const char c : bytes)
            hash = (hash ^ static_cast<std::uint8_t>(c)) * 16777619u;
        return hash;
    };
    const auto put = [](std::string& out, auto value) { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto entry = [&](std::string& out, std::string_view name, std::uint8_t method, std::uint32_t size, std::string_view stored) {
        put(out, static_cast<std::uint16_t>(name.size()));
        out += name;
        put(out, method);
        put(out, size);
        put(out, static_cast<std::uint32_t>(stored.size()));
        out += stored;
    };
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "pausewand_review_test.pak";
    const auto write = [&](std::uint32_t count, const std::string& entries) {
        std::string bytes("PWFS", 4);
        put(bytes, std::uint32_t{1});
        put(bytes, count);
        bytes += entries;
        put(bytes, fnv(bytes));
        std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };
    std::string error;
    // The second entry is malformed: the first one is not kept either.
    std::string two;
    entry(two, "modules/a.dll", 0, 3, "abc");
    entry(two, "modules/b.dll", 7, 3, "abc");
    write(2, two);
    xm::Store first;
    CHECK(!first.open(path, error) && first.list().empty());
    // Bytes left after the entries: damaged.
    std::string one;
    entry(one, "a", 0, 1, "x");
    write(1, one + "zz");
    xm::Store second;
    CHECK(!second.open(path, error) && second.list().empty());
    { // A store that must not be lost: its copy at the last start replaces a damaged one, never a later version's.
        const auto beside = [&](const char* suffix) { return std::filesystem::path(path) += suffix; };
        const auto clean = [&] { std::filesystem::remove(path), std::filesystem::remove(beside(".bak")), std::filesystem::remove(beside(".damaged")); };
        clean();
        write(1, one);
        xm::Store kept, damaged, later, none;
        CHECK(kept.openKept(path, error) && error.empty() && std::filesystem::exists(beside(".bak")));
        std::ofstream(path, std::ios::binary) << "";
        CHECK(damaged.openKept(path, error) && !error.empty() && damaged.read("a") == "x" && damaged.dirty() && damaged.path() == path);
        CHECK(std::filesystem::exists(beside(".damaged")) && damaged.save(error) && later.open(path, error) && later.read("a") == "x");
        std::string next("PWFS", 4);
        put(next, std::uint32_t{99});
        put(next, std::uint32_t{0});
        put(next, fnv(next));
        std::ofstream(path, std::ios::binary).write(next.data(), static_cast<std::streamsize>(next.size()));
        CHECK(!later.openKept(path, error) && std::filesystem::file_size(path) == next.size());
        std::filesystem::remove(beside(".bak"));
        std::ofstream(path, std::ios::binary) << "junk";
        CHECK(!none.openKept(path, error) && none.list().empty() && std::filesystem::exists(path)); // no copy: left as it is
        clean();
    }
    // A compressed entry that claims 4 GB: refused when opened, not an allocation that would end the game.
    std::string huge;
    entry(huge, "big", 1, 0xFFFFFFFFu, "abcd");
    write(1, huge);
    xm::Store third;
    CHECK(!third.open(path, error) && third.list().empty());
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

static void dynamicPageRebuilt()
{
    Menu menu("Root");
    int items = 3;
    bool value = false;
    menu.root().dynamic("List", [&](Page& page) {
        for (int i = 0; i < items; ++i)
            page.toggle("x", &value);
    });
    menu.toggleOpen();

    menu.handle(Nav::Select);
    CHECK(menu.current().rows().size() == 3);
    menu.handle(Nav::Up);
    CHECK(menu.current().selected() == 2);

    items = 1;
    menu.handle(Nav::Back);
    menu.handle(Nav::Select);
    CHECK(menu.current().rows().size() == 1);
    CHECK(menu.current().selected() == 0);
    // An action that changes the list shows at once, focus kept within it.
    Menu forget("Root");
    int saved = 3;
    forget.root().dynamic("Positions", [&](Page& page) {
        for (int i = 0; i < saved; ++i)
            page.action("Go", [] {});
        page.action("Forget", [&] { saved = 0; });
    });
    forget.toggleOpen();
    CHECK(!forget.play("sus") && forget.current().rows().size() == 1 && forget.current().selected() == 0);
}

static void heldDirectionRepeats()
{
    Repeater repeater;
    CHECK(!repeater.update(std::nullopt, 0.0));
    CHECK(repeater.update(Nav::Down, 1.0) == Nav::Down);
    CHECK(!repeater.update(Nav::Down, 1.2));
    CHECK(repeater.update(Nav::Down, 1.36) == Nav::Down);
    CHECK(!repeater.update(Nav::Down, 1.40));
    CHECK(repeater.update(Nav::Down, 1.45) == Nav::Down);
    CHECK(!repeater.update(std::nullopt, 1.5));
    CHECK(repeater.update(Nav::Up, 1.6) == Nav::Up);
}

static void selectDoesNotRepeat()
{
    Repeater repeater;
    CHECK(repeater.update(Nav::Select, 0.0) == Nav::Select);
    CHECK(!repeater.update(Nav::Select, 5.0));
}

static void layoutAnchoring()
{
    // 16:9: the screen's height less a 24-pixel margin, 1.55 times as wide, centered.
    // A larger text size: the same frame, drawn larger; the grid's columns fewer as the text grows.
    const Frame zoomed = frameFor(1920.0f, 1080.0f, 1.5f), plain = frameFor(1920.0f, 1080.0f);
    CHECK(zoomed.width == plain.width && zoomed.height == plain.height && zoomed.scale == plain.scale * 1.5f);
    CHECK(gridColumns(1.0f) == 5 && gridColumns(1.15f) == 4 && gridColumns(1.3f) == 4 && gridColumns(1.5f) == 3);
    const Frame full = frameFor(1920.0f, 1080.0f);
    CHECK(near(full.scale, 1.0f) && near(full.y, 24.0f) && near(full.height, 1032.0f));
    CHECK(near(full.width, 1032.0f * kFrameAspect) && near(full.x, (1920.0f - full.width) / 2.0f));

    // Ultrawide: the same shape, centered, the margin scaled with the height.
    const Frame wide = frameFor(5120.0f, 1440.0f);
    CHECK(near(wide.scale, 1440.0f / 1080.0f) && near(wide.y, 32.0f) && near(wide.width, (1440.0f - 64.0f) * kFrameAspect));
    CHECK(near(wide.x, (5120.0f - wide.width) / 2.0f));

    // Narrower (4:3): the same shape as wide as the screen allows, the text scaled with it, centered vertically.
    const Frame narrow = frameFor(1024.0f, 768.0f);
    CHECK(near(narrow.scale, 1024.0f / (1080.0f * kFrameAspect)) && near(narrow.width, narrow.height * kFrameAspect));
    CHECK(narrow.width <= 1024.0f - narrow.scale * 48.0f + 0.5f && near(narrow.y, (768.0f - narrow.height) / 2.0f));
}

static void itemGrid()
{
    Menu menu("Pausewand");
    std::vector<std::size_t> ran;
    int ranQuantity = 0, fills = 0;
    bool potionsTwice = false; // the second fill adds a tile, as the items carried change
    menu.root().grid("Add items", "Add", [&](Page& page) {
        ++fills;
        page.tile({"Potion de soin", "Potions"});
        page.tile({"Épée", "Weapons"});
        page.describe("A sharp blade."); // after a tile: its description
        page.tile({"Clé", "Quest", "", "QUEST", true});
        if (potionsTwice)
            page.tile({"Potion de nuit", "Potions"});
        page.tile({"Potion de feu", "Potions"});
        for (int i = 0; i < 6; ++i)
            page.tile({"Bois " + std::to_string(i), "Wood"});
    }, [&](const std::vector<std::size_t>& tiles, int quantity) {
        ran = tiles;
        ranQuantity = quantity;
    });
    menu.toggleOpen();
    CHECK(menu.play("s") == '\0');
    const Page& grid = menu.current();
    CHECK(grid.isGrid() && grid.verb() == "Add" && fills == 1);
    CHECK(grid.visible().size() == 10 && grid.groups().size() == 5 && grid.groups()[1].first == "Potions" && grid.groups()[1].second == 2);
    CHECK(grid.tiles()[1].description == "A sharp blade." && grid.tiles()[0].description.empty());
    CHECK(grid.shown().empty()); // just opened: nothing was on screen before this fill

    // Five columns: down from the first tile is the sixth; two full rows, so down stops there.
    CHECK(menu.play("d") == '\0' && grid.selected() == 5);
    CHECK(menu.play("d") == '\0' && grid.selected() == 5);
    CHECK(menu.play("uuu") == '\0' && grid.selected() == 0);

    // Search, accents folded; Erase drops a letter, Back clears the search before leaving.
    CHECK(menu.play("/EPE/") == '\0' && grid.visible().size() == 1 && grid.focused()->title == "Épée");
    CHECK(menu.play("e") == '\0' && grid.search() == "EP" && grid.visible().size() == 1);
    CHECK(menu.play("b") == '\0' && grid.search().empty() && menu.path().size() == 2);

    // Groups: next is Potions; quantity steps and stops at its ends.
    CHECK(menu.play("n") == '\0' && grid.visible().size() == 2 && grid.focused()->title == "Potion de soin");
    CHECK(menu.play("++++") == '\0' && grid.quantity() == 10);
    CHECK(menu.play("------") == '\0' && grid.quantity() == 1);
    CHECK(menu.play("+") == '\0' && grid.quantity() == 2);

    // Enter alone acts on the focused tile, by fill index.
    CHECK(menu.play("s") == '\0' && ran == std::vector<std::size_t>{0} && ranQuantity == 2);
    // Checked tiles instead, then the checks are cleared; a locked tile is never checked.
    CHECK(menu.play("crc") == '\0' && grid.checks().size() == 2);
    CHECK(menu.play("s") == '\0' && ran == (std::vector<std::size_t>{0, 3}) && grid.checks().empty());
    CHECK(menu.play("nn") =='\0' && grid.groups()[grid.group()].first == "Quest" && grid.focused()->locked);
    ran.clear();
    CHECK(menu.play("cs") == '\0' && grid.checks().empty() && ran.empty());

    // Refill keeps the group, the focus and the checks by content, though indices moved.
    CHECK(menu.play("nnnnrc") =='\0' && grid.groups()[grid.group()].first == "Potions" && grid.focused()->title == "Potion de feu");
    potionsTwice = true;
    grid.firstShown(1); // the second potion is the first tile on screen
    menu.refill();
    CHECK(std::ranges::equal(grid.shown(), std::vector<std::size_t>{3})); // by its index before this fill
    CHECK(fills == 2 && grid.groups()[grid.group()].first == "Potions" && grid.visible().size() == 3);
    CHECK(grid.focused()->title == "Potion de feu" && grid.checks().size() == 1 && grid.tiles()[grid.checks()[0]].title == "Potion de feu");

    // Reopened: search and checks start over.
    CHECK(menu.play("/x/bbs") == '\0' && fills == 3 && grid.search().empty() && grid.checks().empty());

    // Clicks: a group, a tile checks, a right click only focuses, a quantity, the command.
    menu.click(Spot::Group, 2, false); // Recent, the tiles acted on, comes after All
    CHECK(grid.groups()[grid.group()].first == "Potions" && grid.visible().size() == 3);
    menu.click(Spot::Tile, 1, false);
    menu.click(Spot::Tile, 2, true);
    CHECK(grid.checks().size() == 1 && grid.selected() == 2);
    menu.click(Spot::Quantity, 4, false);
    menu.click(Spot::Command, 0, false);
    CHECK(ran.size() == 1 && grid.tiles()[ran[0]].title == "Potion de nuit" && ranQuantity == 10);
    // A section opens it from anywhere; Close closes the menu.
    menu.click(Spot::Section, 0, false);
    CHECK(menu.path().size() == 2 && fills == 4);
    menu.click(Spot::Close, 0, false);
    CHECK(!menu.isOpen());
    menu.toggleOpen();

    // A second command, on Delete or the second button; without one, Delete does nothing.
    std::vector<std::size_t> removed;
    int removedQuantity = 0;
    Page& carried = menu.root().grid("Inventory", "Add", [](Page& page) {
        page.tile({"Potion de soin", "Potions", "x 5"});
        page.tile({"Épée", "Weapons", "x 1"});
    }, [&](const std::vector<std::size_t>& tiles, int quantity) { ran = tiles; ranQuantity = quantity; });
    carried.alternate("Remove", [&](const std::vector<std::size_t>& tiles, int quantity) { removed = tiles; removedQuantity = quantity; });
    ran.clear();
    CHECK(menu.play("a") == '\0' && removed.empty() && ran.empty()); // the first grid has none
    menu.click(Spot::Section, 1, false); // root: Add items, then this one
    CHECK(&menu.current() == &carried && carried.alternateVerb() == "Remove");
    CHECK(menu.play("ra") == '\0' && removed == std::vector<std::size_t>{1} && ran.empty());
    menu.click(Spot::Command, 0, false);
    CHECK(ran == std::vector<std::size_t>{1} && removed.size() == 1);
    menu.click(Spot::Tile, 0, false);
    menu.click(Spot::Command, 1, false);
    CHECK(removed == std::vector<std::size_t>{0} && removedQuantity == carried.quantity());

    CHECK(folded("ÉCAILLE Àbc") == "ecaille abc");
    CHECK(displayName("CraftingIngredients") == "Crafting ingredients" && displayName("OtherItems") == "Other items");
    CHECK(displayName("Junk_NPC") == "Junk NPC" && displayName("NPCItems") == "NPC items" && displayName("Rank2_NPC") == "Rank2 NPC");
    CHECK(displayName("Potion") == "Potion" && displayName("lightSource") == "Light source" && displayName("__") == "");
    CHECK(menu.play("/unterminated") == '/');
}

static void themeParsing()
{
    std::string error;
    const auto theme = parseTheme("# My Game\nname Night market\naccent #E0B25C\npanel #12100EE6\nradius.card 4\n"
                                  "font.display fonts/Display-600.ttf\ndisplay.case upper\ndisplay.tracking 0.12\n"
                                  "title.gradient #FFF8EE #C9B79C\nmotif diamond\nartwork MyGame-art.png\nlogo MyGame-logo.png\n", error);
    CHECK(theme && error.empty());
    CHECK(theme && theme->artwork == "MyGame-art.png" && theme->logo == "MyGame-logo.png"); // image files, beside the fonts
    // Packed as ImGui does: red in the low byte, alpha in the high byte.
    CHECK(theme && theme->accent == (0xE0u | 0xB2u << 8 | 0x5Cu << 16 | 0xFFu << 24));
    CHECK(theme && theme->panel == (0x12u | 0x10u << 8 | 0x0Eu << 16 | 0xE6u << 24));
    CHECK(theme && theme->name == "Night market" && theme->radiusCard == 4.0f && theme->displayFont == "fonts/Display-600.ttf");
    CHECK(theme && theme->displayUpper && theme->displayTracking == 0.12f && theme->motif == Motif::Diamond);
    CHECK(theme && theme->titleTop && *theme->titleBottom == (0xC9u | 0xB7u << 8 | 0x9Cu << 16 | 0xFFu << 24));
    // Keys left out keep the menu's own look.
    CHECK(theme && theme->text == defaultTheme().text && theme->radiusTile == defaultTheme().radiusTile && defaultTheme().artwork.empty());

    CHECK(!parseTheme("accent #F8B36\n", error) && error == "line 1: accent takes a color, #RRGGBB or #RRGGBBAA");
    CHECK(!parseTheme("\nsparkle on\n", error) && error == "line 2: sparkle is not a theme key");
    CHECK(!parseTheme("motif star\n", error) && error.starts_with("line 1: motif is"));
    CHECK(!parseTheme("radius.card -2\n", error) && error.starts_with("line 1: radius.card"));

    // The background's and the focus's effects: off by default, each read with its optional size.
    const Theme plain = defaultTheme();
    CHECK(!plain.panelTop && plain.backdrop.empty() && plain.vignette == 0 && plain.scanlines == 0 && plain.shadow == 0 &&
          plain.focusStyle == FocusStyle::Outline && plain.focusPulse == 0.0f);
    const auto effects = parseTheme("panel.gradient #101010 #000000E0\nbackdrop art.jpg\nbackdrop.opacity 0.3\nbackdrop.fit right\n"
                                    "ornament corner.png\nornament.size 48\nbrand icon.png\nvignette #00000080\nscanlines #FFFFFF10 4\n"
                                    "frame.inner #C8A371 8\nshadow #00000099\ntitle.glow #FF7A2E40\nfocus.style bracket\nfocus.pulse 2\n", error);
    CHECK(effects && effects->panelTop == 0xFF101010u && effects->panelBottom == 0xE0000000u && effects->backdrop == "art.jpg" &&
          effects->backdropOpacity == 0.3f && effects->backdropFit == BackdropFit::Right && effects->ornament == "corner.png" && effects->brand == "icon.png" &&
          effects->ornamentSize == 48.0f && effects->vignette == 0x80000000u && effects->scanlineSpacing == 4.0f &&
          effects->frameInset == 8.0f && effects->shadow == 0x99000000u && effects->shadowSize == plain.shadowSize &&
          effects->titleGlow != 0 && effects->focusStyle == FocusStyle::Bracket && effects->focusPulse == 2.0f);
    CHECK(!parseTheme("backdrop.opacity 1.5\n", error) && error.starts_with("line 1: backdrop.opacity"));
    CHECK(!parseTheme("backdrop.fit stretch\n", error) && error.starts_with("line 1: backdrop.fit is"));
    CHECK(!parseTheme("focus.style glow\n", error) && error.starts_with("line 1: focus.style is"));
    // Section headings: today's card by default, their colors following the theme's (none set: card, title, accent, muted).
    CHECK(plain.sectionStyle == SectionStyle::Card && plain.sectionMarker == SectionMarker::None && !plain.sectionFill &&
          !plain.sectionText && !plain.sectionAccent && !plain.sectionCount);
    const auto sections = parseTheme("section.style tab\nsection.marker diamond\nsection.fill #FCEE0A\nsection.text #0B0C10\n"
                                     "section.accent #C0262D\nsection.count #5EF6FF\n", error);
    CHECK(sections && sections->sectionStyle == SectionStyle::Tab && sections->sectionMarker == SectionMarker::Diamond &&
          sections->sectionFill == (0xFCu | 0xEEu << 8 | 0x0Au << 16 | 0xFFu << 24) && sections->sectionText &&
          sections->sectionAccent && sections->sectionCount == (0x5Eu | 0xF6u << 8 | 0xFFu << 16 | 0xFFu << 24));
    for (const char* style : {"card", "band", "rule", "plate"})
        CHECK(parseTheme(std::format("section.style {}\n", style), error));
    for (const char* marker : {"none", "bar", "ring", "square"})
        CHECK(parseTheme(std::format("section.marker {}\n", marker), error));
    CHECK(!parseTheme("section.style ribbon\n", error) && error == "line 1: section.style is card, band, rule, tab or plate");
    CHECK(!parseTheme("section.marker star\n", error) && error.starts_with("line 1: section.marker is"));
    CHECK(sections && !sections->sectionMarkerColor); // the marker in section.accent
    const auto red = parseTheme("section.marker diamond #C0262D\n", error);
    CHECK(red && red->sectionMarkerColor == (0xC0u | 0x26u << 8 | 0x2Du << 16 | 0xFFu << 24));
    CHECK(!parseTheme("section.marker diamond red\n", error) && error.starts_with("line 1: section.marker is"));
    CHECK(!parseTheme("section.fill #12345\n", error) && error == "line 1: section.fill takes a color, #RRGGBB or #RRGGBBAA");
    CHECK(!parseTheme("section.text gold\n", error) && error.starts_with("line 1: section.text takes a color"));
    CHECK(!parseTheme("scanlines #FFFFFF10 40\n", error) && error.starts_with("line 1: scanlines takes"));
    CHECK(!parseTheme("panel.gradient #101010\n", error) && error.starts_with("line 1: panel.gradient takes two colors"));
    CHECK(!parseTheme("focus.pulse 30\n", error) && error.starts_with("line 1: focus.pulse"));
    CHECK(!parseTheme("focus.pulse 0.1\n", error) && error.starts_with("line 1: focus.pulse")); // a flicker
    CHECK(parseTheme("focus.pulse 0\n", error));
    CHECK(!parseTheme("ornament.size 4\n", error) && error.starts_with("line 1: ornament.size"));
    CHECK(!parseTheme("shadow #00000099 0\n", error) && error.starts_with("line 1: shadow takes"));
    CHECK(!parseTheme("frame.inner C8A371 6\n", error) && error.starts_with("line 1: frame.inner takes")); // no #
    CHECK(!parseTheme("title.gradient #FFFFFF\n", error) && error.starts_with("line 1: title.gradient"));
    CHECK(!parseTheme("name\n", error) && error == "line 1: name needs a value");
}

static void sealedPacks()
{
    std::string error;
    const auto keys = pack::newKeys(error);
    CHECK(keys && keys->privateKey.size() > keys->publicKey.size());
    if (!keys)
        return;
    const pack::Files files{{"manifest", "game My Game\nexe MyGame-Win64-Shipping.exe\n"}, {"theme", "accent #F8B36F\n"}, {"empty", ""}};
    const pack::Bytes sealed = pack::seal(files, keys->secret, keys->privateKey, error);
    CHECK(!sealed.empty() && error.empty());

    // Opened with its keys: the same files. The manifest is not readable in the pack itself.
    const auto opened = pack::open(sealed, keys->secret, keys->publicKey, error);
    CHECK(opened && *opened == files && pack::find(*opened, "theme") && *pack::find(*opened, "theme") == "accent #F8B36F\n");
    CHECK(std::search(sealed.begin(), sealed.end(), std::begin("My Game"), std::end("My Game") - 1) == sealed.end());
    auto wiped = *opened;
    pack::wipe(wiped);
    CHECK(wiped.size() == files.size() && wiped[0].second.size() == files[0].second.size() && std::ranges::all_of(wiped, [](const auto& file) {
        return std::ranges::all_of(file.second, [](char c) { return c == 0; });
    }));

    // One byte changed anywhere: refused, by the signature.
    for (const std::size_t at : {std::size_t{5}, std::size_t{12}, sealed.size() / 2, sealed.size() - 1}) {
        pack::Bytes modified = sealed;
        modified[at] ^= 0x40;
        CHECK(!pack::open(modified, keys->secret, keys->publicKey, error));
    }
    // Other keys: refused, by the signature or by the encryption.
    const auto other = pack::newKeys(error);
    CHECK(other && !pack::open(sealed, keys->secret, other->publicKey, error) && error.starts_with("signature"));
    CHECK(other && !pack::open(sealed, other->secret, keys->publicKey, error) && error.starts_with(pack::kCannotDecrypt));
    // A key per menu version: a pack sealed for 0.7.1 opens with 0.7.1's key only, not 0.7.2's nor the plain secret.
    const auto v071 = pack::versionSecret(keys->secret, "0.7.1"), v072 = pack::versionSecret(keys->secret, "0.7.2");
    CHECK(v071 && v072 && *v071 != *v072 && *v071 != keys->secret && pack::versionSecret(keys->secret, "0.7.1") == v071 &&
          !pack::versionSecret(keys->secret, ""));
    if (v071 && v072) {
        const pack::Bytes forVersion = pack::seal(files, *v071, keys->privateKey, error);
        CHECK(pack::open(forVersion, *v071, keys->publicKey, error));
        CHECK(!pack::open(forVersion, *v072, keys->publicKey, error) && error.starts_with(pack::kCannotDecrypt));
        CHECK(!pack::open(forVersion, keys->secret, keys->publicKey, error));
    }
    // Not a pack, truncated.
    CHECK(!pack::open(pack::Bytes{'g', 'a', 'm', 'e'}, keys->secret, keys->publicKey, error) && error == "not a pack");
    CHECK(!pack::open(std::span(sealed).first(sealed.size() - 1), keys->secret, keys->publicKey, error));
}

static void keptSettings()
{
    bool god = false, stamina = true;
    float speed = 1.0f;
    int weather = 1;
    Menu menu("Pausewand");
    Page& player = menu.page("Player");
    player.toggle("Infinite health", &god);
    player.toggle("Infinite stamina", &stamina);
    Page& world = menu.page("World");
    world.slider("Game speed", &speed, 0.25f, 2.0f, 0.25f);
    world.choice("Weather", &weather, {"Clear", "Rain", "Snow"});
    world.page("Sky").toggle("Stars", &god);
    menu.root().dynamic("Letters", [](Page& page) { page.toggle("not kept", nullptr); });
    menu.root().grid("Add items", "Add", [](Page&) {}, [](const std::vector<std::size_t>&, int) {});

    god = true;
    speed = 1.5f;
    weather = 2;
    menu.toggleOpen();
    menu.play("ddds++++x"); // Add items, quantity 10
    const std::string saved = menu.settings();
    CHECK(saved == "Add items/#quantity\t10\nPlayer/Infinite health\ton\nPlayer/Infinite stamina\ton\n"
                   "World/Game speed\t1.5\nWorld/Sky/Stars\ton\nWorld/Weather\tSnow\n");

    // Another session: the menu as the modules make it, then the saved values put back.
    bool god2 = false, stamina2 = false;
    float speed2 = 1.0f;
    int weather2 = 0;
    Menu again("Pausewand");
    again.page("Player").toggle("Infinite health", &god2);
    again.page("Player").toggle("Infinite stamina", &stamina2);
    Page& world2 = again.page("World");
    world2.slider("Game speed", &speed2, 0.25f, 1.25f, 0.25f); // its maximum lowered since
    world2.choice("Weather", &weather2, {"Snow", "Clear"});      // options reordered, Rain gone
    Page& grid2 = again.root().grid("Add items", "Add", [](Page&) {}, [](const std::vector<std::size_t>&, int) {});
    CHECK(again.applySettings(saved + "Gone/Row\ton\nbroken line\n") == 5);
    CHECK(god2 && stamina2 && speed2 == 1.25f && weather2 == 0 && grid2.quantity() == 10);
    CHECK(again.applySettings("Player/Infinite health\tmaybe\n") == 0 && god2);

    // A row that changed name takes what was kept under the old one; a menu that has the old name keeps it.
    bool hidden = false, sneaking = false;
    Menu renamed("Pausewand"), both("Pausewand");
    renamed.page("Player").toggle("Invisibility", &hidden);
    both.page("Player").toggle("Invisibility", &hidden);
    both.page("Player").toggle("Stealth", &sneaking);
    const std::string old = "Player/Stealth\ton\nPlayer/Stealth#pinned\ton\nPlayer/Stealthier\t×2\nWorld/Stealth\ton\n";
    CHECK(renamed.renamedSettings(old) == "Player/Invisibility\ton\nPlayer/Invisibility#pinned\ton\nPlayer/Stealthier\t×2\nWorld/Stealth\ton\n");
    CHECK(renamed.renamedSettings("Player/Invisibility\toff\nPlayer/Stealth\ton\n") == "Player/Invisibility\toff\n");
    CHECK(both.renamedSettings(old) == old && renamed.applySettings(renamed.renamedSettings(old)) == 2 && hidden);
    // One that went to a page of its own, its shortcut with it; a game that keeps it in place keeps its lines.
    bool loots = false;
    Menu moved("Pausewand"), stayed("Pausewand");
    moved.page("Auto loot").toggle("Auto loot", &loots);
    stayed.page("Player").toggle("Auto loot", &loots);
    const std::string before = "Player/Auto loot\ton\nPlayer/Auto loot#shortcut\t72\n";
    CHECK(moved.renamedSettings(before) == "Auto loot/Auto loot\ton\nAuto loot/Auto loot#shortcut\t72\n");
    CHECK(stayed.renamedSettings(before) == before);
}

static void writings()
{
    CHECK(upperCase("Ennemis blessés à 50 %", "fr") == "ENNEMIS BLESSÉS À 50 %" && upperCase("Nepřátelé", "cs") == "NEPŘÁTELÉ");
    CHECK(upperCase("izin ışık", "tr") == "İZİN IŞIK" && upperCase("izin", "en") == "IZIN" && upperCase("Враги", "ru") == "ВРАГИ");
    CHECK(folded("Řeka ŁÓDŹ Đ") == "reka lodz d" && folded("Işık") == "isik" && folded("Vũ khí") == "vu khi" && folded("ВРАГ") == folded("враг"));
    CHECK(folded("İksir") == "iksir" && folded("\uFEA3\uFEA0\uFEAE") == "حجر"); // a text already in its joined forms is found too
    CHECK(initialOf("Česká") == "C" && initialOf("Łódź") == "L" && initialOf("İksir") == "I");

    // Arabic: joined forms, from right to left; numbers and Latin words in their own order; lines apart.
    CHECK(!hasArabic("Žlutý กข 物") && visualOrder("Žlutý (1)") == "Žlutý (1)");
    CHECK(!hasArabic("\u2764\uFE0F \uFE30") && hasArabic("\uFEFB")); // an emoji's variation sign, a Chinese one: near its joined forms
    CHECK(visualOrder("سلام") == "\uFEE1\uFEFC\uFEB3"); // seen starting, lam and alef one sign joined to it, meem alone
    CHECK(visualOrder("دَرْ") == "\uFEAD\uFEA9");        // vowel marks left out; dal does not join what follows
    CHECK(visualOrder("در F8 (50%)") == "F8 (50%) \uFEAD\uFEA9" && visualOrder("در (50%)") == "(50%) \uFEAD\uFEA9");
    CHECK(visualOrder("در 1.5 / 20") == "20 / 1.5 \uFEAD\uFEA9");
    CHECK(visualOrder("Map: در 12") == "12 \uFEAD\uFEA9 :Map" && visualOrder("Enter در") == "\uFEAD\uFEA9 Enter"); // whatever its first word
    CHECK(visualOrder("در\nدر") == "\uFEAD\uFEA9\n\uFEAD\uFEA9");
    CHECK(visualOrder("در \U0001F600") == "\U0001F600 \uFEAD\uFEA9"); // two units of one character
}

static void languagesAndTranslations()
{
    CHECK(checkTranslations().empty());
    CHECK(languages().size() == 20 && std::string_view(languages()[0].code) == "en");

    setLanguage("fr-FR");
    CHECK(std::string_view(language()) == "fr" && std::string_view(tr("Add items")) == "Ajouter des objets");
    CHECK(trf("Items: {}", 22) == "Objets : 22" && trf("Loading pictures {}/{}", 3, 22) == "Chargement des images 3/22");
    CHECK(std::string_view(tr("Not in the table")) == "Not in the table");
    setLanguage("zh-CN");
    CHECK(std::string_view(language()) == "zh" && std::string_view(tr("Inventory")) == "物品栏");
    setLanguage("ru");
    CHECK(trf("Removed {}", "Зелье") == "Убрано: Зелье");
    // English shows the key, or a game's English wording when its key is a name of the game's ("TestWeight"): its .lang's
    // "en" line.
    addTranslations("Infinite TestWeight\n  en Unlimited test weight\n  fr Poids de test illimité\n");
    setLanguage("en");
    CHECK(std::string_view(tr("Add items")) == "Add items" && std::string_view(tr("Infinite TestWeight")) == "Unlimited test weight");
    // A translation left out falls back to English.
    setLanguage("pl");
    CHECK(std::string_view(tr("Enter")) == "Enter");
    setLanguage("xx");
    CHECK(std::string_view(language()) == "en");
    // One Portuguese and one Spanish for every country; two Chinese writings.
    for (const auto& [tag, code] : {std::pair{"pt-BR", "pt"}, {"pt-PT", "pt"}, {"es-MX", "es"}, {"sr-Cyrl-RS", "sr"}, {"zh-Hans-CN", "zh"}, {"zh-SG", "zh"},
                                    {"zh-TW", "zh-Hant"}, {"zh-HK", "zh-Hant"}, {"zh-Hant-TW", "zh-Hant"}}) {
        setLanguage(tag);
        CHECK(std::string_view(language()) == code);
    }
    setLanguage("en");

    // A text made with later() follows a change of language: translated when shown, its values too when they can be.
    const std::string keeps = later("Keeps {} at its maximum.", "Health");
    const std::string count = later("Saved positions: {}", 3);
    CHECK(shown(keeps) == "Keeps Health at its maximum." && shown(count) == "Saved positions: 3");
    setLanguage("fr");
    CHECK(shown(keeps) == "Garde « Santé » au maximum." && shown(count) == "Positions enregistrées : 3");
    CHECK(shown("Add items") == "Ajouter des objets" && shown(later("{}: what the character controlled keeps", "Some Game")).starts_with("Some Game"));
    setLanguage("en");

    // A module reads the host's language.
    setLanguageSource([] { return "ja"; });
    CHECK(std::string_view(tr("Remove")) == "削除");
    setLanguageSource(nullptr);
    CHECK(std::string_view(tr("Remove")) == "Remove");

    // A game's own texts, from its translations file: added after the menu's, whose own translation comes first.
    std::string problems;
    const std::size_t added = addTranslations("# a game's words\n"
                                              "Reveal the codex\n"
                                              "  fr Révéler le codex\n"
                                              "  de Kodex aufdecken\n"
                                              "\n"
                                              "Bolts: {}\n"
                                              "  fr Carreaux : {}\n"
                                              "  it Dardi\n"            // its {} place lost: refused
                                              "Two lines\n"
                                              "  fr Deux\\nlignes\n"
                                              "Remove\n"
                                              "  fr Ôter\n"            // the menu's own word: its translation stays
                                              "  xx Nothing\n",       // no such language: refused
                                              &problems);
    // Counted: the texts shown translated ("Remove" is the menu's own).
    CHECK(added == 3 && problems.find("line 8") != std::string::npos && problems.find("line 13") != std::string::npos);
    CHECK(problems.find('\n') == std::string::npos); // one log line
    setLanguage("fr");
    CHECK(std::string_view(tr("Reveal the codex")) == "Révéler le codex" && trf("Bolts: {}", 12) == "Carreaux : 12");
    CHECK(std::string_view(tr("Two lines")) == "Deux\nlignes" && std::string_view(tr("Remove")) == "Retirer");
    setLanguage("it");
    CHECK(std::string_view(tr("Bolts: {}")) == "Bolts: {}" && std::string_view(tr("Reveal the codex")) == "Reveal the codex");
    setLanguage("en");
    // A byte order mark (Notepad) is not part of the first text; a brace outside a {} pair is refused (trf would throw).
    problems.clear();
    CHECK(addTranslations("\xEF\xBB\xBF" "First text\n  fr Premier texte\nBolts left: {}\n  fr Carreaux {} (max {)\n"
                          "Odd {0}\n  fr Bizarre {0}\n", &problems) == 1);
    CHECK(problems.find("line 4") != std::string::npos && problems.find("Odd {0}") != std::string::npos);
    setLanguage("fr");
    CHECK(std::string_view(tr("First text")) == "Premier texte" && trf("Bolts left: {}", 3) == "Bolts left: 3");
    setLanguage("en");
}

static void rowDescriptionsAndPageLook()
{
    Menu menu("Pausewand");
    bool on = false;
    Page& player = menu.page("Player");
    player.decorate("player", "Survival and movement");
    player.describe("ignored: no row yet");
    player.toggle("Infinite Health", &on);
    player.describe("Keeps health at its maximum.");
    CHECK(player.icon() == "player" && player.subtitle() == "Survival and movement");
    CHECK(player.rows().size() == 1 && player.rows()[0].description == "Keeps health at its maximum.");

    // Right opens a page, as Enter does: from the sections on the left to the page in the middle.
    menu.toggleOpen();
    menu.handle(Nav::Right);
    CHECK(menu.path().size() == 2 && &menu.current() == &player);
}

static void visibleRowWindow()
{
    CHECK(firstVisible(0, 5, 12) == 0);
    CHECK(firstVisible(4, 5, 12) == 0);
    CHECK(firstVisible(0, 40, 12) == 0);
    CHECK(firstVisible(20, 40, 12) == 14);
    CHECK(firstVisible(39, 40, 12) == 28);

    // Index letters of long lists: capitals, French accents dropped, "#" otherwise.
    CHECK(initialOf("aconit") == "A" && initialOf("Bouclier") == "B");
    CHECK(initialOf("\xC3\x89""caille de dragon") == "E" && initialOf("\xC3\xA9p\xC3\xA9""e") == "E"); // Écaille, épée
    CHECK(initialOf("\xC3\x80 la carte") == "A" && initialOf("\xC3\xA7""a") == "C" && initialOf("\xC3\xB4") == "O");
    CHECK(initialOf("2 pommes") == "#" && initialOf("") == "#" && initialOf("\xD0\x90") == "#"); // Cyrillic A
}

static void playScript()
{
    Menu menu("Root");
    bool a = false;
    menu.page("Page").toggle("A", &a);
    menu.toggleOpen();
    CHECK(menu.play("ss") == '\0');
    CHECK(a);
    CHECK(menu.play("bz") == 'z');
    CHECK(menu.path().size() == 1);
    CHECK(menu.play("x") == '\0' && !menu.isOpen());
}

static void memoryScan()
{
    const auto f = [](float value) { return std::bit_cast<std::uint32_t>(value); };
    // Four floats: 100 -> 90 (decreased), 5 -> 5 (unchanged), 1 -> 2 (increased), 7 -> 7 (unchanged, but already ruled out).
    std::vector<std::uint32_t> before{f(100.0f), f(5.0f), f(1.0f), f(7.0f)};
    const std::vector<std::uint32_t> now{f(90.0f), f(5.0f), f(2.0f), f(7.0f)};
    std::vector<std::uint64_t> alive{0b0111};
    CHECK(filterWords(before, now, alive, ValueType::Float, Change::Decreased) == 1);
    CHECK(alive[0] == 0b0001);
    CHECK(before == now);

    std::vector<std::uint64_t> all{0b1111};
    std::vector<std::uint32_t> again{f(100.0f), f(5.0f), f(1.0f), f(7.0f)};
    CHECK(filterWords(again, now, all, ValueType::Float, Change::Unchanged) == 2);
    CHECK(all[0] == 0b1010);

    // As a signed integer, -1 is less than 0; read as a float, it would be a NaN.
    std::vector<std::uint32_t> ints{0u};
    const std::vector<std::uint32_t> lower{0xFFFFFFFFu};
    std::vector<std::uint64_t> one{1};
    CHECK(filterWords(ints, lower, one, ValueType::Int32, Change::Decreased) == 1);

    // A block of more than 64 words: bit 70 is in the second mask word.
    std::vector<std::uint32_t> big(80, 0u);
    std::vector<std::uint32_t> changed(80, 0u);
    changed[70] = 3;
    std::vector<std::uint64_t> mask{~std::uint64_t{0}, (std::uint64_t{1} << 16) - 1};
    CHECK(filterWords(big, changed, mask, ValueType::Int32, Change::Changed) == 1);
    CHECK(mask[0] == 0 && mask[1] == (std::uint64_t{1} << 6));

    // Equal: exact for integers, within 1 for floats (87.4 shown as 87).
    const std::vector<std::uint32_t> gold250{250u, 251u};
    std::vector<std::uint32_t> gold2(2, 0u);
    std::vector<std::uint64_t> both{0b11};
    CHECK(filterWords(gold2, gold250, both, ValueType::Int32, Change::Equal, 250u) == 1);
    CHECK(both[0] == 0b01);
    std::vector<std::uint32_t> hp(3, 0u);
    const std::vector<std::uint32_t> hpNow{f(87.4f), f(88.2f), f(86.5f)};
    std::vector<std::uint64_t> three{0b111};
    CHECK(filterWords(hp, hpNow, three, ValueType::Float, Change::Equal, f(87.0f)) == 2);
    CHECK(three[0] == 0b101);
}

static void pixelConversion()
{
    std::uint8_t out[12] = {};
    // SDR: RGBA swapped to BGRA, alpha forced opaque.
    const std::uint8_t rgba[] = {10, 20, 30, 0};
    toBgra8(rgba, PixelLayout::Rgba8, PixelEncoding::Srgb, 203.0f, 1, 1, out);
    CHECK(out[0] == 30 && out[1] == 20 && out[2] == 10 && out[3] == 255);

    // HDR10: PQ code 0 is black, paper white (203 nits = code 595) is white, gray stays gray.
    const auto packed = [](std::uint32_t r, std::uint32_t g, std::uint32_t b) { return r | g << 10 | b << 20 | 3u << 30; };
    const std::uint32_t hdr[] = {packed(0, 0, 0), packed(595, 595, 595), packed(450, 450, 450)};
    toBgra8(reinterpret_cast<const std::uint8_t*>(hdr), PixelLayout::Rgb10a2, PixelEncoding::Pq, 203.0f, 3, 1, out);
    CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0);
    CHECK(out[4] >= 254 && out[5] >= 254 && out[6] >= 254);
    CHECK(out[8] > 60 && out[8] < 200 && std::abs(out[8] - out[9]) <= 1 && std::abs(out[9] - out[10]) <= 1);

    // Every second pixel: the third source pixel lands in the second output pixel.
    toBgra8(reinterpret_cast<const std::uint8_t*>(hdr), PixelLayout::Rgb10a2, PixelEncoding::Pq, 203.0f, 2, 2, out);
    CHECK(out[4] > 60 && out[4] < 200);

    // scRGB halves: 0 is black, 203/80 (paper white) is white; red stays red. Halves 0x4113 = 2.537, 0x3C00 = 1.0.
    const std::uint16_t fp16[] = {0, 0, 0, 0x3C00, 0x4113, 0x4113, 0x4113, 0x3C00, 0x3C00, 0, 0, 0x3C00};
    toBgra8(reinterpret_cast<const std::uint8_t*>(fp16), PixelLayout::Rgba16f, PixelEncoding::ScRgb, 203.0f, 3, 1, out);
    CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 255);
    CHECK(out[4] >= 254 && out[5] >= 254 && out[6] >= 254);
    CHECK(out[10] > 150 && out[8] == 0 && out[9] == 0);
}

// A fake Unreal 5.5 memory: name pool, object array, classes with fields, one instance.
static void unrealReflection()
{
    std::map<std::uintptr_t, std::vector<std::uint8_t>> memory;
    const auto put = [&](std::uintptr_t address, const void* data, std::size_t size) {
        auto& block = memory[address & ~std::uintptr_t{0xFFFF}];
        block.resize(0x10000);
        std::memcpy(block.data() + (address & 0xFFFF), data, size);
    };
    const auto put64 = [&](std::uintptr_t address, std::uint64_t value) { put(address, &value, 8); };
    const auto put32 = [&](std::uintptr_t address, std::uint32_t value) { put(address, &value, 4); };
    const unreal::Read read = [&](std::uintptr_t address, void* out, std::size_t size) {
        const auto found = memory.find(address & ~std::uintptr_t{0xFFFF});
        if (found == memory.end() || (address & 0xFFFF) + size > 0x10000)
            return false;
        std::memcpy(out, found->second.data() + (address & 0xFFFF), size);
        return true;
    };

    // Names: block 0 at 0x100000, entries 2-byte aligned, index = offset / 2.
    std::uintptr_t cursor = 0x100000;
    const auto addName = [&](const std::string& text) {
        const auto index = static_cast<std::uint32_t>((cursor - 0x100000) / 2);
        const auto header = static_cast<std::uint16_t>(text.size() << 6);
        put(cursor, &header, 2);
        put(cursor + 2, text.data(), text.size());
        cursor += (2 + text.size() + 1) & ~std::uintptr_t{1};
        return index;
    };
    addName("None");
    const auto nClass = addName("Class"), nObject = addName("Object"), nActor = addName("Actor"), nStats = addName("Stats"),
               nStats0 = addName("Stats"), nObjectProperty = addName("ObjectProperty"), nStructProperty = addName("StructProperty"),
               nRoot = addName("RootComponent"), nHealth = addName("Health"), nStamina = addName("Stamina"),
               nController = addName("Controller"), nPlayerController = addName("PlayerController"), nPawn = addName("Pawn"),
               nHero = addName("Hero");
    (void)nStats0;
    // A wide name (bit 0 of its header): UTF-16, here "剑1" then U+1D11E (a surrogate pair), read as UTF-8.
    const auto nWide = static_cast<std::uint32_t>((cursor - 0x100000) / 2);
    {
        const char16_t wide[] = {0x5251, u'1', 0xD834, 0xDD1E};
        const auto header = static_cast<std::uint16_t>(std::size(wide) << 6 | 1);
        put(cursor, &header, 2);
        put(cursor + 2, wide, sizeof(wide));
        cursor += 2 + sizeof(wide);
    }

    // .data at 0x200000: a structure that also starts with the first name block (one block), one that starts with it
    // and goes on with pointers that are not blocks, then the FNamePool at +0x40 (lock, current block, cursor, blocks:
    // two), then FUObjectArray at +0x100. Only the last has all its blocks.
    put32(0x200008, 0);
    put32(0x20000C, 0x100);
    put64(0x200010, 0x100000);
    put32(0x200028, 2);
    put64(0x200030, 0x100000);
    put64(0x200038, 0x300000);
    put32(0x200048, 1);
    put32(0x20004C, static_cast<std::uint32_t>(cursor - 0x100000));
    put64(0x200050, 0x100000);
    put64(0x200058, 0x110000);
    const std::uintptr_t array = 0x200100;
    put64(array + 0x10, 0x300000); // chunk table
    put32(array + 0x20, 1000);     // max elements
    put32(array + 0x24, 10);       // elements
    put32(array + 0x28, 10);       // max chunks
    put32(array + 0x2C, 1);        // chunks
    put64(0x300000, 0x310000);     // chunk 0: items of 24 bytes

    // Objects 0x400000 + i * 0x100: index, class, name, outer. UStruct: Super at 0x40, ChildProperties at 0x50.
    const auto object = [&](std::uint32_t i, std::uintptr_t cls, std::uint32_t name, std::uint32_t number = 0) {
        const std::uintptr_t at = 0x400000 + i * 0x100;
        put64(0x310000 + i * 24, at);
        put32(at + 0x0C, i);
        put64(at + 0x10, cls);
        put32(at + 0x18, name);
        put32(at + 0x1C, number);
        return at;
    };
    const std::uintptr_t classClass = object(0, 0x400000, nClass);
    const std::uintptr_t objectClass = object(1, classClass, nObject);
    put32(objectClass + 0x58, 0x28); // UObjectBase's size and alignment, right after ChildProperties
    put32(objectClass + 0x5C, 8);
    const std::uintptr_t actorClass = object(2, classClass, nActor);
    const std::uintptr_t statsClass = object(3, classClass, nStats);
    const std::uintptr_t instance = object(4, statsClass, nStats, 1);
    put64(actorClass + 0x40, objectClass);
    put64(statsClass + 0x40, actorClass);
    // FFieldClass: its FName first. FField: class at 8, Next at 0x18, name at 0x20, offset at 0x44.
    put32(0x500000, nObjectProperty);
    put32(0x500100, nStructProperty);
    const auto field = [&](std::uintptr_t at, std::uintptr_t type, std::uint32_t name, std::int32_t offset, std::uintptr_t next) {
        put64(at + 0x08, type);
        put64(at + 0x18, next);
        put32(at + 0x20, name);
        put32(at + 0x44, static_cast<std::uint32_t>(offset));
        return at;
    };
    put64(actorClass + 0x50, field(0x600000, 0x500000, nRoot, 0x1B8, 0));
    put64(statsClass + 0x50, field(0x600100, 0x500100, nHealth, 0x40, field(0x600200, 0x500100, nStamina, 0x80, 0)));
    // A player controller whose Pawn is "Hero", and the stats owned by Hero.
    const std::uintptr_t controllerClass = object(5, classClass, nController);
    const std::uintptr_t playerControllerClass = object(6, classClass, nPlayerController);
    const std::uintptr_t controller = object(7, playerControllerClass, nPlayerController, 1);
    const std::uintptr_t hero = object(8, actorClass, nHero);
    const std::uintptr_t heroStats = object(9, statsClass, nStats, 2);
    put64(controllerClass + 0x40, actorClass);
    put64(playerControllerClass + 0x40, controllerClass);
    put64(controllerClass + 0x50, field(0x600300, 0x500000, nPawn, 0x2F8, 0));
    put64(controller + 0x2F8, hero);
    put64(heroStats + 0x20, hero);

    CHECK(unreal::findNamePool(read, 0x200000, 0x200400) == 0x200040);
    const unreal::ObjectArray found = unreal::findObjectArray(read, 0x200000, 0x200400);
    CHECK(found.chunks == array + 0x10 && found.count == array + 0x24 && found.stride == 24 && found.object == 0 && found.flags == 8);
    // Every chunk allocated at the start (10 of 10) for the objects of one; a number of chunks that is neither is refused.
    put32(array + 0x2C, 10);
    CHECK(unreal::findObjectArray(read, 0x200000, 0x200400).chunks == array + 0x10);
    put32(array + 0x2C, 5);
    CHECK(!unreal::findObjectArray(read, 0x200000, 0x200400).chunks);
    put32(array + 0x2C, 1);

    const unreal::Reader reader(read, 0x200040, found);
    CHECK(reader.name(nStamina) == "Stamina");
    {
        // Every name, in order, with its index; stopped when asked.
        std::vector<std::pair<std::uint32_t, std::string>> all;
        reader.forEachName([&](std::uint32_t index, const std::string& text) { all.emplace_back(index, text); return true; });
        CHECK(all.size() == 16 && all[0].second == "None" && all[0].first == 0 && all[1].second == "Class"); // the wide one last
        CHECK(all.back().first == nWide);
        CHECK(std::ranges::find(all, std::pair{nStamina, std::string("Stamina")}) != all.end());
        int seen = 0;
        reader.forEachName([&](std::uint32_t, const std::string&) { return ++seen < 3; });
        CHECK(seen == 3);
    }
    CHECK((reader.name(nWide) == std::string{'\xE5', '\x89', '\x91', '1', '\xF0', '\x9D', '\x84', '\x9E'}));
    CHECK(reader.objectCount() == 10);
    CHECK(reader.object(4) == instance);
    CHECK(reader.nameOf(instance) == "Stats_0");
    // Several at a time: the same objects as one by one, none past the end.
    const std::vector<std::uintptr_t> all = reader.objectsFrom(0);
    CHECK(all.size() == 10 && reader.objectsFrom(10).empty());
    for (std::size_t i = 0; i < all.size(); ++i)
        CHECK(all[i] == reader.object(i));
    CHECK(reader.firstObject([&](std::uintptr_t o) { return o == all.back(); }) == all.back());
    CHECK(reader.firstOfClass("Actor", [](std::uintptr_t) { return true; }) == instance);
    CHECK(reader.firstOfClass("Actor", [](std::uintptr_t) { return false; }) == 0);
    int walked = 0, meanwhile = 0;
    reader.eachObject([&](std::uintptr_t o) { walked += o != 0; });
    CHECK(reader.firstInstance("Stats", [&] { ++meanwhile; }) == instance && meanwhile == 5 && reader.firstInstance("Nothing") == 0);
    CHECK(walked == std::ranges::count_if(all, [](std::uintptr_t o) { return o != 0; }));
    CHECK(reader.findClass("Stats") == statsClass && reader.findClass("Stat") == 0 && reader.findClass("Statz") == 0);
    CHECK(reader.isA(instance, "Actor") && !reader.isA(instance, "Pawn"));
    const auto fields = reader.fields(statsClass);
    CHECK(fields.size() == 2 && fields[1].name == "Stamina" && fields[1].offset == 0x80 && fields[1].type == "StructProperty");
    CHECK(reader.offsetOf(statsClass, "RootComponent") == 0x1B8);
    CHECK(reader.offsetOf(statsClass, "Mana") == -1);
    // A class and its parents: its own first; a damaged chain, parents in a circle, ends.
    CHECK(reader.firstOfChain(statsClass, [&](std::uintptr_t c) { return c != statsClass; }) == actorClass);
    CHECK(reader.fieldWhere(statsClass, [](const unreal::Field& f) { return f.offset != 0x40; })->name == "Stamina");
    put64(objectClass + 0x40, statsClass);
    int climbed = 0;
    CHECK(reader.firstOfChain(statsClass, [&](std::uintptr_t) { ++climbed; return false; }) == 0 && climbed == unreal::kMaxClassDepth);
    CHECK(!reader.fieldWhere(statsClass, [](const unreal::Field& f) { return f.name == "Mana"; }));
    put64(objectClass + 0x40, 0);
    CHECK(reader.playerPawn() == hero);
    CHECK(reader.playerController() == controller && reader.pawnOf(controller) == hero);

    // attach: PE headers at 0xF0000, one section ".data" covering the name pool and the object array.
    put32(0xF003C, 0x80);
    const std::uint16_t sections = 1, optionalSize = 0xF0;
    put(0xF0080 + 6, &sections, 2);
    put(0xF0080 + 20, &optionalSize, 2);
    const std::uintptr_t section = 0xF0080 + 24 + optionalSize;
    put(section, ".xpdata", 8);                    // any name: a protected executable renames .data
    put32(section + 36, 0xC0000040);                // initialized data, readable, writable
    put32(section + 8, 0x400);
    put32(section + 12, 0x200000 - 0xF0000);
    const auto attached = unreal::attach(read, 0xF0000);
    CHECK(attached && attached->objectCount() == 10 && attached->playerPawn() == hero);
    CHECK(!unreal::attach(read, 0xE0000));

    // A studio's engine orders the table otherwise: chunk counts, chunk table, elements, max
    // elements; each item its flags, then the object. The same objects, in a copy laid out that way at 0x700000.
    put32(0x700100, 10);           // max chunks
    put32(0x700104, 1);            // chunks
    put64(0x700108, 0x700200);     // chunk table
    put32(0x700110, 10);           // elements
    put32(0x700114, 1000);         // max elements
    put64(0x700200, 0x710000);     // chunk 0
    for (std::uint32_t i = 0; i < 10; ++i) {
        put32(0x710000 + i * 24 + 4, i == 0 ? 1u << 30 : 0); // flags; RootSet on the first
        put64(0x710000 + i * 24 + 8, 0x400000 + i * 0x100);
    }
    // Its own class Object, as that engine lays it out: its size and alignment 0x50 further.
    put64(0x710000 + 24 + 8, 0x730000);
    put32(0x730000 + 0x0C, 1);
    put64(0x730000 + 0x10, classClass);
    put32(0x730000 + 0x18, nObject);
    put32(0x730000 + 0xA8, 0x28);
    put32(0x730000 + 0xAC, 0x10008); // the alignment on 16 bits, another field above
    const unreal::ObjectArray studio = unreal::findObjectArray(read, 0x700000, 0x700400);
    CHECK(studio.chunks == 0x700108 && studio.count == 0x700110 && studio.object == 8 && studio.flags == 4);
    const unreal::Reader studioReader(read, 0x200040, studio);
    std::uint32_t rootFlags = 0;
    CHECK(studioReader.objectCount() == 10 && studioReader.object(4) == instance && studioReader.itemOf(hero) == 0x710000 + 8 * 24);
    CHECK(read(studioReader.flagsOf(classClass), &rootFlags, 4) && rootFlags == 1u << 30 && studioReader.flagsOf(0x123450) == 0);
    // Its fields: Next at 0x10, before the owner (a tagged pointer, odd), not right before the name; their class's name
    // after its construct function and flags (0x30).
    const std::uintptr_t swapped = 0x720000;
    put64(0x500300, 0x1234560);
    put32(0x500300 + 0x30, nStructProperty);
    put64(swapped + 0x50, 0x720100);
    put64(0x720100 + 0x08, 0x500300);
    put64(0x720100 + 0x10, 0x720200);
    put64(0x720100 + 0x18, swapped | 1);
    put32(0x720100 + 0x20, nHealth);
    put32(0x720100 + 0x44, 0x40);
    put64(0x720200 + 0x08, 0x500300);
    put64(0x720200 + 0x18, swapped | 1);
    put32(0x720200 + 0x20, nStamina);
    put32(0x720200 + 0x44, 0x80);
    // And what follows ChildProperties 0x50 further: PropertiesSize, then MinAlignment, then the script.
    put32(swapped + 0xA8, 0x100);
    put32(swapped + 0xAC, 8);
    put64(swapped + 0xB0, 0x720300);
    put32(swapped + 0xB8, 3);
    const std::uint8_t bytecode[] = {0x0B, 0x0B, 0x53};
    put(0x720300, bytecode, sizeof(bytecode));
    const auto swappedFields = studioReader.fields(swapped);
    CHECK(swappedFields.size() == 2 && swappedFields[0].name == "Health" && swappedFields[1].name == "Stamina"
          && swappedFields[1].offset == 0x80 && swappedFields[0].type == "StructProperty");
    const std::vector<std::uint8_t> expectedScript(std::begin(bytecode), std::end(bytecode));
    CHECK(studioReader.structSize(swapped) == 0x100 && studioReader.script(swapped) == expectedScript);

    // A blueprint class is a class too: its own class is BlueprintGeneratedClass, not Class.
    const auto nGenerated = addName("BlueprintGeneratedClass"), nHeroC = addName("Hero_C");
    const std::uintptr_t generatedClass = object(10, classClass, nGenerated);
    const std::uintptr_t heroBlueprint = object(11, generatedClass, nHeroC);
    put32(array + 0x24, 12);
    CHECK(reader.findClass("Hero_C") == heroBlueprint && reader.isClass(heroBlueprint) && !reader.isClass(hero));

    // A UFunction "Heal(float Amount)" in Stats: listed through UStruct::Children, its parameter through fields().
    const auto nFunction = addName("Function"), nHeal = addName("Heal"), nAmount = addName("Amount"),
               nFloatProperty = addName("FloatProperty");
    const std::uintptr_t functionClass = object(12, classClass, nFunction);
    const std::uintptr_t heal = object(13, functionClass, nHeal);
    put32(array + 0x24, 14);
    put64(statsClass + 0x48, heal);
    put32(0x500200, nFloatProperty);
    const std::uintptr_t amount = field(0x600400, 0x500200, nAmount, 0, 0);
    put32(amount + 0x34, 4);                        // ElementSize
    put64(amount + 0x38, unreal::kParm);             // PropertyFlags
    put64(heal + 0x50, amount);
    CHECK(reader.functions(statsClass) == std::vector<std::uintptr_t>{heal});
    CHECK(reader.findFunction(statsClass, "Heal") == heal && reader.findFunction(statsClass, "Kill") == 0);
    const auto parameters = reader.fields(heal);
    CHECK(parameters.size() == 1 && parameters[0].name == "Amount" && parameters[0].size == 4
          && parameters[0].flags == unreal::kParm);

    // A ScriptStruct found by name, its size read after ChildProperties.
    {
        // An enum's names, without its prefix: Unreal's array of (name, value) pairs, and a studio engine's two arrays
        // (names, values) behind pointers tagged with bit 0, then their count.
        const auto nBook = addName("EKind::Book"), nLetter = addName("EKind::Letter");
        put64(0x740000 + 0x40, 0x741000);
        put32(0x740000 + 0x48, 2);
        put64(0x741000, nBook);
        put64(0x741008, 3);
        put64(0x741010, nLetter);
        put64(0x741018, 4);
        const auto pairs = reader.enumNames(0x740000);
        CHECK((pairs.size() == 2 && pairs[0] == std::pair<std::int64_t, std::string>{3, "Book"} && pairs[1].second == "Letter"));
        put64(0x742000 + 0x40, 0x743000 | 1);
        put64(0x742000 + 0x48, 0x743100 | 1);
        put32(0x742000 + 0x50, 2);
        put64(0x743000, nLetter);
        put64(0x743008, nBook);
        put64(0x743100, 0);
        put64(0x743108, 1);
        const auto split = reader.enumNames(0x742000);
        CHECK((split.size() == 2 && split[0] == std::pair<std::int64_t, std::string>{0, "Letter"} && split[1].first == 1));
    }
    const auto nScriptStruct = addName("ScriptStruct"), nEffect = addName("ActiveGameplayEffect");
    const std::uintptr_t scriptStructClass = object(14, classClass, nScriptStruct);
    const std::uintptr_t effectStruct = object(15, scriptStructClass, nEffect);
    put32(array + 0x24, 16);
    put32(effectStruct + 0x58, 0x360);
    CHECK(reader.findStruct("ActiveGameplayEffect") == effectStruct && reader.findStruct("Stats") == 0);
    CHECK(reader.structSize(effectStruct) == 0x360);
    CHECK(reader.ownedBy(hero, "Stats") == heroStats && reader.ownedBy(hero, "Controller") == 0);
    std::uintptr_t parent = 0;
    CHECK(reader.follow(controller, "Pawn/Stats", &parent) == heroStats && parent == hero);
    CHECK(reader.follow(hero, "Stats") == heroStats);
    CHECK(reader.follow(controller, "Missing/Stats") == 0);
    // A field that leads to the owner itself (an open-world game's state object, owned by something else than the pawn).
    // Its parent is its Outer: the holder checks at each pass that the owner still belongs to its parent, and the owner
    // given as its own parent made each pass a new world (asking the speed back to 1 was then never applied).
    put64(hero + 0x20, controller);
    CHECK(reader.follow(controller, "Pawn/Actor", &parent) == hero && parent == reader.outerOf(hero) && parent == controller);
}

// An Unreal 5 container of one chunk, stored, with the table of hashes between the chunks' places and the blocks.
static void writeContainer(const std::filesystem::path& toc, const xm::unreal::containers::ChunkId& id, std::string_view content)
{
    const auto put = [](std::string& out, std::uint64_t value, std::size_t bytes) {
        for (std::size_t i = 0; i < bytes; ++i)
            out += static_cast<char>(value >> (8 * i) & 0xFF);
    };
    constexpr std::size_t kHeader = 144, kSeedsAt = 84, kUnseededAt = 96;
    std::string text = "-==--==--==--==-";
    put(text, 8, 4); // its version
    for (const std::uint32_t value : {144u, 1u, 1u, 12u, 0u, 32u, 65536u}) // header, chunks, blocks, a block's entry, methods, a name, a block
        put(text, value, 4);
    text.resize(kHeader);
    text[kSeedsAt] = 2, text[kUnseededAt] = 1;
    text.append(reinterpret_cast<const char*>(id.data()), id.size());
    text += std::string(9, '\0') + static_cast<char>(content.size()); // its place: offset and size, the high byte first
    text += std::string(3 * 4, '\x7F');                               // the hashes
    put(text, 0, 5), put(text, content.size(), 3), put(text, content.size(), 3), put(text, 0, 1);
    std::ofstream(toc, std::ios::binary) << text;
    std::string data(content);
    data.resize(16 * ((data.size() + 15) / 16));
    std::ofstream(std::filesystem::path(toc).replace_extension(L".ucas"), std::ios::binary) << data;
}

static void unrealContainers()
{
    namespace containers = xm::unreal::containers;
    const auto dir = std::filesystem::temp_directory_path() / L"pausewand_containers_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto id = containers::chunkId("00112233445566778899aabb");
    CHECK(id && !containers::chunkId("62") && !containers::chunkId("00112233445566778899aabg"));
    const auto read = [&] {
        const auto bytes = containers::chunk(dir, *id, {});
        return bytes ? std::string(bytes->begin(), bytes->end()) : std::string("none");
    };
    CHECK(read() == "none");
    writeContainer(dir / L"main.utoc", *id, "first");
    CHECK(read() == "first");
    writeContainer(dir / L"main_P.utoc", *id, "patch"); // patches before the others, the newest first
    CHECK(read() == "patch");
    writeContainer(dir / L"main_2_P.utoc", *id, "patch 2");
    CHECK(read() == "patch 2");
    writeContainer(dir / L"main_10_P.utoc", *id, "patch 10");
    CHECK(read() == "patch 10");
    std::filesystem::remove_all(dir);
}

// The world seen from the character's eyes, on the menu's own page; written back the same.
// A body bent in two by the look, drawn with a back that bends a little: what it carries keeps the look.
static void unbentBody()
{
    using namespace unbent;
    const std::vector<std::string> names{"root", "low", "high", "skull", "arm", "hand", "lens", "held"};
    const std::vector<int> parents{-1, 0, 1, 2, 2, 4, 0, 0};
    const auto body = skeletonOf(names, parents, "lens", {"low", "high"}, "skull", {"arm", "held"});
    CHECK((body && body->movedBy == std::vector<int>{-1, 0, 1, 2, 3, 3, -1, 4} && body->shoulders == std::vector<std::size_t>{4}));
    CHECK(!skeletonOf(names, parents, "lens", {"low", "tail"}, "skull", {"arm"}));
    CHECK(!skeletonOf(names, parents, "lens", {"low", "high"}, "skull", {"held"})); // no shoulder to follow
    const Three places[]{{0, 0, 0}, {0, 0, 100}, {0, 0, 130}, {5, 0, 160}, {0, 20, 150}, {40, 20, 150}, {10, 0, 165}, {45, 20, 150}};
    const Three across{0, -1, 0}; // x ahead, y on the right, z up
    const auto alike = [](const Three& a, const Three& b) { const Three apart = minus(a, b); return std::hypot(apart[0], apart[1], apart[2]) < 1e-6; };
    for (const double pitch : {0.0, 1.2, -1.2}) {
        // As the game poses it: all from "high" up turned about the lens.
        std::vector<Bone> bones;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const bool turns = i >= 2 && i != 6;
            const Turn turn = turns ? about(across, pitch) : Turn{0, 0, 0, 1};
            bones.push_back({turn, turns ? plus(places[6], turned(turn, minus(places[i], places[6]))) : places[i]});
        }
        const std::vector<Bone> game = bones;
        bend(*body, bones, across, pitch, 0.3);
        const auto ahead = [&](std::size_t bone) { return turned(bones[bone].turn, {1, 0, 0}); };
        CHECK((alike(bones[0].place, places[0]) && alike(bones[1].place, places[1]) && alike(bones[6].place, places[6])));
        CHECK((alike(ahead(5), turned(game[5].turn, {1, 0, 0})) && alike(ahead(7), ahead(5))));                          // the look kept
        CHECK(alike(minus(bones[7].place, bones[5].place), minus(game[7].place, game[5].place)));                       // still in the hand
        CHECK(std::abs(std::hypot(bones[2].place[0], bones[2].place[2] - 100) - 30) < 1e-6);                           // as long a back
        CHECK(std::abs(std::asin(ahead(2)[2])) < 0.3 + 1e-6);                                                          // bent by no more
        CHECK((pitch != 0 || alike(bones[3].place, places[3])) && ahead(3)[2] * pitch >= 0);                            // the head follows
    }
}

static void firstPersonLine()
{
    std::string error;
    const auto seen = parseManifest("hold pausewand \"First person\" view=60 eyes=head,12,-3.5 hide=\"Hair,Long Hair\" "
                                    "facing=Movement,PushTurn,2,1,PopTurn\n", error);
    CHECK(seen && seen->eyes && seen->eyes->label == "First person" && seen->eyes->slot == 60 && seen->eyes->bone == "head" &&
          seen->eyes->ahead == 12 && seen->eyes->up == -3.5 && seen->eyes->hidden.size() == 2 && seen->eyes->hidden[1] == "Long Hair");
    CHECK(seen && seen->eyes->facing && seen->eyes->facing->part == "Movement" && seen->eyes->facing->take == "PushTurn" &&
          seen->eyes->facing->args.size() == 2 && seen->eyes->facing->giveBack == "PopTurn");
    CHECK(seen && parseManifest(toText(*seen), error) && toText(*parseManifest(toText(*seen), error)) == toText(*seen));
    for (const char* wrong : {"view=60", "eyes=head,12,8", "view=x eyes=head,12,8", "view=-1 eyes=head,12,8", "view=60 eyes=head,12",
                              "view=60 eyes=head,120,8", "view=60 eyes=head,12,8 facing=Movement,Push", "view=60 eyes=head,12,8 with=A,!", "view=60 eyes=head,12,8 with=A,,B", "view=60 eyes=head,12,8 hide=A,,B", "view=60 eyes=head,12,8 Extra", "view=60 eyes=head,12,8 +loud", "view=60 eyes=head,12,8 unless=A,,B", "view=60 eyes=head,12,8 +headless +loud", "view=60 eyes=head,12,8 near=2"})
        CHECK(!parseManifest(std::string("hold pausewand \"First person\" ") + wrong + "\n", error) && error.starts_with("line 1:"));
    const auto whole = parseManifest("hold pausewand View view=60 eyes=head,12,8 +headless facing=pawn,Turn,1,Turn unless=Talking,Body/Asleep\n", error);
    CHECK((whole && whole->eyes->headless && !seen->eyes->headless && whole->eyes->facing->part == "pawn" &&
          whole->eyes->filmed == std::vector<std::string>{"Talking", "Body/Asleep"} && seen->eyes->filmed.empty()));
    CHECK(whole && toText(*parseManifest(toText(*whole), error)) == toText(*whole) && toText(*whole).contains(" +headless"));
    const auto turned = parseManifest("hold pausewand View view=60 eyes=head,12,8 with=bUseControllerRotationYaw,!Mesh/Parts[0]/Still\n", error);
    CHECK(turned && turned->eyes->held.size() == 2 && turned->eyes->held[0].value && !turned->eyes->held[1].value &&
          turned->eyes->held[0].path == "bUseControllerRotationYaw" && turned->eyes->held[1].path == "Mesh/Parts[0]/Still" &&
          seen->eyes->held.empty() && toText(*parseManifest(toText(*turned), error)) == toText(*turned) &&
          toText(*turned).contains("with=\"bUseControllerRotationYaw,!Mesh/Parts[0]/Still\""));
    CHECK(!parseManifest("hold pausewand A view=60 eyes=head,1,1\nhold pausewand B view=60 eyes=head,1,1\n", error));
    // The other way round, from behind the character: the materials' numbers and what the body wears, one on each line.
    const auto behind = parseManifest("hold pausewand View view=60 +projection behind=300,40,-20 shades=Lens.Bend:0,Lens.Depth:1.5 "
                                      "wears=\"/Game/Hats/Cap:Coat_A|Coat_B,\n  /Game/Hats/Mask\" unless=IsSighting(),Body/Asleep "
                                      "bends=20,lens,low|high,skull,arm_a|arm_b shrinks=Reticle_C:0.5\n", error);
    CHECK((behind && behind->eyes->shrunk.size() == 1 && behind->eyes->shrunk[0].widget == "Reticle_C" && behind->eyes->shrunk[0].scale == 0.5));
    CHECK((behind && behind->eyes->bends.most == 20 && behind->eyes->bends.eyes == "lens" && behind->eyes->bends.head == "skull" &&
           behind->eyes->bends.back == std::vector<std::string>{"low", "high"} && behind->eyes->bends.carried == std::vector<std::string>{"arm_a", "arm_b"}));
    CHECK((behind && behind->eyes->behind && behind->eyes->behind->back == 300 && behind->eyes->behind->right == 40 && behind->eyes->behind->up == -20 &&
           behind->eyes->shades.size() == 2 && behind->eyes->shades[1].collection == "Lens" && behind->eyes->shades[1].name == "Depth" &&
           behind->eyes->shades[1].value == 1.5 && behind->eyes->worn.size() == 2 && behind->eyes->worn[0].asset == "/Game/Hats/Cap.Cap" &&
           behind->eyes->worn[0].bodies == std::vector<std::string>{"Coat_A", "Coat_B"} && behind->eyes->worn[1].asset == "/Game/Hats/Mask.Mask" &&
           behind->eyes->worn[1].bodies.empty() && behind->eyes->filmed[0] == "IsSighting()" && behind->eyes->projection && !seen->eyes->projection && !seen->eyes->behind));
    CHECK(behind && parseManifest(toText(*behind), error) && toText(*parseManifest(toText(*behind), error)) == toText(*behind));
    const auto spaced = parseManifest("hold pausewand View view=60 behind=300,0,0 bends=\"20,lens,low back|high back,skull,arm\"\n", error);
    CHECK((spaced && toText(*parseManifest(toText(*spaced), error).or_else([] { return std::optional(Manifest{}); })) == toText(*spaced)));
    for (const char* wrong : {"behind=300,40", "behind=0,40,0", "behind=3000,0,0", "behind=nan,0,0", "behind=300,0,0 eyes=head,1,1", "behind=300,0,0 hide=Hat",
                              "behind=300,0,0 +headless", "behind=300,0,0 shades=Lens:1", "behind=300,0,0 shades=Lens.Bend", "behind=300,0,0 shades=Lens.Bend:x",
                              "behind=300,0,0 wears=Hat", "behind=300,0,0 wears=/Game/Hats/", "behind=300,0,0 wears=/Game/Hat.Hat", "behind=300,0,0 wears=/Game/Hat:A||B",
                              "behind=300,0,0 wears=/Game/A,,/Game/B", "eyes=head,1,1 wears=/Game/Hat", "behind=300,0,0 bends=20,lens,low|high,skull", "behind=300,0,0 shrinks=Reticle_C", "behind=300,0,0 shrinks=Reticle_C:0", "behind=300,0,0 shrinks=Reticle_C:2", "behind=300,0,0 bends=0,lens,low|high,skull,arm",
                              "behind=300,0,0 bends=20,lens,low|,skull,arm", "behind=300,0,0 bends=20,lens,low,skull,", "eyes=head,1,1 bends=20,lens,low,skull,arm"})
        CHECK(!parseManifest(std::string("hold pausewand View view=60 ") + wrong + "\n", error) && error.starts_with("line 1:"));
}

static void manifestParsing()
{
    std::string error;
    const auto manifest = parseManifest("# found 2026-11-26\r\ngame The Lantern Keeper\nexe LanternKeeper.exe\n\n"
                                        "hold Health HeroAttributeSet Health gas MaxHealth\n"
                                        "hold Gold Wallet Coins int32\n",
                                        error);
    CHECK(manifest && error.empty());
    CHECK(manifest->game == "The Lantern Keeper" && manifest->exe == "LanternKeeper.exe");
    CHECK(manifest->values.size() == 2);
    CHECK(manifest->values[0].kind == ValueKind::Gas && manifest->values[0].maxField == "MaxHealth");
    CHECK(manifest->values[1].kind == ValueKind::Int32 && manifest->values[1].maxField.empty());

    CHECK(!parseManifest("hold Health HeroAttributeSet\n", error) && error.starts_with("line 1:"));
    for (const char* wrong : {"int32 =1.5", "int32 =inf", "float =nan", "float =inf"}) // no value the field can hold
        CHECK(!parseManifest(std::format("hold Coins Wallet Coins {}\n", wrong), error) && error.contains("number"));
    // A regen hold: its percent read and written back; refused without a max field, on an int, out of range, or followed.
    const auto regen = parseManifest("hold \"Health regeneration\" regen=2.5 A Health gas MaxHealth\n", error);
    CHECK(regen && regen->values.size() == 1 && (regen->values[0].regen == std::vector<double>{2.5}) &&
          xm::toLine(regen->values[0]) == "hold \"Health regeneration\" regen=2.5 A Health gas MaxHealth");
    // A flag: only its bits held, a whole number of them.
    const std::string bit = "hold \"Infinite ammo\" - +0x230>+0x3C flag =4";
    const auto flagged = parseManifest(bit + "\n", error);
    CHECK(flagged && flagged->values[0].kind == ValueKind::Flag && flagged->values[0].constant == 4.0 && xm::toLine(flagged->values[0]) == bit);
    for (const char* wrong : {"", " Most", " =0", " =1.5", " =-4"})
        CHECK(!parseManifest(std::format("hold Ammo - +0x3C flag{}\n", wrong), error) && error.contains("flag =<whole number>"));
    // A state cleared, its old value not given back: with a number only.
    const auto cleared = parseManifest("hold \"No bleeding\" +clear - +0x230>+0x68 float =0\n", error);
    CHECK(cleared && cleared->values.size() == 1 && cleared->values[0].clear && cleared->values[0].owner == "-" &&
          xm::toLine(cleared->values[0]) == "hold \"No bleeding\" +clear - +0x230>+0x68 float =0");
    // A place the executable's own pointers lead to: a number held there, on its build only.
    const std::string inExe = "hold \"Carry\" exe +0x1234560>+0x40>+0x10>+0x8 float =500";
    const auto placed = parseManifest("build 1-2\n" + inExe + "\n", error);
    CHECK(placed && placed->values.size() == 1 && xm::toLine(placed->values[0]) == inExe &&
          (*xm::exePath(placed->values[0].field) == std::vector<std::int32_t>{0x1234560, 0x40, 0x10, 0x8}));
    CHECK(!parseManifest(inExe + "\n", error) && error.contains("build line"));
    for (const char* wrong : {"+0x1234560 float =1", "+0x1234561>+0x8 float =1", "+0x0>+0x8 float =1", "0x1234560>+0x8 float =1",
                              "+0x1234560>0x8 float =1", "+0x1234560> float =1", "+0x1234560>+0x8 float Max", "Field float =1"})
        CHECK(!parseManifest(std::format("build 1-2\nhold Carry exe {}\n", wrong), error) && error.contains("hold <label> exe"));
    // A factor chosen there too: a float only, and as a hold's its number, its row on the World page.
    const std::string pace = "scale world \"Day pace\" exe +0x1234560>+0x8 float 1,0.5,2 times own=1\n";
    const std::string stopped = "hold world \"Day stopped\" off=1 exe +0x1234560>+0x8 float =0\n";
    const auto paced = parseManifest("build 1-2\n" + stopped + pace, error);
    CHECK(paced && paced->values.size() == 2 && paced->values[1].inExe() && paced->values[1].scale->own == 1.0f && paced->values[0].off == 1.0f &&
          (paced->world == std::vector<std::string>{"Day stopped", "Day pace"}) && toText(*paced).contains(pace) && toText(*paced).contains(stopped));
    CHECK(!parseManifest(pace, error) && error.contains("build line"));
    CHECK(!parseManifest("hold world Health - Health float MaxHealth\n", error) && error.contains("quoted")); // shown as "Infinite Health"
    for (const char* wrong : {"+0x1234560>+0x8 gas 1,2", "+0x1234560 float 1,2", "Field float 1,2"})
        CHECK(!parseManifest(std::format("build 1-2\nscale Carry exe {}\n", wrong), error) && error.contains("scale <label> exe"));
    CHECK(*xm::offsetSteps("+0x230>+0x98>+0x40>+0x24") == (std::vector<std::int32_t>{0x230, 0x98, 0x40, 0x24}) &&
          !xm::offsetSteps("+0x230>0x8") && !xm::offsetSteps("+0x230>") && !xm::offsetSteps(""));
    // A number written when it goes off: a float held at a number only.
    const std::string forced = "hold \"Carry\" off=-1 - +0x230>+0x74 float =500";
    const auto off = parseManifest(forced + "\n", error);
    CHECK(off && off->values.size() == 1 && off->values[0].off == -1.0 && xm::toLine(off->values[0]) == forced);
    for (const char* wrong : {"off=x - +0x8 float =1", "off=nan - +0x8 float =1", "off=1 - +0x8 float Max", "off=1 - +0x8 int32 =1", "off=1 +clear - +0x8 float =1"})
        CHECK(!parseManifest(std::format("hold Carry {}\n", wrong), error) && error.contains("off=<number>"));
    // A scale on a field the game saves: a float times its own number, not beside own=, which already names it.
    const std::string gains = "scale \"Gains\" +saved Levels_C GainFactor float 1,2,3 times";
    const auto gained = parseManifest(gains + "\n", error);
    CHECK(gained && gained->values.size() == 1 && gained->values[0].saved && xm::toLine(gained->values[0]) == gains);
    for (const char* wrong : {"+saved A B gas 1,2 times", "+saved A B float 1,2 times own=1", "+saved A B float 1,2"})
        CHECK(!parseManifest(std::format("scale Gains {}\n", wrong), error) && error.contains("+saved"));
    // What it wrote is told from the game's own number, the latest first, each number once.
    std::vector<xm::unreal::Written> ours;
    CHECK(xm::unreal::noteWritten(ours, {"Gains", 1, 3}) && !xm::unreal::noteWritten(ours, {"Gains", 1, 3}) &&
          !xm::unreal::noteWritten(ours, {"Gains", 2, 2}) && ours.size() == 1);
    CHECK(xm::unreal::ownBefore(ours, "Gains", 3) == 1.0f && !xm::unreal::ownBefore(ours, "Gains", 2) && !xm::unreal::ownBefore(ours, "Other", 3));
    CHECK(xm::unreal::noteWritten(ours, {"Gains", 1.5f, 3}) && ours.size() == 1 && xm::unreal::ownBefore(ours, "Gains", 3) == 1.5f);
    for (int i = 0; i < 200; ++i)
        xm::unreal::noteWritten(ours, {"Gains", 1, 10.0f + static_cast<float>(i)});
    CHECK(ours.size() == 100 && xm::unreal::ownBefore(ours, "Gains", 209) == 1.0f && !xm::unreal::ownBefore(ours, "Gains", 3));
    CHECK(!parseManifest("hold H +clear A Health gas Max\n", error) && error.contains("+clear"));
    CHECK(!parseManifest("hold H +clear +effect Owner Effect_C\n", error) && error.contains("+clear"));
    // Several rates: the player's choice, rising only.
    const auto rates = parseManifest("hold R regen=0.5,1,2 A Health gas MaxHealth by Heal {amount}\n", error);
    CHECK(rates && (rates->values[0].regen == std::vector<double>{0.5, 1, 2}) && rates->values[0].regenBy == "Heal" &&
          xm::toLine(rates->values[0]) == "hold R regen=0.5,1,2 A Health gas MaxHealth by Heal {amount}");
    CHECK(!parseManifest("hold R regen=2,1 A Health gas MaxHealth\n", error));
    CHECK(!parseManifest("hold R regen= A Health gas MaxHealth\n", error));
    // A max of two fields multiplied: segments times each one's size.
    const auto product = parseManifest("hold Blood regen=1 AlternateStatSet Blood gas PointsPerStep*GaugeStepCount\n", error);
    CHECK(product && product->values[0].maxField == "PointsPerStep" && product->values[0].maxTimes == "GaugeStepCount" &&
          xm::toLine(product->values[0]).contains("regen=1 AlternateStatSet Blood gas PointsPerStep*GaugeStepCount"));
    CHECK(!parseManifest("hold B A F gas *Count\n", error) && error.find("two fields") != std::string::npos);
    CHECK(!parseManifest("hold B A F gas Per*\n", error));
    CHECK(!parseManifest("hold B A F gas A*B*C\n", error));
    CHECK(!parseManifest("hold B A F int32 A*B\n", error));
    CHECK(!parseManifest("hold H regen=2 A Health gas =5\n", error) && error.find("regen") != std::string::npos);
    CHECK(!parseManifest("hold H regen=2 A Health int32 Max\n", error));
    CHECK(!parseManifest("hold H regen=0 A Health gas Max\n", error));
    CHECK(!parseManifest("hold H regen=101 A Health gas Max\n", error));
    CHECK(!parseManifest("hold H regen=2 A Health gas Max more\n", error));
    CHECK(!parseManifest("hold H A Health gas Max regen 2\n", error)); // the older trailing regen: gone
    CHECK(!parseManifest("hold H A Health gas Max extra\n", error));
    CHECK(!parseManifest("hold H regen=2 +effect Owner Effect_C\n", error) && error.contains("regen")); // an effect has no regen
    CHECK(!parseManifest("hold H regen=2 +grant Owner Effect_C\n", error) && error.contains("regen"));
    // Through the game's own function: its arguments kept, {amount} once among them.
    const auto by = parseManifest("hold \"Health regeneration\" regen=2 AC_Gauge_C Stats[4] float Stats[44] by Add_Gauge_Val 4 {amount}\n", error);
    CHECK(by && by->values[0].regenBy == "Add_Gauge_Val" &&
          (by->values[0].regenArgs == std::vector<std::string>{"4", "{amount}"}) &&
          xm::toLine(by->values[0]).ends_with("float Stats[44] by Add_Gauge_Val 4 {amount}"));
    CHECK(!parseManifest("hold H regen=2 A F float M by Add_Gauge_Val 4 5\n", error) && error.find("{amount}") != std::string::npos);
    CHECK(!parseManifest("hold H regen=2 A F float M by\n", error));
    CHECK(!parseManifest("hold H regen=2 A F float M with X {amount}\n", error));
    CHECK(!parseManifest("game x\nhold A B C double\n", error) && error.starts_with("line 2:"));
    CHECK(!parseManifest("speed 2\n", error));

    // An owner path and a held number: a game that counts the damage taken keeps it at 0.
    const auto wounds = parseManifest("hold Health AvatarActor/VitalityAttributeSet WoundPoints gas =0\n", error);
    CHECK(wounds && wounds->values[0].owner == "AvatarActor/VitalityAttributeSet");
    CHECK(wounds->values[0].constant == 0.0 && wounds->values[0].maxField.empty());
    CHECK(!parseManifest("hold A B C gas =x\n", error) && error.starts_with("line 1:"));

    // A value held at a slider's number, plus an offset (a damage amplification is the factor less 1); written back the same.
    const auto scaled = parseManifest("scale \"Damage dealt\" CommonStatSet Boost_Blunt gas 1 20 0.25 -1\n", error);
    CHECK(scaled && scaled->values.size() == 1 && scaled->values[0].scale && scaled->values[0].scale->highest == 20.0 &&
          scaled->values[0].scale->step == 0.25 && scaled->values[0].scale->offset == -1.0 && scaled->values[0].constant == 0.0);
    CHECK(scaled && parseManifest(toText(*scaled), error) && parseManifest(toText(*scaled), error)->values[0].scale->offset == -1.0);

    // Weights lines: a slider tilting chances toward the higher ranks, a switch unlocking the ranks left at 0.
    const std::string path = "Pools{}.ZoneTierPools{}.TierSettings[].TierChances";
    const auto weighed = parseManifest("weights \"Rarer loot\" DropTiersDataAsset " + path + " tilt 1 3 0.25\n" +
                                       "weights \"Locked rarities unlocked\" DropTiersDataAsset " + path + " unlock 4=0.13 5=0.07 6=0.04\n",
                                       error);
    CHECK(weighed && weighed->weights.size() == 2 && weighed->weights[0].tilt && weighed->weights[0].highest == 3.0 &&
          weighed->weights[0].path == path && !weighed->weights[1].tilt && weighed->weights[1].seeds.size() == 3 &&
          (weighed->weights[1].seeds[2] == std::pair{6, 0.04}));
    CHECK(weighed && parseManifest(toText(*weighed), error) && parseManifest(toText(*weighed), error)->weights[1].seeds[0].first == 4);
    CHECK(!parseManifest("weights X A B tilt 1.1 3 0.25\n", error)); // 1 not reachable
    CHECK(!parseManifest("weights X A B unlock 4=1.5\n", error));    // a chance above 1
    CHECK(!parseManifest("weights X A B unlock\n", error));
    CHECK(!parseManifest("weights X A B other 1\n", error));
    CHECK(!parseManifest("weights X A B unlock 4=0.1 4=0.2\n", error)); // a key twice
    CHECK(!parseManifest("weights X A B tilt 1 3 0.5\nweights Y A B tilt 1 2 0.5\n", error)); // two sliders, one table
    // A title line: the title screen's world, written back as such; one word only.
    const auto titled = parseManifest("title MainMenu\n", error);
    CHECK(titled && titled->titleWorld == "MainMenu" && parseManifest(toText(*titled), error) &&
          parseManifest(toText(*titled), error)->titleWorld == "MainMenu");
    CHECK(!parseManifest("title\n", error) && !parseManifest("title Main Menu\n", error));
    // A tablescale line: a slider over a field of a DataTable's rows; lines of one label share it.
    const auto tabled = parseManifest("tablescale \"Experience multiplier\" /Game/DT_Combat.DT_Combat XP 1 10 0.5\n"
                                      "tablescale \"Experience multiplier\" /Game/DT_Quests.DT_Quests Normal 1 10 0.5\n", error);
    CHECK(tabled && tabled->tableScales.size() == 2 && tabled->tableScales[0].label == "Experience multiplier" &&
          tabled->tableScales[0].table == "/Game/DT_Combat.DT_Combat" && tabled->tableScales[1].field == "Normal" &&
          tabled->tableScales[0].highest == 10.0 && tabled->tableScales[0].step == 0.5);
    CHECK(tabled && parseManifest(toText(*tabled), error) && parseManifest(toText(*tabled), error)->tableScales.size() == 2);
    CHECK(!parseManifest("tablescale X /Game/T.T XP 2 10 0.5\n", error) && error.find("tablescale <label>") != std::string::npos);
    CHECK(!parseManifest("tablescale X /Game/T.T XP 1 10\n", error));
    CHECK(!parseManifest("tablescale X /Game/T.T XP 1 10 0.5 more\n", error));
    CHECK(!parseManifest("tablescale X /Game/T.T XP 1 10 0.5\ntablescale X /Game/U.U XP 1 5 0.5\n", error) &&
          error.find("different ranges") != std::string::npos);
    CHECK(!parseManifest("tablescale X /Game/T.T XP 1 10 0.5\ntablescale Y /Game/T.T XP 1 10 0.5\n", error) &&
          error.find("a second line") != std::string::npos);
    const auto tabbed = parseManifest("build 1A2B3C4D-123456789\t1.0000001\n", error);
    CHECK(tabbed && tabbed->build == "1A2B3C4D-123456789" && tabbed->buildVersion == "1.0000001");

    // A build and the version its publisher gives it; a build alone gives none.
    const auto built = parseManifest("build 1A2B3C4D-123456789 1.0000001\n", error);
    CHECK(built && built->build == "1A2B3C4D-123456789" && built->buildVersion == "1.0000001");
    CHECK(built && parseManifest(toText(*built), error) && parseManifest(toText(*built), error)->buildVersion == "1.0000001");
    const auto bare = parseManifest("build 1A2B3C4D-123456789\n", error);
    CHECK(bare && bare->build == "1A2B3C4D-123456789" && bare->buildVersion.empty());
    CHECK(!parseManifest("scale A B C gas 2 5 1\n", error) && error.starts_with("line 1:")); // 1 out of the range
    CHECK(!parseManifest("scale A B C int32 0 5 1\n", error) && error.starts_with("line 1:"));
    CHECK(!parseManifest("scale A B C gas 0.1 20 0.25\n", error) && error.starts_with("line 1:"));        // 1 off its steps
    CHECK(!parseManifest("scale A B C gas 0 20 0.25 -1x\n", error) && error.starts_with("line 1:"));      // the offset
    CHECK(!parseManifest("scale A B C gas 0.5 20 0.25 -1\n", error) && error.contains("below 0")); // ×0.5 less 1: below 0
    CHECK(!parseManifest("scale A B C gas 0 20 0.25 -1 more\n", error) && error.starts_with("line 1:"));
    // A times scale: the field's own value times the slider, written back as such.
    const auto timesScale = parseManifest("scale \"Damage multiplier\" PlayerSet Melee gas 1 20 1 times\n", error);
    CHECK(timesScale && timesScale->values.size() == 1 && timesScale->values[0].scale && timesScale->values[0].scale->times &&
          timesScale->values[0].scale->offset == 0);
    CHECK(timesScale && parseManifest(toText(*timesScale), error) && parseManifest(toText(*timesScale), error)->values[0].scale->times);
    CHECK(!parseManifest("scale A B C gas 1 20 1 times more\n", error) && error.starts_with("line 1:"));
    // A less scale: 1 less the factor (a reduction), nothing at rest; its highest factor 1 at most; written back.
    const auto ownScale = parseManifest("scale Gravity Movement GravityScale float 1,0.5 times own=2.2\n", error);
    CHECK(ownScale && ownScale->values[0].scale->times && ownScale->values[0].scale->own == 2.2f &&
          toText(*ownScale).contains(" Movement GravityScale float 1,0.5 times own=2.2\n"));
    CHECK(!parseManifest("scale Gravity Movement GravityScale float 1,0.5 times own=x\n", error) && error.contains("own="));
    const auto lessScale = parseManifest("scale \"Damage taken\" Set Reduction gas 0 1 0.05 less slider\n", error);
    CHECK(lessScale && lessScale->values[0].scale->less && !lessScale->values[0].scale->times && lessScale->values[0].constant == 0.0 &&
          lessScale->values[0].scale->slider);
    CHECK(lessScale && parseManifest(toText(*lessScale), error) && parseManifest(toText(*lessScale), error)->values[0].scale->less);
    CHECK(!parseManifest("scale A B C gas 0 2 0.25 less\n", error) && error.contains("1 at most"));
    // A list of factors in place of the range: its factors, its lowest and highest, as step the distance from 1 to the
    // nearest other (what leaving 1 takes); written back; lines of one label give the same list.
    const auto factorList = parseManifest("scale \"Easy parry\" Set Window gas 1,1.5,2,3,5 times\nscale Run Set Walk gas 1,2 -1\n", error);
    CHECK(factorList && factorList->values[0].scale->factors == std::vector<float>({1, 1.5f, 2, 3, 5}) && factorList->values[0].scale->times &&
          factorList->values[0].scale->lowest == 1 && factorList->values[0].scale->highest == 5 && factorList->values[0].scale->step == 0.5 &&
          factorList->values[1].scale->offset == -1);
    CHECK(factorList && parseManifest(toText(*factorList), error) &&
          parseManifest(toText(*factorList), error)->values[0].scale->factors == factorList->values[0].scale->factors);
    CHECK(!parseManifest("scale A B C gas 2,1 times\n", error) && error.starts_with("line 1:"));     // the first not 1
    CHECK(!parseManifest("scale A B C gas 1,0,2 times\n", error) && error.starts_with("line 1:"));   // 0 multiplies nothing
    CHECK(!parseManifest("scale A B C gas 1,2,2 times\n", error) && error.starts_with("line 1:"));   // twice the same
    CHECK(!parseManifest("scale A B C gas 1,2 slider\n", error) && error.starts_with("line 1:"));    // a slider takes a range
    CHECK(!parseManifest("scale X B C gas 1,2 times\nscale X B D gas 1,3 times\n", error));        // two lists
    CHECK(!parseManifest("scale X B C gas 1,2 times\nscale X B D gas 1 2 1 times\n", error));      // a list and a range
    // `slider` last: a slider rather than a choice, after an offset or alone; written back.
    const auto slid = parseManifest("scale \"Damage dealt\" Set Amp gas 1 20 0.25 -1 slider\nscale Taken Set Red gas 0 5 0.25 slider\n", error);
    CHECK(slid && slid->values.size() == 2 && slid->values[0].scale->slider && slid->values[0].scale->offset == -1 &&
          slid->values[1].scale->slider && slid->values[1].scale->offset == 0);
    CHECK(slid && parseManifest(toText(*slid), error) && parseManifest(toText(*slid), error)->values[1].scale->slider);
    CHECK(!parseManifest("scale A B C gas 0 5 1 slider -1\n", error) && error.starts_with("line 1:"));
    CHECK(!parseManifest("scale X B C gas 0 5 1 slider\nscale X B D gas 0 5 1\n", error)); // one label, a slider and a choice
    // A choice of factors has at most kMostFactors options; a slider has no such limit.
    CHECK(parseManifest("scale A B C gas 1 100 1\n", error) && !parseManifest("scale A B C gas 1 101 1\n", error));
    CHECK(parseManifest("scale A B C gas 0 100 0.25 slider\n", error));
    CHECK(!parseManifest("tablescale X /Game/T.T XP 1 200 1\n", error) && error.find("at most 100") != std::string::npos);
    CHECK(!parseManifest("weights X A B tilt 1 200 1\n", error));
    CHECK(!parseManifest("scale A B C gas 0 2 1e-300\n", error)); // more steps than a long long counts
    std::string many = "1";
    for (int i = 2; i <= 101; ++i)
        many += "," + std::to_string(i);
    CHECK(!xm::syntax::factors(many) && xm::syntax::factors(many.substr(0, many.rfind(','))));
    CHECK(!parseManifest("scale X B C gas 0 20 0.25\nscale X B D gas 0 5 0.25\n", error));                 // two ranges
    CHECK(!parseManifest("scale \"Infinite Health\" B C gas 0 5 0.25\nhold Health B D gas Max\n", error)); // a switch's text

    // An effect removed through the game's function, and where ProcessEvent sits.
    const auto effects = parseManifest("processevent 76\nhold Movement +effect AvatarActor/AbilitySystemComponent GE_StepCost_C\n", error);
    CHECK(effects && effects->processEventSlot == 76 && effects->effects.size() == 1);
    CHECK(effects->effects[0].owner == "AvatarActor/AbilitySystemComponent" && effects->effects[0].effectClass == "GE_StepCost_C");
    CHECK(!parseManifest("processevent x\n", error) && !parseManifest("hold Movement +effect Owner\n", error));

    // The field of view added to a camera mode's own field, written back the same.
    const auto fovs = parseManifest("fov CameraModeAsset Settings.FOV\n", error);
    CHECK(fovs && fovs->fovs.size() == 1 && fovs->fovs[0].objectClass == "CameraModeAsset" && fovs->fovs[0].field == "Settings.FOV");
    CHECK(fovs && parseManifest(toText(*fovs), error) && parseManifest(toText(*fovs), error)->fovs.size() == 1);
    CHECK(!parseManifest("fov CameraModeAsset\n", error) && !parseManifest("fov A B C\n", error));
    CHECK(parseManifest("fov CameraMode 0x9D4\n", error) && !parseManifest("fov CameraMode 0x9D2\n", error) &&
          !parseManifest("fov CameraMode 0x10\n", error) && !parseManifest("fov CameraMode 0xZZ\n", error));

    // Written then read back: the same manifest (what the discovery tool exports, the player module reads).
    Manifest written{{"My Game", "MyGame-Win64-Shipping.exe", "unreal5"}, 76};
    written.values.push_back({"Health", "AvatarActor/VitalityAttributeSet", "WoundPoints", ValueKind::Gas, "", 0.0});
    written.values.push_back({"Stamina", "HeroAttributeSet", "Stamina", ValueKind::Gas, "MaxStamina", std::nullopt});
    written.values.push_back({"Gold", "Wallet", "Coins", ValueKind::Int32, "", 9999.0});
    written.effects.push_back({"Movement", "AvatarActor/AbilitySystemComponent", "GE_StepCost_C"});
    const std::string text = toText(written, {"exported by discovery"});
    const auto read = parseManifest(text, error);
    CHECK(text.starts_with("# exported by discovery\ngame My Game\n"));
    CHECK(read && read->game == written.game && read->exe == written.exe && read->processEventSlot == 76);
    CHECK(read->values.size() == 3 && read->values[0].constant == 0.0 && read->values[1].maxField == "MaxStamina"
          && read->values[2].kind == ValueKind::Int32 && read->values[2].constant == 9999.0);
    CHECK(read->effects.size() == 1 && read->effects[0].effectClass == "GE_StepCost_C");

    // Inventory: all its lines, read, written, read back.
    const char* inventoryLines = "inventory AvatarActor/BagComponent HeldItems\n"
                                 "itemdefinition ItemInfoComponent ItemArchetype\n"
                                 "itemcount QuantityAttributeSet StackCount\n"
                                 "catalog ItemArchetype ItemTag Title\n"
                                 "exclude Equipment.Quest.\nexclude Items.Cosmetic.\n"
                                 "create ItemFactoryComponent SpawnItem {tag} - 0 true false {count} 0 false 0\n"
                                 "give AddToBag {item} false false true\n"
                                 "remove DropFromBag {item} - true true\n"
                                 "consume SpendStack {item} {count}\n"
                                 "gold CompanyComponent AddCoins {count}\n";
    const auto inventory = parseManifest(inventoryLines, error);
    CHECK(inventory && inventory->inventory && inventory->inventory->excluded.size() == 2);
    CHECK(inventory->inventory->create.objectClass == "ItemFactoryComponent" && inventory->inventory->create.args.size() == 9);
    CHECK(inventory->inventory->give.objectClass.empty() && inventory->inventory->give.args[0] == "{item}");
    CHECK(inventory->inventory->consume.function == "SpendStack" && inventory->inventory->consume.args.size() == 2);
    CHECK(inventory->inventory->gold.objectClass == "CompanyComponent" && inventory->inventory->gold.args[0] == "{count}");
    const auto again = parseManifest(toText(*inventory), error);
    CHECK(again && again->inventory && toText(*again) == toText(*inventory));
    // The handle model (an open-world RPG): no item objects, an id made from each definition.
    const auto handles = parseManifest("inventory ItemStoreComponent\nitems ListItems 16 0 8\n"
                                       "catalog ThingDataAsset ItemKey ItemTitle ItemLore\n"
                                       "handle ItemFunctionLibrary MakeItemHandle {owner} {definition} 0\n"
                                       "give GiveItem {handle} {count} false\nremove TakeItem {handle} {count}\n"
                                       "locked ItemRulesSubsystem IsKeyItem {handle}\n", error);
    CHECK(handles && handles->inventory->handles() && handles->inventory->array.empty());
    CHECK(handles->inventory->titleField == "ItemTitle" && handles->inventory->descriptionField == "ItemLore"); // optional 4th word
    CHECK(handles->inventory->itemSize == 16 && handles->inventory->itemDefinitionOffset == 0 && handles->inventory->itemCountOffset == 8);
    CHECK(handles->inventory->locked.objectClass == "ItemRulesSubsystem" && handles->inventory->handle.args.size() == 3);
    const auto handlesAgain = parseManifest(toText(*handles), error);
    CHECK(handlesAgain && toText(*handlesAgain) == toText(*handles));
    CHECK(!parseManifest("items ListItems 16 x 8\n", error) && error.starts_with("line 1:"));
    // The names model: items by their catalog row's name, carried as objects the inventory owns.
    const auto byName = parseManifest("inventory BackPackSubsystem\ncarried InventoryInfo ItemId HeldQuantity\n"
                                      "catalog ItemRow - ItemName ItemDescription Subhead\n"
                                      "give AddProps {count} {tag} false\nremove RemoveProps {count} {tag} true\n", error);
    CHECK(byName && byName->inventory->names() && !byName->inventory->rows() && byName->inventory->carriedCount == "HeldQuantity");
    CHECK(byName->inventory->tagField == "-" && byName->inventory->categoryField == "Subhead");
    // An attached component's place: 2 ahead and 1 to the right of a parent turned a quarter, twice as large, at (10, 20, 30).
    const auto attached = xm::unreal::outOf({{10, 20, 30}, {0, 90, 0}, {2, 2, 2}}, {2, 1, 0});
    CHECK(std::abs(attached[0] - 8) < 1e-9 && std::abs(attached[1] - 24) < 1e-9 && std::abs(attached[2] - 30) < 1e-9);
    const auto pitched = xm::unreal::outOf({{0, 0, 0}, {90, 0, 0}, {1, 1, 1}}, {3, 0, 0}); // looking up: ahead is above
    CHECK(std::abs(pitched[0]) < 1e-9 && std::abs(pitched[2] - 3) < 1e-9);
    // A map from the game's own files: a virtual texture's chunk, the places of a database's tables.
    const std::string filesMap = "worldmap Land grid=16x16 tile=512 right=+X up=-Y origin=0,-98437 scale=0.0125 chunk:1a2b3c4d5e6f708100000003\n"
                                 "map pins sqlite:MyGame/Content/Data.sqlite\n"
                                 "map pin \"Treasure chests\" types=Misc:Chest_,Vaults icon=chest\n"
                                 "map pin \"Travel points\" types=Travel?ShowOnMap icon=pin names=UIManager.Translate travel=TravelManager.GoTo\n";
    const auto ofFiles = parseManifest(filesMap, error);
    CHECK(ofFiles && ofFiles->worldMaps[0].offsets.empty() && ofFiles->worldMaps[0].pinsDatabase() && ofFiles->worldMaps[0].pinKinds.size() == 2);
    if (ofFiles && ofFiles->worldMaps[0].pinKinds.size() == 2) {
        const auto& chests = ofFiles->worldMaps[0].pinKinds[0];
        const auto& travels = ofFiles->worldMaps[0].pinKinds[1];
        CHECK(chests.label == "Treasure chests" && chests.tables.size() == 2 && chests.tables[0].prefix == "Chest_" && chests.tables[1].table == "Vaults");
        CHECK(travels.tables[0].column == "ShowOnMap" && travels.namesFunction == "Translate" && travels.travelClass == "TravelManager");
        const auto ofFilesAgain = parseManifest(toText(*ofFiles), error);
        CHECK(ofFilesAgain && toText(*ofFilesAgain) == toText(*ofFiles) && ofFilesAgain->worldMaps[0].pinKinds[1].travelFunction == "GoTo");
    }
    // A building by floors: a picture each, the one of the character's height.
    const std::string floorsMap = "worldmap Castle grid=1x1 tile=1024 right=+X up=-Y origin=0,0 scale=1 floors=-100,0,250.5 /Game/F_{floor}.F_{floor} 0x10\n";
    const auto castle = parseManifest(floorsMap, error);
    const std::vector<double> heights{-100, 0, 250.5};
    CHECK(castle && castle->worldMaps[0].floors == heights && castle->worldMaps[0].offsets.size() == 1);
    CHECK(castle && castle->worldMaps[0].floorAt(-500) == 0 && castle->worldMaps[0].floorAt(-1) == 0 && castle->worldMaps[0].floorAt(0) == 1 &&
          castle->worldMaps[0].floorAt(9000) == 2);
    CHECK(castle && toText(*parseManifest(toText(*castle), error)) == toText(*castle) && toText(*castle).contains("floors=-100,0,250.5 /Game"));
    CHECK(!parseManifest("worldmap Castle grid=1x1 tile=1024 right=+X up=-Y origin=0,0 scale=1 floors=1,2 /Game/F.F 0x10\n", error)); // no {floor}
    CHECK(!parseManifest("worldmap Castle grid=1x1 tile=1024 right=+X up=-Y origin=0,0 scale=1 floors=2,1 /Game/F_{floor}.F 0x10\n", error)); // falling
    const std::string plainMap = "worldmap Land grid=1x1 tile=1024 right=+X up=-Y origin=0,0 scale=1 /Game/T.T 0x10\n";
    const auto withState = parseManifest(plainMap + "map pins sqlite:a.db state=MapManager.GetState done=11 known=2,9\n"
                                                    "map pin Chests types=Chests icon=chest\n", error);
    CHECK(withState && withState->worldMaps[0].pinsHaveState() && withState->worldMaps[0].pinsDone == 11 && withState->worldMaps[0].pinsKnown.size() == 2);
    CHECK(withState && toText(*parseManifest(toText(*withState), error)) == toText(*withState) && withState->worldMaps[0].pinsClass == "MapManager");
    CHECK(!parseManifest(plainMap + "map pins sqlite:a.db state=MapManager.GetState done=11\n", error)); // no known states
    // Another map of the same world: its pins written once.
    const std::string pinned = plainMap + "map pins sqlite:a.db state=sqlite:RawImage/PlaceStates slots=SaveManager.GetAuto,GetUser done=11 known=2,9\n"
                                          "map pin Chests types=Chests icon=chest\nmap pin Shops types=Shops icon=bag names=Texts.Get state=none\n";
    const std::string secondMap = xm::replaced(plainMap, "Land", "Cave");
    const auto twin = parseManifest(pinned + secondMap + "map pins same\n", error);
    CHECK(twin && twin->worldMaps.size() == 2 && twin->worldMaps[1].pinsSame && twin->worldMaps[1].pinKinds.size() == 2);
    if (twin && twin->worldMaps.size() == 2) { // as if its lines were written again
        auto copy = *twin;
        copy.worldMaps[1].pinsSame = false;
        CHECK(toText(copy) == toText(*parseManifest(pinned + xm::replaced(pinned, "Land", "Cave"), error)));
        CHECK(toText(*twin).contains("map pins same\n") && toText(*parseManifest(toText(*twin), error)) == toText(*twin));
    }
    CHECK(!parseManifest(plainMap + "map pins same\n", error) && error.contains("map pins same"));                    // no map before
    CHECK(!parseManifest(plainMap + secondMap + "map pins same\n", error));                            // the one before has none
    CHECK(!parseManifest(pinned + secondMap + "map pins same\nmap pin Chests types=Chests icon=chest\n", error)); // kinds of its own
    const auto shops = parseManifest(plainMap + "map pins sqlite:a.db state=MapManager.GetState done=11 known=2\n"
                                                "map pin \"Old shops\" types=Shops icon=bag names=Texts.Get state=none\n"
                                                "map pin Chests types=Chests icon=chest\n", error);
    CHECK(shops && shops->worldMaps[0].pinKinds.size() == 2 && shops->worldMaps[0].pinKinds[0].stateless && !shops->worldMaps[0].pinKinds[1].stateless);
    CHECK(shops && shops->worldMaps[0].pinKinds[0].label == "Old shops" && toText(*parseManifest(toText(*shops), error)) == toText(*shops));
    CHECK(!parseManifest(plainMap + "map pins sqlite:a.db\nmap pin Shops types=Shops icon=bag state=3\n", error)); // none is its only value
    CHECK(!parseManifest(plainMap + "mappins sqlite:a.db MapManager GetState 11 2\n", error)); // no done=, known=: refused, not read past their end
    const auto ofSave = parseManifest(plainMap + "map pins sqlite:a.db state=sqlite:RawImage/PlaceStates slots=SaveManager.GetAuto,GetUser done=11 known=2,9\n"
                                                 "map pin Chests types=Chests icon=chest\n", error);
    CHECK(ofSave && ofSave->worldMaps[0].pinsSaveTable == "PlaceStates" && ofSave->worldMaps[0].pinsSaveImage == "RawImage" &&
          ofSave->worldMaps[0].pinsSlotsFunctions.size() == 2 && ofSave->worldMaps[0].pinsHaveState() && ofSave->worldMaps[0].pinsDone == 11);
    CHECK(ofSave && toText(*parseManifest(toText(*ofSave), error)) == toText(*ofSave) && toText(*ofSave).contains("slots=SaveManager.GetAuto,GetUser"));
    CHECK(!parseManifest(plainMap + "map pins sqlite:a.db state=sqlite:RawImage/Place;DROP slots=S.Get done=11 known=2\n", error)); // not a table's name
    CHECK(!parseManifest(plainMap + "map pins sqlite:a.db state=sqlite:RawImage slots=S.Get done=11 known=2\n", error));            // no table
    CHECK(!parseManifest("worldmap Land grid=1x1 tile=128 right=+X up=-Y origin=0,0 scale=1 chunk:00112233445566778899aabb\nmap pins sqlite:\n", error));       // no path
    CHECK(!parseManifest("worldmap Land grid=1x1 tile=128 right=+X up=-Y origin=0,0 scale=1 chunk:00112233445566778899aabb\nmap pins sqlite:a\n"
                         "map pin Chests types=Misc;DROP icon=chest\n", error)); // not a table's name
    const auto chunkMap = [&error](const std::string& tile, const std::string& end) {
        return parseManifest("worldmap Land grid=1x1 tile=" + tile + " right=+X up=-Y origin=0,0 scale=1 chunk:" + end + "\n", error).has_value();
    };
    CHECK(chunkMap("256", "00112233445566778899aabb"));
    CHECK(!chunkMap("256", "62") && !chunkMap("256", "00112233445566778899aabg")); // not 24 hex digits
    CHECK(!chunkMap("200", "00112233445566778899aabb"));                           // not a multiple of 128
    CHECK(!chunkMap("256", "00112233445566778899aabb 0x10"));                      // an offset
    // Listed items: their ids by kind, the pictures' row after "=", the functions naming and counting them.
    const std::string listedLines = "inventory Bag\ncatalog IconRow - title=UIManager.Translate describe=_desc\n"
                                    "catalog +kind \"Healing potions\" Potion_1,Potion_2=BigPotion\ncarried BagLibrary GetCount name:Player {tag}\n"
                                    "icon Icon 0xA8 0x10\ngive Add text:{id} {count}\nremove Add text:{id} -{count}\n";
    const auto byId = parseManifest(listedLines, error);
    CHECK(byId && byId->inventory->listed() && byId->inventory->titled.function == "Translate" && byId->inventory->describeSuffix == "_desc");
    CHECK(byId && byId->inventory->kinds.size() == 1 && byId->inventory->kinds[0].category == "Healing potions");
    const std::vector<ManifestListed> listedItems{{"Potion_1", "Potion_1", ""}, {"Potion_2", "BigPotion", ""}};
    CHECK(byId && byId->inventory->kinds[0].items == listedItems);
    CHECK(byId && byId->inventory->counted.function == "GetCount" && byId->inventory->counted.args.size() == 2);
    const auto byIdAgain = byId ? parseManifest(toText(*byId), error) : std::nullopt;
    CHECK(byIdAgain && toText(*byIdAgain) == toText(*byId) && byIdAgain->inventory->kinds[0].items.size() == 2);
    CHECK(!parseManifest("inventory Bag\ncatalog +kind Potions Potion_1\n", error));                       // before its catalog line
    CHECK(!parseManifest("inventory Bag\ncatalog IconRow - title=Translate\n", error));                     // no class
    CHECK(!parseManifest("inventory Bag\ncatalog IconRow - title=UIManager.Translate\ncatalog +kind Potions =Row\n", error)); // no id
    // Listed items named by localization keys ({} the id), their pictures by path, added only (no remove line).
    const std::string keyedLines = "inventory Console\ncatalog - - title=ST_Game:txt_goods_{}_title describe=txt_goods_{}_desc "
                                   "pictures=/Game/Icons/\ncatalog +kind Food Bread=Food/T_bread,Vodka,Cola:pack_Cola=Food/T_cola\n"
                                   "carried Mediator Count {pawn} text:{id}\nicon - 0x110 0x10\ngive Create text:{id} 0 {count} 1\n";
    const auto keyed = parseManifest(keyedLines, error);
    CHECK(keyed && keyed->inventory && keyed->inventory->listed() && keyed->inventory->titled.function.empty());
    CHECK(keyed && keyed->inventory->titleSpace == "ST_Game" && keyed->inventory->titleKey == "txt_goods_{}_title" &&
          keyed->inventory->describeSuffix == "txt_goods_{}_desc" && keyed->inventory->picturesPath == "/Game/Icons/");
    const std::vector<ManifestListed> keyedItems{{"Bread", "Food/T_bread", ""}, {"Vodka", "Vodka", ""}, {"Cola", "Food/T_cola", "pack_Cola"}};
    CHECK(keyed && keyed->inventory->kinds[0].items == keyedItems && keyed->inventory->remove.function.empty());
    const auto keyedAgain = keyed ? parseManifest(toText(*keyed), error) : std::nullopt;
    CHECK(keyedAgain && toText(*keyedAgain) == toText(*keyed) && keyedAgain->inventory->picturesPath == "/Game/Icons/" &&
          keyedAgain->inventory->kinds[0].items == keyedItems);
    // A game that tells nowhere how many are carried: its items are only added, a remove line then refused.
    std::string uncounted = keyedLines;
    uncounted.erase(uncounted.find("carried"), uncounted.find("icon -") - uncounted.find("carried"));
    const auto addedOnly = parseManifest(uncounted, error);
    CHECK(addedOnly && !addedOnly->inventory->counts() && keyed->inventory->counts() && !toText(*addedOnly).contains("carried"));
    CHECK(!parseManifest(uncounted + "remove Take text:{id} {count}\n", error));
    for (const char* wrong : {":pack_Cola", "Cola:", "Cola:pack:Cola"}) // no id, no texts' id, two of them
        CHECK(!parseManifest("inventory Bag\ncatalog IconRow - title=UIManager.Translate\ncatalog +kind Food " + std::string(wrong) + "\n", error));
    const auto keyedCatalog = [&error](const std::string& line) { return parseManifest("inventory Console\n" + line + "\n", error).has_value(); };
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_goods_{}_title"));                                  // pictures by row of nothing
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_goods_title pictures=/Game/"));                     // no {} for the id
    CHECK(!keyedCatalog("catalog - - title=ST_Game: pictures=/Game/") && error.starts_with("line 2: catalog")); // no key at all
    // Several keys, tried in turn: {} in each.
    std::string twoKeys = keyedLines;
    twoKeys.replace(twoKeys.find("_title"), 6, "_title|txt_plans_{}_title").replace(twoKeys.find("_desc"), 5, "_desc|txt_plans_{}_desc");
    const auto either = parseManifest(twoKeys, error);
    CHECK(either && either->inventory->titleKey == "txt_goods_{}_title|txt_plans_{}_title" &&
          either->inventory->describeSuffix == "txt_goods_{}_desc|txt_plans_{}_desc" && toText(*either).contains("|txt_plans_{}_title"));
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_goods_{}_title|txt_plans pictures=/Game/") &&
          !keyedCatalog("catalog - - title=ST_Game:txt_goods_{}_title| pictures=/Game/") &&
          !keyedCatalog("catalog - - title=ST_Game:txt_{}_title describe=txt_{}_desc|plans pictures=/Game/"));
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_{}_title describe=_desc pictures=/Game/"));         // a suffix after a key
    CHECK(!keyedCatalog("catalog - - title=:txt_{}_title pictures=/Game/"));                               // no namespace
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_{}_title pictures=/Game/ pictures=/Other/"));       // an option twice
    CHECK(!keyedCatalog("catalog - - title=ST_Game:txt_{}_title colour=red pictures=/Game/"));             // an unknown option
    const auto byNameAgain = parseManifest(toText(*byName), error);
    CHECK(byNameAgain && byNameAgain->inventory->names() && toText(*byNameAgain) == toText(*byName));
    const auto withIds = parseManifest("inventory BackPackSubsystem\ncarried InventoryInfo ItemId HeldQuantity\n" // an id field
                                       "catalog ItemRow ItemId ItemName ItemDescription Subhead\n"
                                       "give AddProps {count} {tag} false\nremove RemoveProps {count} {tag} true\n", error);
    CHECK(withIds && withIds->inventory->names() && withIds->inventory->tagField == "ItemId");
    CHECK(parseManifest(toText(*withIds), error) && toText(*parseManifest(toText(*withIds), error)) == toText(*withIds));
    // Sections: more catalogs, each with its own catalog, ids, icon and give lines; the main ones stay as they were.
    const auto withSection = parseManifest(toText(*withIds) + "section\ncatalog WeaponRow ItemId BladeName GearDescription BladeType\n"
                                                              "icon Icon\n"
                                                              "carried GetAllWeapons\ngive AddWeapon {tag} true true false false\n"
                                                              "remove RemoveWeapon {tag} true\n", error);
    CHECK(withSection && withSection->inventory->sections.size() == 1 && withSection->inventory->catalogClass == "ItemRow");
    if (!withSection || withSection->inventory->sections.empty())
        return;
    const ManifestInventory& section = withSection->inventory->sections[0];
    CHECK(section.catalogClass == "WeaponRow" && section.tagField == "ItemId" && section.iconField == "Icon");
    CHECK(section.give.function == "AddWeapon" && section.give.args.size() == 5 && withSection->inventory->give.function == "AddProps");
    CHECK(section.carriedFunction == "GetAllWeapons" && section.remove.function == "RemoveWeapon" &&
          withSection->inventory->carriedClass == "InventoryInfo" && withSection->inventory->remove.function == "RemoveProps");
    CHECK(toText(*parseManifest(toText(*withSection), error)) == toText(*withSection));
    CHECK(!parseManifest(toText(*byName) + "ids AC_{row}\n", error)); // no longer read: the catalog line names the id field
    // Unique items: by an enum field of the row and the names of its values.
    const auto withUnique = parseManifest(toText(*byName) + "unique ItemType Book Letter\n", error);
    CHECK(withUnique && withUnique->inventory->unique.size() == 1 && withUnique->inventory->unique[0].second.size() == 2);
    CHECK(toText(*parseManifest(toText(*withUnique), error)) == toText(*withUnique));
    CHECK(!parseManifest(toText(*byName) + "unique ItemType\n", error)); // a field without values
    CHECK(!parseManifest(toText(*handles) + "unique ItemType Book\n", error)); // only items by name read it
    // After a section line, a unique line is the section's.
    const auto sectionUnique = parseManifest(toText(*withSection) + "unique BladeType Legendary\n", error);
    CHECK(sectionUnique && sectionUnique->inventory->unique.empty() && sectionUnique->inventory->sections.back().unique.size() == 1);
    CHECK(sectionUnique && toText(*parseManifest(toText(*sectionUnique), error)) == toText(*sectionUnique));
    // A section without its give line: said as the section's.
    CHECK(!parseManifest(toText(*byName) + "section\ncatalog WeaponRow - BladeName\n", error) && error.starts_with("section 1"));
    // Enemies listed only (no super damage, no killing), and the game asked of each character whether it is an enemy.
    const auto asked = parseManifest("enemies CommonStatSet Health only kill Kill 0\n"
                                     "hostiles - SidesHelper GetSideRelation {pawn} {character} = 2\n", error);
    CHECK(asked && asked->enemies->listOnly && asked->enemies->kill.size() == 1 && asked->enemies->kill[0].function == "Kill" && asked->enemies->kill[0].args.size() == 1);
    CHECK(asked && !asked->enemies->killOnce);
    // once: the kill function is the game's own death, called once.
    const auto once = parseManifest("enemies CommonStatSet Health only once kill Kill 0\n", error);
    CHECK(once && once->enemies->killOnce && once->enemies->listOnly && once->enemies->kill[0].args.size() == 1);
    CHECK(once && toText(*parseManifest(toText(*once), error)) == toText(*once));
    CHECK(!parseManifest("enemies CommonStatSet Health only once\n", error)); // once says how kill is called: it needs one
    CHECK(!parseManifest("enemies CommonStatSet Health once kill Kill 0\n", error)); // and only: no Super damage hitting again
    CHECK(asked->hostiles->equals == "2" && asked->hostiles->args.size() == 2 && asked->hostiles->args[1] == "{character}");
    const auto askedAgain = parseManifest(toText(*asked), error);
    CHECK(askedAgain && askedAgain->enemies->listOnly && askedAgain->hostiles->equals == "2" && toText(*askedAgain) == toText(*asked));
    // The native form: a function of the executable, asked of each character, its number told apart by two limits.
    const std::string standing = "hostiles +0x120>+0x40 exe:0x1234560 enemies=-500 friends=300\n";
    const auto numbered = parseManifest("build 1-2\n" + standing, error);
    CHECK(numbered && !numbered->hostiles && numbered->attitude && numbered->attitude->function == 0x1234560 && numbered->attitude->enemies == -500 &&
          numbered->attitude->friends == 300 && numbered->attitude->path.size() == 2 && toText(*numbered).contains(standing));
    CHECK(!parseManifest(standing, error) && error.contains("build line"));
    using Side = ManifestAttitude::Side;
    const auto side = [&](std::int32_t number) { return numbered->attitude->sideOf(number); };
    CHECK(side(-500) == Side::Enemy && side(-499) == Side::Neutral && side(299) == Side::Neutral && side(300) == Side::Friend);
    const auto friendless = parseManifest("build 1-2\nhostiles +0x40 exe:0x1234560 enemies=-500\n", error);
    CHECK(friendless && friendless->attitude->sideOf(100'000) == Side::Neutral);
    for (const char* bad : {"- exe:0x1234560 enemies=-500", "+0x40 exe:0x1234560", "+0x40 exe:0x1234560 enemies=x", "+0x40 exe:0x1234560 enemies=1 friends=1",
                            "+0x40 exe:1234560 enemies=-500", "+0x40 exe:0x1234560 enemies=1 friends=2 more", "+0x40 exe:0x1234560 enemies=1 friend=2", "+0x40 exe:0x1234560 friends=2"})
        CHECK(!parseManifest(std::string("build 1-2\nhostiles ") + bad + "\n", error) && error.starts_with("line 2: hostiles"));
    const auto listed = parseManifest("hostiles Agent AISubsystem GetEnemies {Agent} 4000\n", error);
    CHECK(listed && listed->hostiles->equals.empty() && listed->hostiles->args.size() == 2);
    // A game driving the world's time itself: its speed pinned.
    const auto timed = parseManifest("speed pin\n", error);
    CHECK(timed && timed->pinSpeed && !parseManifest("game G\n", error)->pinSpeed);
    const auto timedAgain = parseManifest(toText(*timed), error);
    CHECK(timedAgain && timedAgain->pinSpeed && toText(*timedAgain) == toText(*timed));
    CHECK(!parseManifest("speed fast\n", error) && error.starts_with("line 1:"));

    // The rows model (an Unreal 4 RPG): copies of DataTable rows, kept in several array fields of the owner.
    const auto rows = parseManifest("inventory BP_Backpack_C\ncatalog S_ItemRow ID Name\nrows Class Quantity\n"
                                    "slots Pocket1 Pocket2 Pocket3 Pocket4\n"
                                    "give Put_Item_In_Backpack {row} {field:Hero_Gear}\nremove Take_Item_Amount {entry} {count}\n"
                                    "gold BP_Backpack_C Add_Coins_To_Owner {count}\n", error);
    CHECK(rows && rows->inventory->rows() && !rows->inventory->handles() && rows->inventory->slots.size() == 4);
    CHECK(rows->inventory->rowDefinition == "Class" && rows->inventory->rowCount == "Quantity");
    const auto rowsAgain = parseManifest(toText(*rows), error);
    CHECK(rowsAgain && toText(*rowsAgain) == toText(*rows) && rows->inventory->descriptionField.empty());
    CHECK(!parseManifest("catalog S_ItemRow ID Name Description Extra More\n", error) && error.starts_with("line 1: catalog"));
    CHECK(!parseManifest("rows Class\n", error) && error.starts_with("line 1:"));
    // The picture: a field, then hex offsets to the Direct3D texture.
    const auto icon = parseManifest("inventory BP_Backpack_C\ncatalog S_ItemRow ID Name\nrows Class Quantity\nslots P1\n"
                                    "give Add {row}\nremove Remove {entry} {count}\nicon Icon 0x150 0x88 0x28\n", error);
    CHECK(icon && icon->inventory->iconField == "Icon" && icon->inventory->iconPath == (std::vector<std::int32_t>{0x150, 0x88, 0x28}));
    CHECK(icon && parseManifest(toText(*icon), error) && toText(*parseManifest(toText(*icon), error)) == toText(*icon));
    CHECK(!parseManifest("icon Image 150\n", error) && error.starts_with("line 1: icon"));
    // The theme file, written back.
    const auto themed = parseManifest("game My Game\nexe MyGame-Win64-Shipping.exe\nengine unreal5\ntheme MyGame.theme\n", error);
    CHECK(themed && themed->theme == "MyGame.theme" && toText(*themed).contains("theme MyGame.theme\n"));
    // The Character page: shown values and called functions; a label with spaces in quotes; written back as read.
    const auto character = parseManifest("show Level ProgressionSubsystem GetLevel\n"
                                         "button \"Gain a skill point\" ProgressionSubsystem GrantTalentPoints 1\n", error);
    CHECK(character && character->shows.size() == 1 && character->shows[0].label == "Level" && character->calls.size() == 1);
    CHECK(character && character->calls[0].label == "Gain a skill point" && character->calls[0].function == "GrantTalentPoints" &&
          character->calls[0].args == std::vector<std::string>{"1"});
    CHECK(character && toText(*character).contains("button \"Gain a skill point\" ProgressionSubsystem GrantTalentPoints 1\n") &&
          toText(*parseManifest(toText(*character), error)) == toText(*character));
    CHECK(!parseManifest("show Level ProgressionSubsystem GetLevel 3\n", error) && error.starts_with("line 1: show"));
    // A function greyed out while a game value is true, with its reason; written back as read.
    const auto battle = parseManifest("unavailable \"Free camera\" \"In combat\" CombatStateComponent IsFighting\n", error);
    CHECK(battle && battle->conditions.size() == 1 && battle->conditions[0].label == "Free camera" &&
          battle->conditions[0].reason == "In combat" && battle->conditions[0].function == "IsFighting");
    CHECK(battle && toText(*battle).contains("unavailable \"Free camera\" \"In combat\" CombatStateComponent IsFighting\n"));
    CHECK(!parseManifest("unavailable Free camera In combat X Y\n", error) && error.starts_with("line 1: unavailable"));
    CHECK(!parseManifest("button \"Gain a level ProgressionSubsystem GrantLevel\n", error) && error.starts_with("line 1:"));
    // A wait line between a button's calls: its milliseconds checked where the line is read.
    const auto waited = parseManifest("button Save S Gather\nbutton Save wait 2000\nbutton Save S Write text:Slot\n", error);
    CHECK(waited && waited->calls.size() == 3 && waited->calls[1].waits() && waited->calls[1].function == "2000" &&
          !waited->calls[0].waits() && toText(*waited).contains("button Save wait 2000\n"));
    for (const char* bad : {"button Save wait 0\n", "button Save wait 10001\n", "button Save wait 2s\n", "button Save wait 20 1\n",
                            "show Save wait 20\n"})
        CHECK(!parseManifest(bad, error) && error.find("wait <milliseconds") != std::string::npos);
    CHECK(!parseManifest("inventory ItemStoreComponent\ncatalog A B C\ngive G\nremove R\n", error)); // neither model complete
    CHECK(!parseManifest("inventory A B C\n", error) && error.starts_with("line 1:"));
    CHECK(!parseManifest("catalog ItemArchetype ItemTag Title\n", error)); // the other lines are missing
}

static void signaturePatterns()
{
    CHECK((parsePattern("48 8B ?? 05") == std::vector<int>{0x48, 0x8B, -1, 0x05}));
    CHECK((parsePattern("  ? ff	A0 ") == std::vector<int>{-1, 0xFF, 0xA0}));
    CHECK(parsePattern("48 8").empty());
    CHECK(parsePattern("48 GG").empty());
    CHECK(parsePattern("-1").empty());
    CHECK(parsePattern("488B").empty());

    const std::uint8_t memory[] = {0x10, 0x48, 0x8B, 0x77, 0x05, 0x48, 0x8B};
    CHECK(findPattern(memory, parsePattern("48 8B ?? 05")) == memory + 1);
    CHECK(findPattern(memory, parsePattern("48 8B")) == memory + 1);
    CHECK(findPattern(std::span(memory).subspan(2), parsePattern("48 8B")) == memory + 5);
    CHECK(findPattern(memory, parsePattern("8B 05")) == nullptr);
    CHECK(findPattern(memory, std::vector<int>{}) == nullptr);
}

// Found by code review (2026-11-28): each fails on the code before its fix.
static void reviewedMenuCases()
{
    // Erase in a grid's search drops a whole character, not half of "é".
    {
        Menu menu("Pausewand");
        menu.root().grid("Items", "Add", [](Page& page) { page.tile({"Épée", "Weapons"}); }, [](const std::vector<std::size_t>&, int) {});
        menu.toggleOpen();
        CHECK(menu.play("s/aé/e") == '\0' && menu.current().search() == "a");
    }
    // A tile that became locked (a quest item now) is no longer checked after a refill.
    {
        bool locked = false;
        Menu menu("Pausewand");
        menu.root().grid("Items", "Remove", [&](Page& page) { page.tile({"Key", "Misc", "", "", locked}); },
                         [](const std::vector<std::size_t>&, int) {});
        menu.toggleOpen();
        CHECK(menu.play("sc") == '\0' && menu.current().checks().size() == 1);
        locked = true;
        menu.refill();
        CHECK(menu.current().checks().empty());
    }
    // Two copies of one item: a refill keeps the check and the focus on the one chosen, not on both.
    {
        Menu menu("Pausewand");
        menu.root().grid("Items", "Remove", [](Page& page) { page.tile({"Sword", "Weapons"}), page.tile({"Sword", "Weapons"}); },
                         [](const std::vector<std::size_t>&, int) {});
        menu.toggleOpen();
        CHECK(menu.play("sc") == '\0' && menu.current().checks().size() == 1);
        const std::size_t chosen = menu.current().checks().front();
        menu.refill();
        CHECK(menu.current().checks().size() == 1 && menu.current().checks().front() == chosen && menu.current().selected() == chosen);
    }
    // A page made by a dynamic page's fill comes and goes: no pin, no shortcut on its rows.
    {
        bool go = false;
        Menu menu("Pausewand");
        menu.root().dynamic("Saved positions", [&](Page& page) { page.page("Position 1").toggle("Go there", &go); });
        menu.toggleOpen();
        CHECK(menu.play("ssP") == '\0' && menu.pinned().empty());
        CHECK(menu.play("k") == '\0' && !menu.binding());
    }
    // Settings edited in Notepad (CRLF line ends) are put back all the same.
    {
        bool god = false;
        Menu menu("Pausewand");
        menu.page("Player").toggle("Infinite health", &god);
        CHECK(menu.applySettings("Player/Infinite health\ton\r\n") == 1 && god);
    }
    // A game category named "Recent" (or "Favorites") is the game's own when the menu's is not there.
    {
        Menu menu("Pausewand");
        menu.root().grid("Items", "Add", [](Page& page) {
            page.tile({"Fresh bread", "Recent"});
            page.tile({"Old sword", "Weapons"});
        }, [](const std::vector<std::size_t>&, int) {});
        menu.toggleOpen();
        CHECK(menu.play("sn") == '\0' && menu.current().groups()[menu.current().group()].first == "Recent");
        CHECK(menu.current().visible().size() == 1);
    }
}

// A module that did not start this session (signature not found, DLL missing): what the player set for it is kept.
static void settingsOfAbsentModules()
{
    bool health = false;
    Menu menu("Pausewand");
    menu.page("Player").toggle("Infinite health", &health);
    const std::string previous = "Player/Infinite health\toff\nPlayer/Infinite health#shortcut\tF5\n"
                                 "Survival/Infinite movement\ton\r\nSurvival/Infinite movement#pinned\ton\nItems/#quantity\t10\n";
    health = true;
    // Its own rows written as they are now (the shortcut taken away since is gone), the absent module's lines kept.
    CHECK(menu.settings(previous) == "Items/#quantity\t10\nPlayer/Infinite health\ton\n"
                                     "Survival/Infinite movement\ton\nSurvival/Infinite movement#pinned\ton\n");

    // A label with a # of its own: its old line replaced too, not kept beside the new one.
    bool slot = false;
    Menu slots("Pausewand");
    slots.page("Player").toggle("Slot #2", &slot);
    CHECK(slots.settings("Player/Slot #2\ton\nPlayer/Slot #2#pinned\ton\n") == "Player/Slot #2\toff\n");
}

// Text to and from UTF-16: past ASCII, past 16 bits, and one that is not UTF-16.
static void utf16()
{
    CHECK(xm::narrowed(std::u16string_view(u"\u00e9\u4e2d\U0001F600")) == "\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80");
    CHECK(xm::widened("\xC3\xA9\xF0\x9F\x98\x80") == L"\u00e9\U0001F600" && xm::widened("").empty() && xm::narrowed(std::wstring_view()).empty());
    CHECK(xm::narrowed(std::wstring_view(L"\xD83D", 1)) == "\xEF\xBF\xBD");
}

// Theme and manifest cases found by code review (2026-11-28).
static void reviewedFileCases()
{
    std::string error;
    // A key followed only by spaces: an error, not an exception that would end the game.
    CHECK(!parseTheme("accent    \n", error) && error == "line 1: accent needs a value");
    // Not a number of pixels nor ems.
    CHECK(!parseTheme("radius.card nan\n", error) && error.starts_with("line 1: radius.card"));
    CHECK(!parseTheme("display.tracking nan\n", error) && error.starts_with("line 1: display.tracking"));
    // Running text larger for a narrow face; out of 0.8 to 1.5 refused.
    const auto larger = parseTheme("text.scale 1.07\n", error);
    CHECK(larger && larger->textScale == 1.07f);
    CHECK(!parseTheme("text.scale 3\n", error) && error.starts_with("line 1: text.scale"));
    // Trailing spaces after a manifest value are not part of it.
    const auto spaced = parseManifest("game Test \nexe Game.exe \nengine unreal5\nprocessevent 76 \n", error);
    CHECK(spaced && spaced->exe == "Game.exe" && spaced->game == "Test" && spaced->processEventSlot == 76);
    // The word count said as it is: at least, or one or two.
    CHECK(!parseManifest("inventory A B C\n", error) && error == "line 1: inventory takes 1 or 2 words");
    CHECK(!parseManifest("give\n", error) && error == "line 1: give takes at least 1 words");
}

// The build of a game's executable, and the manifest's build line: a game updated since its manifest is told.
static void gameBuilds()
{
    const std::filesystem::path exe = std::filesystem::temp_directory_path() / "pausewand_build_test.exe";
    std::string bytes(0x200, '\0');
    bytes[0] = 'M', bytes[1] = 'Z';
    bytes[0x3C] = 0x40;                                         // e_lfanew
    std::memcpy(bytes.data() + 0x40, "PE\0\0", 4);
    const std::uint32_t linked = 0x6754A3F1;                    // IMAGE_FILE_HEADER::TimeDateStamp, 8 bytes in
    std::memcpy(bytes.data() + 0x48, &linked, 4);
    std::ofstream(exe, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    CHECK(exeBuild(exe) == "6754A3F1-512");
    std::ofstream(exe, std::ios::binary) << "not an executable";
    CHECK(exeBuild(exe).empty());
    CHECK(exeBuild(exe.parent_path() / "missing.exe").empty());
    std::error_code ignored;
    std::filesystem::remove(exe, ignored);

    std::string error;
    const auto manifest = parseManifest("game Test\nexe Game.exe\nengine unreal5\nbuild 6754A3F1-512\n", error);
    CHECK(manifest && manifest->build == "6754A3F1-512" && toText(*manifest).contains("\nbuild 6754A3F1-512\n"));
    CHECK(toText(*parseManifest(toText(*manifest), error)) == toText(*manifest));
}

// A value line whose label is quoted names its switch whole ("No sword skill cooldown"), where a plain one is
// "Infinite <label>"; it is written back quoted.
static void wholeValueLabels()
{
    std::string error;
    const auto manifest = parseManifest(
        "hold \"No sword skill cooldown\" ProgressAttributeSet BladeCooldownScale gas =0\n"
        "hold Health HeroAttributeSet Health gas MaxHealth\n", error);
    CHECK(manifest && manifest->values.size() == 2);
    const ManifestValue& cooldown = manifest->values[0];
    CHECK(cooldown.whole && cooldown.label == "No sword skill cooldown" && cooldown.owner == "ProgressAttributeSet" &&
          cooldown.field == "BladeCooldownScale" && cooldown.constant == 0.0);
    CHECK(cooldown.switchText() == "No sword skill cooldown");
    CHECK(!manifest->values[1].whole && manifest->values[1].switchText() == "Infinite Health");
    CHECK(toLine(cooldown) == "hold \"No sword skill cooldown\" ProgressAttributeSet BladeCooldownScale gas =0");

    // An effect line too: its quoted label is its switch's whole text, shared with values of the same text.
    const auto effects = parseManifest("hold \"No skill cooldown\" +effect AbilitySystemComponent GE_SkillCooldown_C\n"
                                       "hold Movement +effect AbilitySystemComponent GE_StepCost_C\n", error);
    CHECK(effects && effects->effects.size() == 2);
    const ManifestEffect& cooldownEffect = effects->effects[0];
    CHECK(cooldownEffect.whole && cooldownEffect.label == "No skill cooldown" && cooldownEffect.owner == "AbilitySystemComponent" &&
          cooldownEffect.effectClass == "GE_SkillCooldown_C" && cooldownEffect.switchText() == "No skill cooldown");
    CHECK(!effects->effects[1].whole && effects->effects[1].switchText() == "Infinite Movement");
    CHECK(toLine(cooldownEffect) == "hold \"No skill cooldown\" +effect AbilitySystemComponent GE_SkillCooldown_C");
    CHECK(!cooldownEffect.grant);
    // A grant line: the effect applied while its switch is on.
    const auto granted = parseManifest("hold \"No fall damage\" +grant AbilitySystemComponent GE_SoftLanding_C\n", error);
    CHECK(granted && granted->effects.size() == 1 && granted->effects[0].grant && granted->effects[0].switchText() == "No fall damage");
    CHECK(granted && toLine(granted->effects[0]) == "hold \"No fall damage\" +grant AbilitySystemComponent GE_SoftLanding_C");
}

// Super damage kills on the first hit (the game sees 0 and runs its death).
static void enemyHealthRule()
{
    using xm::unreal::killedByHit;
    CHECK(killedByHit(10859, 10500)); // lost anything: killed
    CHECK(!killedByHit(1000, 1000));  // nothing lost: left as it is
    CHECK(!killedByHit(900, 950));    // healed: left as it is
    CHECK(!killedByHit(50, 0));       // dead: left to the game
}

// The detail lines: numbers read from an item's definition, shown with its description under a label (one field, or
// two for a range); they round-trip, in order, and a line without a field is refused.
static void detailLines()
{
    std::string error;
    const auto manifest = parseManifest("inventory ItemStoreComponent\nitems ListItems 16 0 8\ncatalog ThingDataAsset ItemKey ItemTitle\n"
                                        "handle ItemFunctionLibrary MakeItemHandle {owner} {definition} 0\n"
                                        "give GiveItem {handle} {count} false\nremove TakeItem {handle} {count}\n"
                                        "detail Weight ItemMass\ndetail \"Base damage\" Blade_Damage_Min Blade_Damage_Max\n", error);
    CHECK(manifest && manifest->inventory && manifest->inventory->details.size() == 2);
    const auto& details = manifest->inventory->details;
    CHECK(details[0].label == "Weight" && details[0].fields == std::vector<std::string>{"ItemMass"});
    CHECK(details[1].label == "Base damage" && details[1].fields == (std::vector<std::string>{"Blade_Damage_Min", "Blade_Damage_Max"}));
    CHECK(toText(*manifest).contains("detail Weight ItemMass\ndetail \"Base damage\" Blade_Damage_Min Blade_Damage_Max\n"));
    CHECK(!parseManifest("detail Weight\n", error) && error.starts_with("line 1: detail"));
    CHECK(!parseManifest("detail Damage A B C\n", error) && error.starts_with("line 1: detail"));
    // A listed catalog's: each item's number by its id, one label's lines adding up, written as one.
    const std::string listed = "inventory Bag\ncatalog IconRow - title=TextLibrary.Translate\n";
    const std::string calls = "catalog +kind Food Bread,Medkit,Rifle\ncarried BagLibrary GetCount {tag}\ngive Add text:{id} {count}\n";
    const auto numbered = parseManifest(listed + calls + "detail Weight Bread=0.2,Medkit=0.1\ndetail Weight Rifle=3.3\n", error);
    CHECK(numbered && numbered->inventory->details.size() == 1 && numbered->inventory->details[0].values.size() == 3 &&
          numbered->inventory->details[0].values.at("Rifle") == 3.3 && toText(*numbered).contains("detail Weight Bread=0.2,Medkit=0.1,Rifle=3.3\n"));
    for (const char* wrong : {"detail Weight Bread=heavy\n", "detail Weight Bread=\n", "detail Weight =1\n", "detail Weight Bread=1,\n",
                              "detail Weight Bread=1,Bread=2\n", "detail Weight Bread=1 Medkit=2\n", "detail Weight Bread=inf\n"})
        CHECK(!parseManifest(listed + wrong, error) && error.starts_with("line 3: detail"));
    CHECK(!parseManifest(listed + "detail Weight Mass\ndetail Weight Bread=1\n", error) && error.starts_with("line 4: detail")); // a field's label
    CHECK(!parseManifest("detail Weight Bread=1\n", error) && error.starts_with("line 1: detail")); // no listed catalog
}

// An item's detail as the player reads it: whole numbers plain, others with two decimals at most, a comma in the
// languages that write one, and a range with a dash.
static void detailText()
{
    using xm::unreal::detailText;
    CHECK(detailText({2.2}, "fr") == "2,2" && detailText({2.2}, "en") == "2.2" && detailText({2.0}, "fr") == "2");
    CHECK(detailText({0.126}, "de") == "0,13" && detailText({740.0}, "en") == "740");
    CHECK(detailText({44.0, 63.0}, "fr") == "44\xE2\x80\x93" "63"); // an en dash between
    CHECK(detailText({}, "en").empty());
}

// What is shipped and what the player made, kept apart: reads look in the player's store first, then in the shipped
// one; writes go to the player's only, so that an update replacing the shipped file loses nothing. The first time, what
// an older version kept in the shipped file (everything but modules/) moves to the player's store, once.
static void layeredFiles()
{
    const auto dir = std::filesystem::temp_directory_path() / L"pausewand_layers_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string error;
    xm::Store shipped;
    CHECK(shipped.open(dir / L"Pausewand.pak", error));
    shipped.write("modules/unreal_values.dll", "dll");
    shipped.write("settings/LanternKeeper.txt", "language fr");
    shipped.write("teleport/LanternKeeper.txt", "Camp 1 2 3");
    xm::Store player;
    CHECK(player.open(dir / L"player.pak", error));

    xm::Layers files(shipped, player);
    CHECK(files.migrate() == 2); // settings and teleport, not the module
    CHECK(player.read("teleport/LanternKeeper.txt") == "Camp 1 2 3" && !player.read("modules/unreal_values.dll"));
    CHECK(files.migrate() == 0); // once only: the player's store says it is in the current format
    files.write("teleport/LanternKeeper.txt", "Camp 1 2 3\nTower 4 5 6");
    CHECK(shipped.read("teleport/LanternKeeper.txt") == "Camp 1 2 3");           // the shipped file is never written
    CHECK(files.read("teleport/LanternKeeper.txt") == "Camp 1 2 3\nTower 4 5 6"); // the player's comes first
    CHECK(files.read("modules/unreal_values.dll") == "dll");                     // the shipped one beneath
    // Each name once, from both: a module listing its files sees the shipped and the player's together.
    CHECK(files.list("teleport/") == std::vector<std::string>{"teleport/LanternKeeper.txt"});
    CHECK(files.list().size() == 4 && files.list().front() == "modules/unreal_values.dll"); // with the format mark
    // A player's store made before (no format mark, but files): kept as it is, nothing copied over it.
    xm::Store older;
    CHECK(older.open(dir / L"older.pak", error));
    older.write("teleport/LanternKeeper.txt", "Mine");
    xm::Layers again(shipped, older);
    CHECK(again.migrate() == 0 && older.read("teleport/LanternKeeper.txt") == "Mine");
    std::filesystem::remove_all(dir);
}

// The each lines: a function called on every object of a class (that class exactly) while a switch is on, with the
// arguments after "/" when it goes off; lines with one label share the switch. They round-trip; a line without a
// function is refused.
static void eachLines()
{
    std::string error;
    // "when": a function of the object, true for the ones to act on (a character present in the world).
    const auto manifest = parseManifest("each Invisibility GuardAIAgent SetSensesEnabled false / true if HasPawn\n"
                                        "each Invisibility GuardAIAgent ResetSenses true if HasPawn\n"
                                        "each \"Calm animals\" AnimalAgent SetCalm 1\n", error);
    CHECK(manifest && manifest->eaches.size() == 3);
    const auto& first = manifest->eaches[0];
    CHECK(first.label == "Invisibility" && first.objectClass == "GuardAIAgent" && first.function == "SetSensesEnabled");
    CHECK(first.onArgs == std::vector<std::string>{"false"} && first.offArgs == std::vector<std::string>{"true"} && first.restores);
    CHECK(first.conditions[0].asked == "HasPawn");
    CHECK(manifest->eaches[1].onArgs == std::vector<std::string>{"true"} && !manifest->eaches[1].restores &&
          manifest->eaches[1].conditions[0].asked == "HasPawn");
    CHECK(manifest->eaches[2].label == "Calm animals" && manifest->eaches[2].conditions.empty());
    // Factors given as the difference to add, in the game's own unit.
    const auto added = parseManifest("each \"Damage dealt\" Lib> AddStat {pawn} 9 {add*10000} amounts=1,1.5,2\n", error);
    CHECK(added && added->eaches[0].multiplies() && ManifestEach::addedUnit(added->eaches[0].onArgs[2]) == 10000.0 && toText(*added).contains("{add*10000} amounts=1,1.5,2"));
    CHECK(ManifestEach::addedUnit("{add*-10000}") == -10000.0 && !ManifestEach::addedUnit("{add*0}") && !ManifestEach::addedUnit("{amount}") && !ManifestEach::addedUnit("{add*x}"));
    CHECK(!parseManifest("each Dealt Lib> AddStat {pawn} 9 {add*10000} amounts=0,1,2\n", error)); // not factors
    CHECK(!parseManifest("each Dealt StatHolder AddStat 9 {add*10000} amounts=1,2\n", error) && error.contains("one object")); // a class's objects
    const auto addedSwitch = parseManifest("each Critical Lib> AddStat {pawn} 9 {add*10000}\n", error);
    CHECK(addedSwitch && addedSwitch->eaches[0].restores && addedSwitch->eaches[0].amounts.empty() && parseManifest(toText(*addedSwitch), error)->eaches[0].restores);
    CHECK(!parseManifest("each Critical Lib> AddStat {pawn} 9 {add*10000} unless=Lib>HasStat({pawn},9)\n", error));
    // A condition asked of a library, in one word: as its words apart.
    const auto around = parseManifest("each \"Auto loot\" Herb_C+ Lib>Gather {pawn} near 3 if bThere\n", error); // a library's, for each one near
    CHECK(around && around->eaches.size() == 1 && around->eaches[0].function == "Lib>Gather" && around->eaches[0].nearMetres == 3 &&
          around->eaches[0].onArgs == std::vector<std::string>{"{pawn}"});
    // Several conditions, each holding; only what is in front of the character.
    const std::string both = "each \"Auto loot\" Herb_C+ Lib>Gather {pawn} near 3 ahead if bThere unless Lib>Fights {pawn}\n";
    const auto two = parseManifest(both, error);
    CHECK(two && two->eaches[0].nearAhead && !around->eaches[0].nearAhead && two->eaches[0].conditions.size() == 2 &&
          !two->eaches[0].conditions[0].negated && two->eaches[0].conditions[0].args.empty() && two->eaches[0].conditions[1].negated &&
          two->eaches[0].conditions[1].asked == "Lib>Fights" && toText(*two).contains(both));
    const auto spoken = parseManifest("each \"Auto loot\" Herb_C+ Lib>Gather {pawn} near 3 ahead if bThere unless=Lib>Fights({pawn})\n", error);
    CHECK(two && spoken && toText(*spoken) == toText(*two));
    CHECK(!parseManifest("each A Herb_C Take near 3 if unless bGone\n", error) && !parseManifest("each A Herb_C Take near ahead\n", error) &&
          !parseManifest("each A Herb_C Take near 3 behind\n", error) && !parseManifest("each A Herb_C Take near 3 if bThere unless\n", error));
    for (const char* half : {"Lib> Gather {pawn}", ">Gather {pawn}", "Gather {pawn} off=Lib>", "Gather {pawn} off=>Leave"}) // a class or a function missing
        CHECK(!parseManifest(std::format("each Herbs Herb_C+ {}\n", half), error));
    const auto oneWord = parseManifest("each Calm Lib> Set {pawn} 3 / {pawn} 0 unless=Lib>Count({pawn},3) <2\n", error);
    const auto apart = parseManifest("each Calm Lib> Set {pawn} 3 / {pawn} 0 unless Lib>Count {pawn} 3 <2\n", error);
    CHECK(oneWord && apart && oneWord->eaches[0].conditions[0].args.size() == 2 && oneWord->eaches[0].conditions[0].below && toText(*oneWord) == toText(*apart));
    CHECK(!parseManifest("each Calm Lib> Set {pawn} 3 / {pawn} 0 unless=Count\n", error) && error.contains("unless="));
    const std::string text = toText(*manifest);
    CHECK(text.contains("each Invisibility GuardAIAgent SetSensesEnabled false / true if HasPawn\n") &&
          text.contains("each \"Calm animals\" AnimalAgent SetCalm 1\n"));
    // One object reached from a class's: a sky's timeline, stopped then given its rate back.
    const auto one = parseManifest("each \"Freeze time\" Sky_C>DayTimer SetPlayRate 0 / 0.5\n", error);
    CHECK(one && one->eaches.size() == 1 && one->eaches[0].objectClass == "Sky_C>DayTimer" && one->eaches[0].restores &&
          one->eaches[0].offArgs == std::vector<std::string>{"0.5"});
    // amounts=: a choice of those, {amount} the one chosen, the first given back.
    const auto far = parseManifest("each \"Camera distance\" HeroCamera_C AddDistance name:Far {amount} 0.5 amounts=0,100,250\n", error);
    CHECK(far && far->eaches.size() == 1 && (far->eaches[0].amounts == std::vector<std::string>{"0", "100", "250"}) && far->eaches[0].restores &&
          (far->eaches[0].onArgs == std::vector<std::string>{"name:Far", "{amount}", "0.5"}) && far->eaches[0].offArgs == far->eaches[0].onArgs &&
          toText(*far).contains("each \"Camera distance\" HeroCamera_C AddDistance name:Far {amount} 0.5 amounts=0,100,250\n"));
    CHECK(!parseManifest("each Far HeroCamera_C AddDistance 1 amounts=0,100\n", error) && error.contains("amounts="));
    CHECK(!parseManifest("each Far HeroCamera_C AddDistance {amount} amounts=0\n", error));
    // Factors (the first 1): one number for every line of the label, so the same amounts; additions go by their place.
    const std::string faster = "each Fast Hero_C SetSpeed {amount} amounts=1,1.5,2\n";
    CHECK(parseManifest(faster + "each Fast Horse_C SetSpeed {amount} amounts=1,1.5,2\neach Fast Hero_C Wake\n", error));
    CHECK(!parseManifest(faster + "each Fast Horse_C SetSpeed {amount} amounts=1,2,3\n", error) && error.contains("each Fast"));
    CHECK(!parseManifest("each Fast Horse_C Push {amount} amounts=0,50,100\n" + faster, error) && error.contains("each Fast"));
    CHECK(parseManifest("each Far A_C Add {amount} amounts=0,1\neach Far B_C Add {amount} amounts=0,100\n", error));
    // off=: another function when the switch goes off, with the same arguments, or those after "/".
    for (const char* line : {"each Invisibility Console> StopSense 32 off=StartSense\n", "each Lamp Lamp_C TurnOn 5 / 0 off=TurnOff if IsWired\n"}) {
        const auto pair = parseManifest(line, error);
        CHECK(pair && pair->eaches[0].restores && toText(*pair).contains(line));
    }
    const auto sense = parseManifest("each Invisibility Console> StopSense 32 off=StartSense\n", error);
    CHECK(sense && sense->eaches[0].offFunction == "StartSense" && sense->eaches[0].offArgs == sense->eaches[0].onArgs &&
          sense->eaches[0].onArgs == std::vector<std::string>{"32"});
    CHECK(!parseManifest("each Lamp Lamp_C TurnOn off=\n", error) && error.contains("off=<function>"));
    CHECK(!parseManifest("each Lamp Lamp_C TurnOn off=TurnOff 5\n", error) && error.contains("off=<function>"));
    CHECK(!parseManifest("each Lamp Lamp_C Dim {amount} off=TurnOff amounts=0,1\n", error) && error.contains("off=<function>"));
    // A count kept topped up: the condition asks another object (Class>Function) for a number, held while below n.
    const std::string topUp = "each \"Infinite medkits\" Console> AddItem text:Medkit 1 if Library>CountOf {pawn} text:Medkit <5\n";
    const auto stocked = parseManifest(topUp, error);
    CHECK(stocked && stocked->eaches[0].conditions[0].asked == "Library>CountOf" && stocked->eaches[0].conditions[0].below == 5.0 &&
          (stocked->eaches[0].conditions[0].args == std::vector<std::string>{"{pawn}", "text:Medkit"}) && toText(*stocked).contains(topUp));
    CHECK(!parseManifest("each Stock Console> AddItem 1 if Library>CountOf <five\n", error) && error.contains("<number"));
    const std::string carriedOnly = "each Ammo Console> AddItem text:Round 30 if Library>CountOf {pawn} text:Round 0<120\n";
    const auto carried = parseManifest(carriedOnly, error);
    CHECK(stocked && !stocked->eaches[0].conditions[0].above && carried && carried->eaches[0].conditions[0].above == 0.0 &&
          carried->eaches[0].conditions[0].below == 120.0 && carried->eaches[0].conditions[0].args.size() == 2 && toText(*carried).contains(carriedOnly));
    CHECK(!parseManifest("each Stock Console> AddItem 1 if Library>CountOf 9<5\n", error) && error.contains("number<number"));
    const auto argument = parseManifest("each Stock Console> AddItem 1 if Library>CountOf text:a<b\n", error);
    CHECK(argument && !argument->eaches[0].conditions[0].below && argument->eaches[0].conditions[0].args.size() == 1);
    CHECK(!parseManifest("each Stock Console> AddItem 1 if Library> <5\n", error) && error.contains("a class and a function"));
    // A number kept natively in the character, among the arguments.
    CHECK((pawnPath("{pawn>+0x230>+0x90>+0x44}") == std::vector<std::int32_t>{0x230, 0x90, 0x44}) && pawnPath("{pawn>+0x8}")->size() == 1);
    for (const char* wrong : {"{pawn}", "{pawn>}", "{pawn>0x8}", "{pawn>+8}", "{pawn>+0x8>}", "{pawn>+0x8", "{pawn>+0x20000}", "+0x8"})
        CHECK(!pawnPath(wrong));
    const std::string mend = "each \"No wear\" Console> Mend {pawn>+0x230>+0x44} -1000\n";
    const auto mended = parseManifest(mend, error);
    CHECK(mended && mended->eaches[0].onArgs.size() == 2 && toText(*mended).contains(mend));
    CHECK(!parseManifest("each \"No wear\" Console> Mend {pawn>0x230}\n", error) && error.contains("{pawn>+0x230"));
    CHECK(!parseManifest("each A Console> Mend if Has {pawn>x}\n", error));
    // Native code of the executable, called for each object: its address, its words, and a condition on the object's bits.
    const std::string take = "each \"Auto loot\" Item_C exe:0x123450 with=exe:0xABCD10,out,{pawn>+0x230>+0x8},{this>+0x310>+0x40>+0x0},true,-3 "
                             "near 5 unless {this>+0x310>+0x41}&2\n";
    const auto taking = parseManifest("build 1234-5678\n" + take, error);
    CHECK(taking && taking->eaches[0].native() && taking->eaches[0].onArgs.size() == 6 && taking->eaches[0].nearMetres == 5 &&
          taking->eaches[0].conditions[0].negated && toText(*taking).contains(take));
    CHECK(!parseManifest(take, error) && error.contains("need a build line"));
    CHECK(parseManifest("build 1234-5678\neach A Item_C exe:0x12\n", error));
    CHECK(parseManifest("build 1234-5678\neach A Item_C exe:0x12 with=1,2,3,4,5,6,7,8\n", error)); // as many as it takes
    CHECK(exeAddress("exe:0x123450") == 0x123450u && !exeAddress("exe:0x") && !exeAddress("exe:0x0") && !exeAddress("0x123450"));
    // Auto loot's own: each item of a bag, by the game's table of items.
    const std::string bag = "each \"Auto loot\" Item_C exe:0x123450 with=exe:0xABCD10,out,{pawn>+0x230>+0x8},{item},true loot=bodies "
                            "items={this>+0x310>+0x90}/24 entries=0xABCD20&0xFFFFFF[1024/96].0x8 id=+0x28@0xABCD30/32 needs=+0x30&4 "
                            "quest=+0x31&8 full={pawn>+0x230>+0x1A4} load={pawn>+0x230>+0x1A8} limit={exe>+0xABCD40>+0x18} count=+0x34 near 5 unless IsAlive\n";
    const auto looting = parseManifest("build 1234-5678\n" + bag, error);
    CHECK(looting && looting->eaches[0].loot && toText(*looting).contains(bag));
    if (looting && looting->eaches[0].loot) {
        const EachLoot& loot = *looting->eaches[0].loot;
        CHECK(loot.source == *xm::loot::sourceNamed("bodies") && (loot.items == std::vector<std::int32_t>{0x310, 0x90}) && loot.stride == 24);
        CHECK(loot.entries.table == 0xABCD20 && loot.entries.mask == 0xFFFFFF && loot.entries.block == 1024 && loot.entries.stride == 96 &&
              loot.entries.first == 0x8);
        CHECK(loot.id.table == 0xABCD30 && loot.id.path == std::vector<std::int32_t>{0x28} && loot.needs && loot.needs->mask == 4 && loot.quest &&
              loot.quest->path == std::vector<std::int32_t>{0x31} && loot.full && loot.full->path.size() == 2);
        CHECK(loot.load && !loot.load->exe && loot.load->path == (std::vector<std::int32_t>{0x230, 0x1A8}) && loot.limit && loot.limit->exe &&
              loot.limit->path == (std::vector<std::int32_t>{0xABCD40, 0x18}) && loot.count && loot.count->path == std::vector<std::int32_t>{0x34});
    }
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {"loot=bodies", "loot=pockets"}, {"{item},", ""}, {"{item}", "{item},{item}"}, {" near 5", ""}, {"/24 ", " "}, {"&0xFFFFFF", ""},
             {"[1024/96]", "[96]"}, {"id=+0x28@0xABCD30/32 ", ""}, {"needs=+0x30&4", "needs=+0x30"}, {"needs=+0x30&4", "loot=ground"}, {"quest=+0x31&8", "quest=always"},
             {"full={pawn>", "full={this>"}, {"full={pawn>", "full={exe>"}, {"full={pawn>+0x230>+0x1A4} ", ""}, {"load={pawn>+0x230>+0x1A8} ", ""}, {"{exe>+0xABCD40>", "{exe>+0xABCD40"}, {"count=+0x34", "count=Many"}}) {
        std::string wrong = bag;
        wrong.replace(wrong.find(from), from.size(), to);
        CHECK(!parseManifest("build 1234-5678\n" + wrong, error) && error.contains("loot="));
    }
    CHECK(!parseManifest("build 1234-5678\neach A Item_C exe:0x12 with={item}\n", error)); // an item only with loot=
    // An object that is itself an item, named in the catalog, or all of one type.
    const std::string thing = "each \"Auto loot\" Thing_C+ Take {pawn} loot=ground item=RowName types=Weapons,Raw_food owned=Theirs? "
                              "grades=Rarity:Common,Less_common combat=Fights? near 5\neach \"Auto loot\" Coin_C Take loot=ground type=Money near 5\n";
    const auto things = parseManifest(thing, error);
    CHECK(things && things->eaches.size() == 2 && toText(*things).contains(thing));
    if (things && things->eaches.size() == 2) {
        const EachLoot& loot = *things->eaches[0].loot;
        CHECK(!loot.bag() && loot.item == "RowName" && loot.types == (std::vector<std::string>{"Weapons", "Raw food"}) && loot.owned == "Theirs?" &&
              loot.gradeField == "Rarity" && loot.grades == (std::vector<std::string>{"Common", "Less common"}) && loot.combat == "Fights?" &&
              things->eaches[0].onArgs.size() == 1 && things->eaches[1].loot->type == "Money");
    }
    for (const char* wrong : {"loot=ground near 5", "loot=ground item=A type=B near 5", "loot=ground type=B grades=C:D near 5", "loot=ground item=A types=,B near 5",
                              "loot=ground item=A grades=C near 5", "loot=ground item= near 5", "loot=ground item=A", "loot=ground item=A needs=+0x30&4 near 5", "loot=ground item=A quest=always near 5", "loot=ground quest=+0x31&8 near 5",
                              "loot=ground quest=always grades=C:D near 5"})
        CHECK(!parseManifest(std::format("each A Item_C Take {}\n", wrong), error) && error.contains("loot="));
    // A bag whose list the engine describes: each row given to a function of the character's.
    const std::string crate = "each \"Auto loot\" Crate_C+ Pack>Move_Item {item} - 0 {bag} false loot=chests items=Inside/Slots item=Kind types=Raw_food "
                              "grades=Rarity:Common,Rare money=Sort:7 leave=Locked?,On_open at=Lid combat=Fights? near 5\n";
    const auto crates = parseManifest(crate, error);
    CHECK(crates && crates->eaches[0].loot && toText(*crates).contains(crate));
    if (crates && crates->eaches[0].loot) {
        const EachLoot& loot = *crates->eaches[0].loot;
        CHECK(loot.bag() && loot.items.empty() && loot.rows == "Inside/Slots" && loot.item == "Kind" && loot.money && loot.money->field == "Sort" && loot.money->value == 7 &&
              loot.at == "Lid" && loot.leave == (std::vector<std::string>{"Locked?", "On_open"}) && crates->eaches[0].onArgs.size() == 5);
    }
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {"Pack>Move", "Move"}, {"Pack>Move_Item", ">Move"}, {"Pack>Move_Item", "Pack>"}, {"{item} ", ""}, {"{bag}", "{item}"}, {"Inside/Slots", "Slots"},
             {"Inside/Slots", "Inside/"}, {"item=Kind ", ""}, {"Sort:7", "Sort"}, {"Sort:7", "Sort:256"}, {"Locked?,", ","}, {"at=Lid", "at="}, {"at=Lid", "type=Food"}, {"{bag}", "{item/}"}, {"{item}", "{item>}"},
             {"at=Lid", "quest=always"}, {"combat=Fights?", "combat=Fights>"}, {"combat=Fights?", "combat=>Any"}, {"at=Lid", "open=Draw,"}, {"Inside/Slots", "Inside/()"}, {"at=Lid", "full={pawn>+0x8}"}}) {
        std::string wrong = crate;
        wrong.replace(wrong.find(from), from.size(), to);
        CHECK(!parseManifest(wrong, error) && error.contains("loot="));
    }
    // The same, its list a function's answer once what it holds is drawn, taken by a class's function.
    const std::string cask = "each \"Auto loot\" Cask_C+ Stores>Move with=1,{bag},{pawn/Pack},{item>Find},{item/Count} loot=chests items=Inside/Listed() "
                             "open=Draw,2 item=Kind money=Sort:7 quest=Rarity:8 owned=Theirs leave=Locked,Hook/Quests combat=Fights>Any full=Pack/TooMuch load=Pack/Held limit=Pack/Most count=Many near 5 if Hook/Enabled\n";
    const auto casks = parseManifest(cask, error);
    CHECK(casks && casks->eaches[0].loot && toText(*casks).contains(cask));
    if (casks && casks->eaches[0].loot) {
        const EachLoot& loot = *casks->eaches[0].loot;
        CHECK(loot.bag() && loot.answered() && loot.open == (std::vector<std::string>{"Draw", "2"}) && loot.questIs && loot.questIs->field == "Rarity" &&
              loot.questIs->value == 8 && loot.full && loot.full->field == "Pack/TooMuch" && loot.load && loot.load->field == "Pack/Held" && loot.limit && loot.count && loot.count->field == "Many" && loot.owned == "Theirs" && casks->eaches[0].onArgs.size() == 5 && !crates->eaches[0].loot->answered());
    }
    // A weight the game keeps nowhere: a function of an object of the character's gives it.
    const auto weighed = [&](std::string_view load) {
        return parseManifest(std::format("each A Item_C Take loot=ground item=A full=Heavy load={} limit=Pack/Most near 5\n", load), error);
    };
    CHECK(weighed("Pack/Weight()") && weighed("Pack/Weight()")->eaches[0].loot->load->field == "Pack/Weight()");
    for (const char* wrong : {"Weight()", "Pack/()", "/Weight()", "()", "Pack//()"})
        CHECK(!weighed(wrong) && error.contains("load="));
    CHECK(ManifestEach::inWord("{item>Find}", ManifestEach::kItemAsked) == "Find" && !ManifestEach::inWord("{item>}", ManifestEach::kItemAsked) &&
          !ManifestEach::inWord("{item>Find", ManifestEach::kItemAsked) && !ManifestEach::inWord("{item/Find}", ManifestEach::kItemAsked));
    CHECK(parseManifest("each A Item_C Take loot=ground item=A quest=Rarity:8 near 5\n", error));
    CHECK(!parseManifest("each A Item_C Take loot=ground type=A quest=Rarity:8 near 5\n", error) && error.contains("loot="));
    for (const char* alone : {"money=Sort:7", "leave=Locked?", "at=Lid", "open=Draw"}) // a bag's words
        CHECK(!parseManifest(std::format("each A Item_C Take loot=ground item=A {} near 5\n", alone), error) && error.contains("loot="));
    const auto errand = parseManifest("each \"Auto loot\" Errand_C+ Take loot=ground quest=always owned=Theirs? near 5\n", error);
    CHECK(errand && errand->eaches[0].loot && errand->eaches[0].loot->allQuest && !errand->eaches[0].loot->quest);
    CHECK(!parseManifest(thing + "each \"Auto loot\" Other_C Take near 5\n", error) && error.contains("without loot="));
    const auto bits = nativeBits("{this>+0x310>+0x41}&2");
    CHECK(bits && (bits->path == std::vector<std::int32_t>{0x310, 0x41}) && bits->mask == 2);
    for (const char* wrong : {"{this>+0x8}", "{this>+0x8}&", "{this>+0x8}&0", "{pawn>+0x8}&2", "{this>8}&2"})
        CHECK(!nativeBits(wrong));
    for (const char* wrong : {"exe:0x", "exe:12", "exe:0x12 1", "exe:0x12 with=", "exe:0x12 with=text:a", "exe:0x12 with=1.5", "exe:0x12 with=1,,2",
                              "exe:0x12 with=1,2,3,4,5,6,7,8,9", "exe:0x12 with=1 off=Name", "exe:0x12 with=1 / 2"})
        CHECK(!parseManifest(std::format("build 1234-5678\neach A Item_C {}\n", wrong), error) && error.contains("exe:0x<address>"));
    CHECK(!parseManifest("each A Item_C Take {this>x}\n", error) && error.contains("{this>+0x230"));
    CHECK(!parseManifest("each A Item_C Take unless {this>+0x8}\n", error) && error.contains("&<bits"));
    CHECK(!parseManifest("each A Item_C Take unless {this>+0x8}&2 Other\n", error));
    // A tag line: loose gameplay tags on each object of the class while on, round-tripping as written.
    const auto tagged = parseManifest("tag \"Always perfect parry\" BP_Hero_C State.Debug.Perfect,State.Debug.Other\n", error);
    CHECK(tagged && tagged->eaches.size() == 1 && tagged->eaches[0].tags == "State.Debug.Perfect,State.Debug.Other" &&
          tagged->eaches[0].objectClass == "BP_Hero_C" && tagged->eaches[0].restores &&
          toText(*tagged).contains("tag \"Always perfect parry\" BP_Hero_C State.Debug.Perfect,State.Debug.Other\n"));
    CHECK(!parseManifest("tag Perfect BP_Hero_C State.A extra\n", error) && error.starts_with("line 1: tag"));
    CHECK(!parseManifest("tag Perfect BP_Hero_C State.A,,State.B\n", error) && error.starts_with("line 1: tag"));
    CHECK(!parseManifest("tag Perfect BP_Hero_C {State.A}\n", error) && error.starts_with("line 1: tag"));
    // A currency is one word of letters: it goes into the notices' format.
    CHECK(parseManifest("currency groschen\n", error) && parseManifest("currency groschen\n", error)->currency == "groschen");
    CHECK(!parseManifest("currency {coins}\n", error) && error.starts_with("line 1: currency"));
    CHECK(!parseManifest("currency two words\n", error) && error.starts_with("line 1: currency"));
    CHECK(!parseManifest("each Invisibility GuardAIAgent\n", error) && error.starts_with("line 1: each"));
    CHECK(!parseManifest("each Invisibility GuardAIAgent SetSensesEnabled false if\n", error) && error.starts_with("line 1: each"));
    // "when not" with arguments: a flag the game clears, set again (and the line written back the same).
    const auto flag = parseManifest("each \"Travel anywhere\" Quests_C SetFlag text:map_open true unless HasFlag text:map_open\n", error);
    CHECK(flag && flag->eaches[0].onArgs == (std::vector<std::string>{"text:map_open", "true"}) && flag->eaches[0].conditions[0].negated &&
          flag->eaches[0].conditions[0].asked == "HasFlag" && flag->eaches[0].conditions[0].args == std::vector<std::string>{"text:map_open"});
    CHECK(toText(*flag).contains("each \"Travel anywhere\" Quests_C SetFlag text:map_open true unless HasFlag text:map_open\n"));
    CHECK(!parseManifest("each Invisibility GuardAIAgent SetSensesEnabled false unless\n", error) && error.starts_with("line 1: each"));
    CHECK(!parseManifest("each L C F a when not Flag\n", error) && error.contains("no longer read")); // the older word: refused, not an argument
    // "near <metres>": only the objects that close, read before when and written back.
    const auto loot = parseManifest("each \"Auto loot\" BP_Debris_C Pickup near 4 unless Not_Has_AnyValidItem\n", error);
    CHECK(loot && loot->eaches[0].nearMetres == 4 && loot->eaches[0].onArgs.empty() &&
          loot->eaches[0].conditions[0].asked == "Not_Has_AnyValidItem" && loot->eaches[0].conditions[0].negated);
    CHECK(toText(*loot).contains("each \"Auto loot\" BP_Debris_C Pickup near 4 unless Not_Has_AnyValidItem\n"));
    // "Class+": every class deriving from it too.
    const auto derived = parseManifest("each \"Auto loot\" Pickup_Base_C+ Take {pawn} near 3 unless bOwned\n", error);
    CHECK(derived && derived->eaches[0].derived() && derived->eaches[0].className() == "Pickup_Base_C" && !loot->eaches[0].derived() &&
          loot->eaches[0].className() == "BP_Debris_C" && toText(*derived).contains("Pickup_Base_C+ Take {pawn} near 3 unless bOwned\n"));
    for (const char* badClass : {"+", "+Pickup_C", "Pickup_C+>Part"})
        CHECK(!parseManifest(std::string("each \"Auto loot\" ") + badClass + " Take\n", error) && error.contains("the + last"));
    CHECK(!parseManifest("each L C F near\n", error) && error.find("near") != std::string::npos);
    CHECK(!parseManifest("each L C F near 0\n", error));
    CHECK(!parseManifest("each L C F near 4 extra\n", error));
    // After off arguments too; a "near" among the when's arguments is one of them.
    const auto offNear = parseManifest("each L C F a / b near 4 unless Flag\n", error);
    CHECK(offNear && offNear->eaches[0].offArgs == std::vector<std::string>{"b"} && offNear->eaches[0].nearMetres == 4 &&
          toText(*offNear).contains("each L C F a / b near 4 unless Flag\n"));
    const auto whenNear = parseManifest("each L C F a if HasTag near\n", error);
    CHECK(whenNear && whenNear->eaches[0].nearMetres == 0 && whenNear->eaches[0].conditions[0].args == std::vector<std::string>{"near"});
    // Regen lines of one label: one list of rates.
    CHECK(!parseManifest("hold R regen=1,2 A F gas M\nhold R regen=1,3 A G gas N\n", error) && error.find("different rates") != std::string::npos);
    CHECK(parseManifest("hold R regen=1,2 A F gas M\nhold R regen=1,2 A G gas N\n", error));
    CHECK(!parseManifest("each Invisibility GuardAIAgent SetSensesEnabled if HasPawn / true\n", error) && error.starts_with("line 1: each"));
}

// The detect lines: what the Overlay page marks, with its conditions and options. Each one round-trips (read again
// from its own text); a range out of a byte's values, an option without its value or an unknown one is refused.
static void detectLines()
{
    std::string error;
    const auto reparsed = [&error](const Manifest& manifest) { return parseManifest(toText(manifest), error); };

    // Conditions: state ranges and a named object, then a value.
    const auto manifest = parseManifest("mark Caches +treasure ChestActor state Interaction/State 2-4 named Loot/Table HiddenLoot\n"
                                        "mark \"Lying items\" PickupComponent state State 4-4 state Item/Rarity 6-7 value Item/Price\n", error);
    CHECK(manifest && manifest->detects.size() == 2);
    const ManifestDetect& caches = manifest->detects[0];
    CHECK(caches.conditions.size() == 2 && caches.treasure);
    CHECK(caches.conditions[0].path == "Interaction/State" && caches.conditions[0].min == 2 && caches.conditions[0].max == 4);
    CHECK(caches.conditions[1].name == "HiddenLoot");
    const ManifestDetect& items = manifest->detects[1];
    CHECK(items.label == "Lying items" && items.valuePath == "Item/Price" && !items.treasure);
    CHECK(items.conditions.size() == 2 && items.conditions[1].min == 6);
    const auto again = reparsed(*manifest);
    CHECK(again && again->detects.size() == 2 && again->detects[0].treasure && again->detects[0].conditions[1].path == "Loot/Table" &&
          again->detects[1].conditions[1].max == 7 && again->detects[1].valuePath == "Item/Price");

    // A state told by a name: the pose of a chest until it is open.
    const auto posed = parseManifest("mark Chests +treasure Chest_C|Trunk_C state Lid/Anim/Pose Crate_*_shut,Trunk_*_shut\n", error);
    CHECK(posed && posed->detects[0].conditions.size() == 1 && posed->detects[0].conditions[0].still == "Crate_*_shut,Trunk_*_shut" &&
          posed->detects[0].conditions[0].name.empty() && toText(*posed) == toText(*reparsed(*posed)));
    CHECK(!parseManifest("mark Chests Chest_C state Lid/Pose 2x\n", error) && !parseManifest("mark Chests Chest_C state Lid/Pose a-3\n", error));
    CHECK(!parseManifest("mark Chests Chest_C state bShut true\n", error) && !parseManifest("mark Chests Chest_C state bOpen false\n", error));

    const auto ranks = parseManifest("mark Chiefs +hostile BaseCharacter tagged Sheet/Rank Rank.Chief|Rank.Lord\n", error);
    CHECK(ranks && ranks->detects[0].conditions[0].tag == "Rank.Chief|Rank.Lord" && toText(*ranks) == toText(*reparsed(*ranks)));
    // A field of its own (a boss's name): neither a state nor a name.
    const auto chief = parseManifest("mark Chiefs icon=sword +hostile BaseCharacter own ChiefName bar Stats/Health Stats/MaxHealth\n", error);
    CHECK(chief && chief->detects[0].conditions.size() == 1 && chief->detects[0].conditions[0].own &&
          chief->detects[0].conditions[0].path == "ChiefName");
    const auto titled = parseManifest("mark Chiefs +hostile Fighter_C own title title Maker/Sheet.Rank@ST_Game:Chief.{}01.Name\n", error);
    CHECK(titled && titled->detects[0].conditions.size() == 1 && toText(*titled) == toText(*reparsed(*titled)));
    CHECK(!parseManifest("mark Chiefs +hostile Fighter_C own title title ChiefName\n", error)); // a field: there is always one
    CHECK(toText(*chief).contains(" own ChiefName") && toText(*chief) == toText(*reparsed(*chief)));

    // Paths that name and color a point.
    const auto paths = parseManifest("mark Items PickupComponent title Item rarity Item/Rarity stolen bStolen locked Lock.bOn\n", error);
    CHECK(paths && paths->detects[0].titlePath == "Item" && paths->detects[0].rarityPath == "Item/Rarity" &&
          paths->detects[0].stolenPath == "bStolen" && paths->detects[0].lockedPath == "Lock.bOn");
    const auto pathsAgain = reparsed(*paths);
    CHECK(pathsAgain && pathsAgain->detects[0].lockedPath == "Lock.bOn" && pathsAgain->detects[0].titlePath == "Item");

    // A title by its number in the executable's table of texts, and what is marked only while it holds something.
    const std::string numbered = "+0x2B8>+0x0>+0x20@0x1234560/32";
    const auto text = numberedText(numbered);
    CHECK((text && text->path == std::vector<std::int32_t>{0x2B8, 0, 0x20}) && text->table == 0x1234560 && text->stride == 32);
    CHECK(!numberedText("+0x2B8") && !numberedText("+0x2B8@0x1234561/32") && !numberedText("+0x2B8@0x1234560/8") && !numberedText("0x2B8@0x1234560/32") &&
          !numberedText("+0x2B8@0x1234560") && !numberedText("Item"));
    const auto held = parseManifest("build 1A2B3C4D-123456789\nmark Chests +held Chest_C title " + numbered + "\n", error);
    CHECK(held && held->detects[0].held && held->detects[0].titlePath == numbered);
    const auto heldAgain = reparsed(*held);
    CHECK(heldAgain && heldAgain->detects[0].held && heldAgain->detects[0].titlePath == numbered);
    CHECK(!parseManifest("mark Chests +held Chest_C title " + numbered + "\n", error)); // an address needs its build
    // What the loot table names: +held with a loot, a state read at the first field the object has; neither: refused.
    const auto weapons = parseManifest("mark Weapons +held Chest_C|Pickup_C state bTaken|bOpened 0-0 loot Row /Game/DT_Loot.DT_Loot lootitem Parts/Weapons/Id\n", error);
    const auto weaponsAgain = weapons ? reparsed(*weapons) : weapons;
    CHECK(weaponsAgain && weaponsAgain->detects[0].held && weaponsAgain->detects[0].conditions[0].path == "bTaken|bOpened");
    CHECK(!parseManifest("mark Weapons +held Chest_C state bOpened 0-0\n", error));
    CHECK(!parseManifest("build 1A2B3C4D-123456789\nmark Chests +held Chest_C title Item\n", error));
    CHECK(!parseManifest("build 1A2B3C4D-123456789\nmark Chests Chest_C title +0x2B8@0x12\n", error));
    // A title by a localization key, the number at the path in it.
    const auto place = keyedTitle("Config.PlaceId@ST_Game:place_{}_name");
    CHECK(place && place->path == "Config.PlaceId" && place->text.space == "ST_Game" && place->text.key == "place_{}_name");
    CHECK(parseManifest("mark Camps Camp_C title Config.PlaceId@ST_Game:place_{}_name\n", error));
    for (const char* wrong : {"Config.PlaceId@ST_Game:place_name", "Config.PlaceId@place_{}", "@ST_Game:place_{}", "Id@:place_{}"})
        CHECK(!keyedTitle(wrong) && !parseManifest("mark Camps Camp_C title " + std::string(wrong) + "\n", error));

    const auto merchants = parseManifest("build 1-2\nmark Merchants Man_C named " + numbered + " Ann|Bob\n", error);
    CHECK(merchants && needsExe(merchants->detects[0]) && merchants->detects[0].conditions[0].name == "Ann|Bob" && reparsed(*merchants));
    CHECK(!parseManifest("build 1-2\nmark Merchants Man_C state " + numbered + " 1-2\n", error)); // a name only is read there

    // The rarity scale: junk's value and quest items' value; without quest, none (-1).
    const auto rarity = parseManifest("mark Items PickupComponent rarity Item/Rarity lowest 1 quest 8\n", error);
    CHECK(rarity && rarity->detects[0].rarityLowest == 1 && rarity->detects[0].rarityQuest == 8);
    const auto rarityAgain = reparsed(*rarity);
    CHECK(rarityAgain && rarityAgain->detects[0].rarityLowest == 1 && rarityAgain->detects[0].rarityQuest == 8);
    CHECK(parseManifest("mark Items PickupComponent\n", error)->detects[0].rarityQuest == -1);
    // A pickup naming its row: value and rarity read on its item definition ('@'), the scale's top given.
    const auto row = parseManifest("mark Items Pickup_C title ItemName value @Value rarity @Rarity highest 4\n", error);
    CHECK(row && row->detects[0].valuePath == "@Value" && row->detects[0].rarityPath == "@Rarity" && row->detects[0].rarityHighest == 4);
    const auto rowAgain = reparsed(*row);
    CHECK(rowAgain && rowAgain->detects[0].rarityHighest == 4);
    CHECK(parseManifest("mark Items PickupComponent\n", error)->detects[0].rarityHighest == -1);

    // An enemy's bar, among the game's enemies only.
    const auto enemy = parseManifest("mark Enemies +hostile HealthSet bar Health MaxHealth\n", error);
    CHECK(enemy && enemy->detects[0].hostile && enemy->detects[0].barPath == "Health" && enemy->detects[0].barMaxPath == "MaxHealth");
    const std::string stance = "HealthSet bar Health MaxHealth posture Stance MaxStance\n";
    const auto poised = parseManifest("mark Enemies +hostile " + stance, error);
    CHECK(poised && poised->detects[0].posturePath == "Stance" && poised->detects[0].postureMaxPath == "MaxStance");
    CHECK(poised && toText(*poised).contains(stance));
    CHECK(!parseManifest("mark Enemies +hostile HealthSet posture Stance MaxStance\n", error)); // under a bar only
    CHECK(!parseManifest("mark Enemies +hostile HealthSet bar Health MaxHealth posture Stance\n", error));
    const auto enemyAgain = reparsed(*enemy);
    CHECK(enemyAgain && enemyAgain->detects[0].hostile && enemyAgain->detects[0].barMaxPath == "MaxHealth");

    const auto guests = parseManifest("mark Guests icon=pin +neutral Guest_C\nmark Mates +friend Mate_C\n", error);
    CHECK(guests && guests->detects[0].neutral && !guests->detects[0].hostile && guests->detects[1].ally);
    const auto guestsAgain = parseManifest(toText(*guests), error);
    CHECK(guestsAgain && guestsAgain->detects[0].neutral && guestsAgain->detects[1].ally);
    CHECK(!parseManifest("mark Guests +neutral +hostile Guest_C\n", error) && error.contains("one of them"));
    const auto icon = parseManifest("mark Plants icon=leaf PlantActor\n", error);
    CHECK(icon && icon->detects[0].icon == "leaf");
    const auto iconAgain = reparsed(*icon);
    CHECK(iconAgain && iconAgain->detects[0].icon == "leaf");

    // Refused.
    CHECK(!parseManifest("mark Chests ChestActor state Interaction/State 4-2\n", error) && error.starts_with("line 1: mark")); // min above max
    CHECK(!parseManifest("mark Chests ChestActor state Interaction/State 2-4x\n", error));  // not a number
    CHECK(!parseManifest("mark Chests ChestActor state Interaction/State 2-300\n", error)); // beyond a byte
    CHECK(!parseManifest("mark Items PickupComponent quest x\n", error));
    CHECK(!parseManifest("mark Items PickupComponent lowest 300\n", error));
    CHECK(!parseManifest("mark Enemies HealthSet bar Health\n", error)); // a bar without its maximum
    const auto mapped = parseManifest("mark Chests icon=chest +map BP_Crate_C state CurLeverState 0-0\n", error);
    CHECK(mapped && mapped->detects.size() == 1 && mapped->detects[0].onMap && !mapped->detects[0].treasure &&
          xm::toText(*mapped).contains("+map BP_Crate_C"));
    const auto looted = parseManifest("mark Items +map BP_Debris_C loot Drop_Thing_ID /Game/DT_Loot.DT_Loot lootitem RowParts/DropItems/ItemId "
                                      "lootitem RowParts/Weapons/BladeID\n", error);
    CHECK(looted && looted->detects.at(0).lootPath == "Drop_Thing_ID" && looted->detects[0].lootTable == "/Game/DT_Loot.DT_Loot" &&
          looted->detects[0].lootItems.size() == 2 && xm::toText(*looted).contains("lootitem RowParts/Weapons/BladeID"));
    CHECK(!parseManifest("mark Items BP_Debris_C loot Drop_Thing_ID /Game/DT_Loot.DT_Loot\n", error)); // no lootitem
    CHECK(!parseManifest("mark Items BP_Debris_C lootitem RowParts/DropItems/ItemId\n", error)); // no loot
    const auto money = parseManifest("mark Items BP_Debris_C loot Drop_Thing_ID /Game/DT_Loot.DT_Loot lootitem RowParts/DropItems/ItemId "
                                     "lootmoney RowParts/DropDusts Dust\n", error);
    CHECK(money && money->detects.at(0).lootMoneyPath == "RowParts/DropDusts" && money->detects[0].lootMoneyName == "Dust" &&
          xm::toText(*money).contains("lootmoney RowParts/DropDusts Dust"));
    CHECK(!parseManifest("mark Items BP_Debris_C lootmoney RowParts/DropDusts Dust\n", error)); // without loot
    CHECK(!parseManifest("mark Chests\n", error));                       // no class
    CHECK(!parseManifest("mark Chests ChestActor color red\n", error));  // an unknown option
    CHECK(!parseManifest("mark Plants icon=lef PlantActor\n", error));   // an unknown icon
}

// The recipes line, for the Overlay page's herbalist: it round-trips; one without its ingredients field is refused.
static void recipesLine()
{
    std::string error;
    const auto recipes = parseManifest("recipes WorkshopSystem GetKnownRecipes RecipeTable Ingredients\n", error);
    CHECK(recipes && recipes->recipes && recipes->recipes->table == "RecipeTable" && recipes->recipes->ingredients == "Ingredients");
    const auto again = parseManifest(toText(*recipes), error);
    CHECK(again && again->recipes && again->recipes->function == "GetKnownRecipes");
    CHECK(!parseManifest("recipes WorkshopSystem GetKnownRecipes RecipeTable\n", error) && error.starts_with("line 1: recipes"));
}

// Several classes in one detect line, and the merchants' icon.
static void detectClasses()
{
    {
        // Enemies whose health is a map's entry, told by their list of names, killed by a game function.
        std::string error;
        const auto line = parseManifest("enemies NpcStats_C Stats[1] tagged FoeTags Player kill TakeHit - 100000 {pawn}\n", error);
        CHECK(line && line->enemies && line->enemies->health == "Stats[1]" && line->enemies->tagPath == "FoeTags" &&
              line->enemies->tag == "Player" && line->enemies->kill[0].function == "TakeHit" && line->enemies->kill[0].args.size() == 3);
        const auto again = line ? parseManifest(toText(*line), error) : std::nullopt;
        CHECK(again && again->enemies->tag == "Player" && again->enemies->kill[0].args[2] == "{pawn}");
        const auto plain = parseManifest("enemies HealthSet Health\n", error); // the GAS form, as before
        CHECK(plain && plain->enemies->tag.empty() && plain->enemies->kill.empty());
        CHECK(!parseManifest("enemies NpcStats_C Stats[1] tagged FoeTags\n", error)); // no name
        CHECK(!parseManifest("enemies NpcStats_C Stats[1] extra\n", error));
    }
    {
        // A game whose health only a function library tells, and takes away.
        std::string error;
        const std::string health = "GameplayLibrary>GetStat({this},7)", most = "GameplayLibrary>GetStat({this},8)";
        const std::string text = "enemies Creature " + health + " kill GameplayLibrary>SetStat({this},7,0) GameplayLibrary>Die({this})\n"
                                 "mark Enemies icon=swords +hostile Creature bar " + health + " " + most + "\n";
        const auto read = parseManifest(text, error);
        CHECK(read && read->enemies->kill.size() == 2 && read->enemies->kill[0].objectClass == "GameplayLibrary" &&
              read->enemies->kill[0].args == std::vector<std::string>({"{this}", "7", "0"}) && read->enemies->kill[1].function == "Die");
        CHECK(read && toText(*read).contains(text.substr(0, text.find('\n') + 1)));
        const auto call = libraryCall(health);
        CHECK(call && call->objectClass == "GameplayLibrary" && call->function == "GetStat" && call->args == std::vector<std::string>({"{this}", "7"}));
        CHECK(libraryCall("Clock>Now()") && libraryCall("Clock>Now()")->args.empty());
        for (const char* wrong : {"Stats[1]", "+0x230>+0x5C", "GetStat({this})", ">GetStat({this})", "Lib>({this})", "Lib>GetStat({this}", "Lib>GetStat({this},)"})
            CHECK(!libraryCall(wrong));
        CHECK(!parseManifest("enemies Creature " + health + "\n", error)); // such a health cannot be written to 0: how one dies is said
        CHECK(!parseManifest("enemies Creature " + health + " kill GameplayLibrary>Die({this}) 5\n", error)); // calls alone follow a call
        CHECK(!parseManifest("enemies Creature GetStat({this},7) kill Die\n", error)); // no library named
        CHECK(!parseManifest("mark Enemies Creature bar " + health + " GetStat({this},8)\n", error));
    }
    {
        // Whom a character fights, by its own list of names; its health in a stats map, by key.
        std::string error;
        const auto foes = parseManifest("mark Enemies icon=swords +hostile NPC_C tagged Stats/FoeTags Player bar Stats/Values[1] Stats/Values[2]\n", error);
        CHECK(foes && foes->detects[0].conditions.size() == 1 && foes->detects[0].conditions[0].tag == "Player" &&
              foes->detects[0].conditions[0].path == "Stats/FoeTags" && foes->detects[0].barPath == "Stats/Values[1]");
        const auto again = foes ? parseManifest(toText(*foes), error) : std::nullopt;
        CHECK(again && again->detects[0].conditions[0].tag == "Player" && again->detects[0].barMaxPath == "Stats/Values[2]");
        CHECK(!parseManifest("mark Enemies NPC_C tagged Stats/FoeTags\n", error)); // no name
    }
    std::string error;
    const auto vendors = parseManifest("mark Merchants icon=scales ShopPin|SmithPin\n", error);
    CHECK(vendors && vendors->detects[0].objectClass == "ShopPin|SmithPin" && vendors->detects[0].icon == "scales");
    const auto again = parseManifest(toText(*vendors), error);
    CHECK(again && again->detects[0].objectClass == "ShopPin|SmithPin");
    CHECK(!parseManifest("mark Merchants ShopPin||SmithPin\n", error) && error.starts_with("line 1: mark"));
    CHECK(!parseManifest("mark Merchants ShopPin|\n", error) && error.starts_with("line 1: mark"));
    // The rows every engine shares: a World page button, a hold's one flag, a mark's flags; anything else refused, said.
    CHECK(parseManifest("button world Unlock Manager 0xD8[North,South/32].0xC:i8 1\n", error)->calls.front().args.size() == 1);
    for (const char* bad : {"0x80:i8 1", "0xD8[North/32].0x8:i8", "0xD8[North/32].0x8:i8 x", "0xD8[North/32].0x8 1"})
        CHECK(!parseManifest("button Unlock Manager " + std::string(bad) + "\n", error));
    const auto worldButton = parseManifest("button world Noon Sky_C SetTime 1200\nbutton Heal Pawn Heal\n", error);
    CHECK(worldButton && worldButton->calls.size() == 2 && worldButton->world == std::vector<std::string>{"Noon"});
    CHECK(!parseManifest("hold Fall +effect +grant Owner GE_Fall_C\n", error) && error.find("not both") != std::string::npos);
    CHECK(!parseManifest("mark Chests +loud ChestActor\n", error) && error.find("unknown flag +loud") != std::string::npos);
    CHECK(!parseManifest("button Heal size=2 Pawn Heal\n", error) && error.find("unknown option size") != std::string::npos);
    CHECK(!parseManifest("mark Chests icon=chest size=2 ChestActor\n", error) && error.find("unknown option size") != std::string::npos);
}

// An item's stats, an array of (key, value) pairs: the value of a key, 0 for a key it lacks.
static void statArrayEntries()
{
    struct Pair {
        std::uint8_t key;
        std::uint8_t pad[3];
        float value;
    };
    const Pair pairs[] = {{10, {}, 10.0f}, {9, {}, 1.0f}};
    struct Array {
        const Pair* data;
        std::int32_t count, max;
    } array{pairs, 2, 2};
    const auto read = [](std::uintptr_t address, void* out, std::size_t size) {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    };
    const std::uintptr_t at = xm::unreal::arrayEntry(read, reinterpret_cast<std::uintptr_t>(&array), 9);
    CHECK(at == reinterpret_cast<std::uintptr_t>(&pairs[1].value));
    CHECK(xm::unreal::arrayEntry(read, reinterpret_cast<std::uintptr_t>(&array), 8) == 0);
    // The key in a field's name: "Stats[10]" is Stats and 10; none without one, or with a bad one.
    const auto keyed = xm::unreal::keyedName("Stats[10]");
    CHECK(keyed && keyed->first == "Stats" && keyed->second == 10);
    CHECK(!xm::unreal::keyedName("Stats") && !xm::unreal::keyedName("Stats[x]") && !xm::unreal::keyedName("Stats[-1]") && !xm::unreal::keyedName("Stats[6x]"));
    // An array of objects, by place: only the places it has.
    const std::uintptr_t objects[] = {0x1000, 0x2000};
    const struct {
        std::int64_t before; // no part of it
        const std::uintptr_t* data;
        std::int32_t count, max;
    } list{0, objects, 2, 4}, none{0, nullptr, 1, 1};
    CHECK(xm::unreal::objectEntry(read, reinterpret_cast<std::uintptr_t>(&list.data), 0) == reinterpret_cast<std::uintptr_t>(&objects[0]));
    CHECK(xm::unreal::objectEntry(read, reinterpret_cast<std::uintptr_t>(&list.data), 1) == reinterpret_cast<std::uintptr_t>(&objects[1]));
    CHECK(!xm::unreal::objectEntry(read, reinterpret_cast<std::uintptr_t>(&list.data), 2) &&
          !xm::unreal::objectEntry(read, reinterpret_cast<std::uintptr_t>(&list.data), -1) &&
          !xm::unreal::objectEntry(read, reinterpret_cast<std::uintptr_t>(&none.data), 0));
    array.data = nullptr; // an empty array
    CHECK(xm::unreal::arrayEntry(read, reinterpret_cast<std::uintptr_t>(&array), 10) == 0);
}

// The Summon page's lines: the summoner's call, definitions with and without a title, read back as written.
static void summonLines()
{
    std::string error;
    {
        // Steps: an actor made, finished, asked to make its character, which is moved to the place.
        const auto steps = parseManifest("summoner Statics BeginSpawn {pawn} {class} {transform} 1 - then Statics FinishSpawn {made} {transform} "
                                         "then {made} MakeCharacter then {made}/SpawnedActor SetLocation {place}\n",
                                         error);
        CHECK(steps && steps->summoner && steps->summoner->function == "BeginSpawn" && steps->summoner->args.size() == 17);
        const auto again = steps ? parseManifest(toText(*steps), error) : std::nullopt;
        CHECK(again && again->summoner->args == steps->summoner->args);
        CHECK(!parseManifest("summoner Statics BeginSpawn {pawn} then {made}\n", error) && error.starts_with("line 1: summoner")); // no function
        // The player's keys from the input settings, for the free camera: asked for, else not.
        const auto keys = parseManifest("movekeys inputsettings\n", error);
        CHECK(keys && keys->moveKeysFromInputSettings && !keys->moveKeysByPlace && toText(*keys).contains("movekeys inputsettings\n"));
        const auto places = parseManifest("movekeys inputsettings +byplace\n", error);
        CHECK(places && places->moveKeysFromInputSettings && places->moveKeysByPlace &&
              toText(*places).contains("movekeys inputsettings +byplace\n"));
        CHECK(!parseManifest("movekeys inputsettings +other\n", error) && error.starts_with("line 1: movekeys"));
        const auto plain = parseManifest("exe Game.exe\n", error);
        CHECK(plain && !plain->moveKeysFromInputSettings && !plain->moveKeysTyped);
        const auto typed = parseManifest("movekeys typed\n", error);
        CHECK(typed && typed->moveKeysTyped && !typed->moveKeysFromInputSettings && toText(*typed).contains("movekeys typed\n"));
        CHECK(!parseManifest("movekeys other\n", error) && error.starts_with("line 1: movekeys"));
        // Once a creature is dead or gone: its spawner destroyed.
        const auto un = parseManifest("summoner remove Stats/Spawner K2_DestroyActor\n", error);
        CHECK(un && un->unsummon && un->unsummon->objectClass == "Stats/Spawner" && un->unsummon->function == "K2_DestroyActor" &&
              un->unsummon->args.empty());
        CHECK(un && toText(*un).contains("summoner remove Stats/Spawner K2_DestroyActor\n"));
        CHECK(!parseManifest("summoner remove Stats/Spawner\n", error) && error.starts_with("line 1: summoner remove"));
    }
    const auto parsed = parseManifest("summoner SpawnAction Spawn {pawn} {definition} {default:AI} {place} {yaw}\n"
                                      "summon Beasts /Game/Wolf/CreatureDef_Wolf.CreatureDef_Wolf_C\n"
                                      "summon \"Night things\" /Game/Ghoul/Def_Ghoul.Def_Ghoul_C \"Old ghoul\"\n",
                                      error);
    CHECK(parsed && parsed->summoner && parsed->summoner->args.size() == 5 && parsed->summons.size() == 2);
    CHECK(parsed && parsed->summons[0].group == "Beasts" && parsed->summons[0].title.empty());
    CHECK(parsed && parsed->summons[1].group == "Night things" && parsed->summons[1].title == "Old ghoul");
    const auto again = parseManifest(toText(*parsed), error);
    CHECK(again && again->summoner && again->summons.size() == 2 && again->summons[1].title == "Old ghoul" &&
          again->summoner->args[2] == "{default:AI}");
    CHECK(parsed && parsed->summons[0].shownTitle() == "Wolf" && parsed->summons[1].shownTitle() == "Old ghoul");
    CHECK((ManifestSummon{"", "/Game/A/BP_Stone_Golem.BP_Stone_Golem_C", ""}.shownTitle() == "Stone Golem"));
    CHECK((ManifestSummon{"", "/Game/A/Ghoul_Elder.Ghoul_Elder_C", ""}.shownTitle() == "Ghoul Elder")); // no type prefix
    CHECK(!parseManifest("summon Beasts Wolf\n", error) && error.starts_with("line 1: summon"));          // not a path
    CHECK(!parseManifest("summon Beasts /Game/Wolf.Wolf_C\n", error) && error.starts_with("summon lines")); // no summoner line
    CHECK(!parseManifest("summon Beasts /Game/Wolf.Wolf_C \"Wolf\" extra\n", error) && error.starts_with("line 1: summon")); // words after the title
    CHECK(!parseManifest("summoner A B\nsummon Beasts /Game/Wolf.Wolf_C row Wolf\n", error) && error.starts_with("summon lines with a row"));
    const auto byRow = parseManifest("summoner A B text:{row} {x} {y} {z} {facing}\nsummon Beasts /Game/Wolf.Wolf_C \"Wolf\" row Wolf_01\n", error);
    CHECK(byRow && byRow->summons[0].row == "Wolf_01" && !byRow->summonTable); // the id the function is given, no pictures
    const auto tabbed = parseManifest("summoner A B\nsummon Beasts /Game/Wolf.Wolf_C\t\"Grey wolf\"\n", error);
    CHECK(tabbed && tabbed->summons[0].title == "Grey wolf");
    // A table giving pictures and names, and the rows the lines take them from, with or without a title.
    const auto table = parseManifest("summoner A B\nsummoner table /Game/Codex/DT_Codex.DT_Codex Image Name\n"
                                     "summon Beasts /Game/Wolf.Wolf_C \"Wolf\" row Monster_Toad\nsummon Beasts /Game/Bear.Bear_C row Bear\n",
                                     error);
    CHECK(table && table->summonTable && table->summonTable->picture == "Image" && table->summonTable->name == "Name");
    CHECK(table && table->summons[0].row == "Monster_Toad" && table->summons[0].title == "Wolf" && table->summons[1].row == "Bear");
    const auto tableAgain = table ? parseManifest(toText(*table), error) : std::nullopt;
    CHECK(tableAgain && tableAgain->summonTable && tableAgain->summonTable->path == "/Game/Codex/DT_Codex.DT_Codex" &&
          tableAgain->summons[0].row == "Monster_Toad" && tableAgain->summons[1].row == "Bear");
    // A game without a table: the names by key, the pictures by path.
    const std::string patterned = "summoner A B\nsummoner table - /Game/UI/Beast_{} ST_Game:beast_{}_name\nsummon Beasts /Game/Wolf.Wolf_C row 12=7\n";
    const auto byKey = parseManifest(patterned, error);
    CHECK(byKey && byKey->summonTable->byPattern() && byKey->summons[0].picture == "7" && parseManifest(toText(*byKey), error));
    CHECK(!parseManifest("summoner A B\nsummoner table - Icon ST_Game:beast_{}_name\n", error));      // no texture's path
    CHECK(!parseManifest("summoner A B\nsummoner table - /Game/UI/Beast_{} beast_{}_name\n", error)); // no namespace
    const auto pictured = parseManifest("summoner A B {world} text:{row}\nsummoner table /Game/T.T Icon TextLibrary.Translate\n"
                                        "summon Beasts /Game/Wolf.Wolf_C row Wolf=WolfPicture\n", error);
    CHECK(pictured && pictured->summons[0].row == "Wolf" && pictured->summons[0].picture == "WolfPicture" && pictured->summonTable->name == "TextLibrary.Translate");
    CHECK(pictured && toText(*parseManifest(toText(*pictured), error)) == toText(*pictured) && toText(*pictured).contains("row Wolf=WolfPicture"));
    CHECK(!parseManifest("summoner A B\nsummoner table /Game/T.T Icon Name\nsummon Beasts /Game/Wolf.Wolf_C row Wolf=\n", error)); // no picture's row
    CHECK(!parseManifest("summoner A B\nsummon Beasts /Game/Wolf.Wolf_C row\n", error) && error.starts_with("line 2: summon")); // no row name
    CHECK(!parseManifest("summoner table /Game/T.T Image\n", error) && error.starts_with("line 1: summoner table"));                 // a field missing
    CHECK(!parseManifest("summontable /Game/T.T Image Name\n", error) && !parseManifest("unsummon Stats/Spawner K2_DestroyActor\n", error)); // the older kinds: gone
    CHECK(!parseManifest("summoner A B\nsummon Beasts /Game/Bear.Bear_C row Bear\n", error) && error.starts_with("summon lines with a row")); // no table
}

// The texts cache's file: tabs, line breaks and backslashes survive it, in texts and keys; another format, or a line
// without a tab, is not read.
static void textCache()
{
    const std::unordered_map<std::string, std::string> texts{
        {"Pkg.Sword|Title", "Sword"}, {"Pkg.Note|Desc", "Line one\nline\ttwo \\n end\\"}, {"row_7|Title", ""},
        {"row\t8\n|Title", "Odd id"}};
    const std::string file = xm::unreal::writeTextCache(texts);
    CHECK(file.starts_with("pausewand texts 1\n") && std::ranges::count(file, '\n') == 4);
    CHECK(xm::unreal::readTextCache(file) == texts);
    CHECK(xm::unreal::readTextCache("pausewand texts 12\nA\tB").empty());
    CHECK(xm::unreal::readTextCache("pausewand texts 1\nno tab\nA\tB\n") == (std::unordered_map<std::string, std::string>{{"A", "B"}}));
    CHECK(xm::unreal::readTextCache("").empty());
}

// The block lines: a game function whose calls about the player (a parameter holding the player's character) never
// reach the game while a switch is on; lines with one label share it. They round-trip; a line without its parameter
// is refused.
// A bool constant passed to a call, found by what follows it: the item's variable, false, the quantity 1, the end.
static void stopLines()
{
    std::string error;
    const auto manifest = parseManifest("stop \"Freeze the clock\" ClockSystem 0x2A8\n", error);
    CHECK(manifest && manifest->stops.size() == 1 && manifest->stops[0].label == "Freeze the clock" &&
          manifest->stops[0].objectClass == "ClockSystem" && manifest->stops[0].offset == 0x2A8);
    CHECK(parseManifest(toText(*manifest), error)->stops[0].offset == 0x2A8);
    CHECK(!parseManifest("stop Clock ClockSystem 0x2A9\n", error)); // not a pointer's place
    CHECK(!parseManifest("stop Clock ClockSystem 310\n", error) && error.starts_with("line 1: stop"));
}

static void antiCheats()
{
    CHECK(xm::antiCheatOf("EasyAntiCheat_EOS.dll") == "Easy Anti-Cheat");
    CHECK(xm::antiCheatOf("easyanticheat_x64.dll") == "Easy Anti-Cheat"); // any case
    CHECK(xm::antiCheatOf("BEClient_x64.dll") == "BattlEye");
    CHECK(!xm::antiCheatOf("EOSSDK-Win64-Shipping.dll")); // Epic's online services, not its anti-cheat
    CHECK(xm::antiCheatOf("ERSC.dll") == "Seamless Coop"); // a co-op mod: online without an anti-cheat
    CHECK(!xm::antiCheatOf("dinput8.dll") && !xm::antiCheatOf(""));
}

// me3's configuration: online play, its packages the last first, those turned off and the other lists' paths left out.
static void modLoaders()
{
    const auto loader = xm::modLoaderOf(R"({"game":"g","natives":[{"path":"C:/a.dll","enabled":true,"load_before":[]}],"early_natives":[],)"
                                        R"("packages":[{"id":"one","enabled":true,"path":"D:/Mods/one","load_after":[{"id":"x","path":"no"}]},)"
                                        R"({"id":"off","enabled":false,"path":"D:/Mods/off"},{"id":"two","path":"D:\\Mods\\a, {b}"}],)"
                                        R"("savefile":null,"start_online":false,"property_overrides":{"packages":"0"}})");
    CHECK(loader && !loader->online && loader->packages == (std::vector<std::string>{"D:\\Mods\\a, {b}", "D:/Mods/one"}));
    const auto online = xm::modLoaderOf(R"({"packages":[],"start_online":true})");
    CHECK(online && online->online && online->packages.empty());
    CHECK(!xm::modLoaderOf("") && !xm::modLoaderOf("profile") && !xm::modLoaderOf(R"({"packages":[{"path":"a)"));
}

static void literalLines()
{
    std::string error;
    const auto manifest = parseManifest("literal \"Free crafting\" CraftingScreen_C WorkshopSystem.MakeItem bFree true\n", error);
    CHECK(manifest && manifest->literals.size() == 1 && manifest->literals[0].blueprintClass == "CraftingScreen_C" &&
          manifest->literals[0].callee == "WorkshopSystem.MakeItem" && manifest->literals[0].parameter == "bFree" && manifest->literals[0].value);
    CHECK(parseManifest(toText(*manifest), error)->literals[0].label == "Free crafting");
    CHECK(!parseManifest("literal Free CraftingScreen_C MakeItem bFree true\n", error)); // no class before the function
    CHECK(!parseManifest("literal Free CraftingScreen_C WorkshopSystem.MakeItem bFree yes\n", error));
    // A float constant, in the calls that also pass a text (a timer's function name).
    const auto timer = parseManifest("literal \"Easy parry\" Combat_C Lib.K2_SetTimer Time 0.3 with ParryOff\n", error);
    CHECK(timer && timer->literals[0].number && *timer->literals[0].number == 0.3f && timer->literals[0].with == "ParryOff");
    CHECK(timer && toText(*timer).contains("Time 0.3 with ParryOff\n") && parseManifest(toText(*timer), error));
    CHECK(manifest && !manifest->literals[0].number && manifest->literals[0].with.empty());
    CHECK(!parseManifest("literal Parry Combat_C Lib.K2_SetTimer Time 0.3 with\n", error));         // with no text
    CHECK(!parseManifest("literal Parry Combat_C Lib.K2_SetTimer Time 0.3 within ParryOff\n", error));
    CHECK(!parseManifest("literal Parry Combat_C Lib.K2_SetTimer Time 0.3x\n", error));
    CHECK(!parseManifest("literal Parry Combat_C Lib.K2_SetTimer Time 1e40\n", error)); // past a float: not 0
    // One function of the class, a variable's constants, a choice of factors.
    const std::string hit = "literal \"Damage taken\" Combat_C.TakeHit let Factor factors=1,0.5,0\n";
    const auto taken = parseManifest(hit, error);
    CHECK(taken && taken->literals[0].blueprintClass == "Combat_C" && taken->literals[0].function == "TakeHit" && taken->literals[0].lets() &&
          (taken->literals[0].factors == std::vector<float>{1, 0.5f, 0}) && !taken->literals[0].number);
    CHECK(taken && toText(*taken).contains(hit));
    CHECK(parseManifest(hit + "literal \"Damage taken\" Combat_C.TakeFall Lib.Pick A factors=1,0.5,0\n", error));
    CHECK(!parseManifest(hit + "literal \"Damage taken\" Combat_C.TakeFall Lib.Pick A factors=1,0.5\n", error)); // other factors
    CHECK(!parseManifest(hit + "literal \"Damage taken\" Combat_C.TakeFall Lib.Pick A 0\n", error));             // a value among them
    CHECK(!parseManifest("literal Hits Combat_C.TakeHit let Factor factors=0.5,1\n", error));                    // the first is 1
    CHECK(parseManifest("literal Hits Combat_C.TakeHit let Lost false\n", error));
    CHECK(!parseManifest("literal Hits Combat_C.TakeHit let Factor 0 with Text\n", error));                      // nor a call's text
    // A variable's name taken away: which one is said, and only a variable's.
    const auto unnamed = parseManifest("literal Friends Combat_C.SeeSomeone let Tag none with Hero\n", error);
    CHECK(unnamed && unnamed->literals[0].unnames && unnamed->literals[0].with == "Hero" && !unnamed->literals[0].ofNumbers());
    const auto unnamedAgain = parseManifest(unnamed ? toText(*unnamed) : "", error);
    CHECK(unnamedAgain && unnamedAgain->literals[0].unnames && unnamedAgain->literals[0].with == "Hero");
    CHECK(!parseManifest("literal Friends Combat_C.SeeSomeone let Tag none\n", error));
    CHECK(!parseManifest("literal Friends Combat_C.SeeSomeone Lib.Has Tag none with Hero\n", error));
    CHECK(!parseManifest("literal Hits Combat_C. let Factor 0\n", error));                                       // no function named
}

static void boolArguments()
{
    using xm::unreal::boolArgument;
    const std::vector<std::uint8_t> call{0x00, 0x80, 0xF0, 0xD8, 0x0F, 0xA0, 0x01, 0x00, 0x00, 0x28, 0x1D, 0x01, 0x00, 0x00, 0x00, 0x16, 0x14};
    CHECK(boolArgument(call, 0, 1) == 9u);
    CHECK(!boolArgument(call, 0, 0)); // false is followed by an argument, not by the end
    CHECK(!boolArgument(call, 0, 2));
    const std::vector<std::uint8_t> last{0x00, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x28, 0x27, 0x16};
    CHECK(boolArgument(last, 0, 0) == 9u); // a byte 0x28 of a pointer is no constant: what follows it is no end
    CHECK(!boolArgument(std::vector<std::uint8_t>{0x28, 0x99, 0x16}, 0, 1)); // an expression of unknown size
    // A timer's time, as a game's bytecode had it: the name, 0.1, then bLooping false and two float delays.
    const std::vector<std::uint8_t> timer{0x17, 0x1F, 'O', 'f', 'f', 0x00, 0x1E, 0xCD, 0xCC, 0xCC, 0x3D, 0x28,
                                          0x1E, 0, 0, 0, 0, 0x1E, 0, 0, 0, 0, 0x16};
    using xm::unreal::kExFloatConst, xm::unreal::kExIntConst, xm::unreal::numberArgument;
    CHECK(numberArgument(timer, 0, 3, kExFloatConst) == 6u);
    CHECK(numberArgument(timer, 0, 1, kExFloatConst) == 12u); // by its place: the first delay, one argument before the end
    CHECK(!numberArgument(timer, 0, 3, kExIntConst));
    CHECK(numberArgument(call, 0, 0, kExIntConst) == 10u);
    // Calls by name: 0x45, the name (its index, the index shown, its number), then the arguments.
    const std::vector<std::uint8_t> named{0x19, 0x45, 0x78, 0x3B, 0xD9, 0, 0x78, 0x3B, 0xD9, 0, 2, 0, 0, 0, 0x1D, 1, 0, 0, 0, 0x16};
    CHECK((xm::unreal::callsByName(named, {0xD93B78, 2}) == std::vector<std::size_t>{14}));
    CHECK(xm::unreal::callsByName(named, {0xD93B78, 0}).empty()); // another number: another name
    CHECK(xm::unreal::callsByName({0x45, 0x78, 0x3B}, {0xD93B78, 2}).empty()); // cut short
    // A variable given 1.5: 0x0F, its property, the variable (0x00, the property again), the float.
    std::vector<std::uint8_t> let{0x0F, 0x10, 0x20, 0, 0, 0, 0, 0, 0, 0x00, 0x10, 0x20, 0, 0, 0, 0, 0, 0, 0x1E, 0, 0, 0xC0, 0x3F, 0x53};
    const auto constants = xm::unreal::letConstants(let);
    CHECK(constants.size() == 1 && constants[0].property == 0x2010 && constants[0].constant == 18);
    // A move action's keys: forward on the second axis (E, D swizzled), or on the first (sideways swizzled).
    using enum xm::unreal::Way;
    using xm::unreal::wayOf;
    CHECK(wayOf(true, false, false) == Forward && wayOf(true, true, false) == Back && wayOf(false, true, false) == Left && wayOf(false, false, false) == Right);
    CHECK(wayOf(false, false, true) == Forward && wayOf(false, true, true) == Back && wayOf(true, true, true) == Left && wayOf(true, false, true) == Right);
    CHECK(xm::replaced("text:add%20{id}%20{count}", "{id}", "{id}7") == "text:add%20{id}7%20{count}" && xm::replaced("a", "", "b") == "a");
    using xm::unreal::moveAxisOf; // a game with an action per axis
    CHECK(moveAxisOf("ia_moveforward") == xm::unreal::MoveAxis::Forward && moveAxisOf("ia_moveright") == xm::unreal::MoveAxis::Side);
    CHECK(moveAxisOf("ia_movesideways") == xm::unreal::MoveAxis::Side && !moveAxisOf("ia_move") && !moveAxisOf("ia_moveforward_hold"));
    std::vector<std::uint8_t> named12(let.begin(), let.begin() + 18); // the same variable given a name: 0x21, its 12 bytes
    named12.insert(named12.end(), {0x21, 0x78, 0x3B, 0xD9, 0, 0x78, 0x3B, 0xD9, 0, 0, 0, 0, 0});
    CHECK(xm::unreal::letConstants(named12).size() == 1 && xm::unreal::letConstants(named12)[0].constant == 18);
    named12.pop_back(); // cut short
    CHECK(xm::unreal::letConstants(named12).empty());
    let[10] = 0x11; // another variable: no such statement
    CHECK(xm::unreal::letConstants(let).empty());
    // A bool variable given false: 0x14, the variable, 0x28.
    const std::vector<std::uint8_t> letBool{0x14, 0x00, 0x10, 0x20, 0, 0, 0, 0, 0, 0, 0x28, 0x53};
    const auto bools = xm::unreal::letConstants(letBool);
    CHECK(bools.size() == 1 && bools[0].property == 0x2010 && bools[0].constant == 10);
    CHECK(xm::unreal::letConstants({0x14, 0x00, 0x10, 0x20, 0, 0, 0, 0, 0, 0}).empty()); // cut short
}

static void orderLines()
{
    std::string error;
    const auto manifest = parseManifest("order Level \"Gain a level\" \"Infinite Health\"\norder Invisibility\n", error);
    CHECK((manifest && manifest->order == std::vector<std::string>{"Level", "Gain a level", "Infinite Health", "Invisibility"}));
    CHECK(parseManifest(toText(*manifest), error)->order == manifest->order);
    CHECK(!parseManifest("order \"Gain a level\n", error) && error.starts_with("line 1: order"));
    // The World page: "world" after a row's kind, on each of its lines (one name kept for a row of several lines).
    const auto world = parseManifest("set world \"Reveal the map\" A F true\nset world \"Reveal the map\" B F true\n"
                                     "stop world Teleport C 0x10\nset Other A F true\n", error);
    CHECK((world && world->world == std::vector<std::string>{"Reveal the map", "Teleport"} && world->order.empty()));
    CHECK(world && toText(*world).contains("set world \"Reveal the map\" A F true\n") && toText(*world).contains("stop world \"Teleport\"") &&
          !toText(*world).contains("set world \"Other\"") && !toText(*world).contains("set world Other"));
    // Read back, the same rows on the World page (the list's order is the lines' and tells nothing: rows show in theirs).
    const auto reread = world ? parseManifest(toText(*world), error) : std::nullopt;
    CHECK(reread && std::set<std::string>(reread->world.begin(), reread->world.end()) == std::set<std::string>(world->world.begin(), world->world.end()));
    CHECK(!parseManifest("world \"Reveal the map\" Teleport\n", error)); // the older world line: gone
}

static void markerLine()
{
    std::string error;
    const auto manifest = parseManifest("map marker MapMarkerSystem at=0x568\n", error);
    CHECK(manifest && manifest->marker && manifest->marker->objectClass == "MapMarkerSystem" && manifest->marker->offset == 0x568);
    CHECK(toText(*manifest).contains("map marker MapMarkerSystem at=0x568\n"));
    CHECK(parseManifest(toText(*manifest), error)->marker->offset == 0x568);
    CHECK(!parseManifest("map marker MapMarkerSystem\n", error) && error.starts_with("line 1: map marker"));
    CHECK(!parseManifest("marker MapMarkerSystem 0x568\n", error) && error.contains("unknown line kind")); // the older form: gone
    CHECK(!parseManifest("map marker MapMarkerSystem at=568\n", error));
    // The player's markers among the map's places, by their ids.
    const std::string listed = "map marker MapMarkerSystem at=0x2A0[/16].0x4=0x240[/64].0x8>0x8:0x20\n";
    const auto record = parseManifest(listed, error);
    CHECK(record && record->marker->record && record->marker->record->idStride == 16 && record->marker->record->places == 0x240 &&
          record->marker->record->pointer == 8 && record->marker->record->at == 0x20 && toText(*record).contains(listed));
    for (const char* bad : {"0x2A0[/16].0x4", "0x2A0[/16].0x10=0x240[/64].0x8>0x8:0x20", "0x2A0[/16].0x4=0x240[/64].0x3C>0x8:0x20",
                            "0x2A0[/16].0x4=0x240[/64].0x8>0x8", "0x2A0[/16].0x4=0x240[/64].0x8>0x8:0x21", "0x2A0[/x].0x4=0x240[/64].0x8>0x8:0x20"})
        CHECK(!parseManifest("map marker MapMarkerSystem at=" + std::string(bad) + "\n", error));
    // The Overlay page's marks hidden while the game shows its mouse cursor.
    const auto hidden = parseManifest("overlayhide cursor\n", error);
    CHECK(hidden && hidden->overlayHidesWithCursor && toText(*hidden).contains("overlayhide cursor\n"));
    // Or while functions of the character answer true.
    const auto talks = parseManifest("overlayhide IsTalking()\noverlayhide Is_Seated2()\n", error);
    CHECK(talks && !talks->overlayHidesWithCursor && talks->overlayHidesWhile == std::vector<std::string>({"IsTalking", "Is_Seated2"}) &&
          toText(*talks).contains("overlayhide IsTalking()\noverlayhide Is_Seated2()\n"));
    for (const char* wrong : {"overlayhide menus\n", "overlayhide ()\n", "overlayhide Hero.IsTalking()\n", "overlayhide IsTalking(1)\n", "overlayhide\n"})
        CHECK(!parseManifest(wrong, error) && error.starts_with("line 1: overlayhide"));
    // The version the game shows, from a text of its main menu.
    const auto version = parseManifest("gameversion TextBlock:VersionLabel Text\n", error);
    CHECK(version && version->gameVersion == (std::pair<std::string, std::string>{"TextBlock:VersionLabel", "Text"}));
    CHECK(toText(*version).contains("gameversion TextBlock:VersionLabel Text\n"));
    CHECK(!parseManifest("gameversion TextBlock:VersionLabel\n", error) && error.starts_with("line 1: gameversion"));
    // This game's support version, and the menu it needs: one newer than this menu is refused, said first.
    const auto support = parseManifest("version 1.2.0\nrequires 0.1\n", error);
    CHECK(support && support->supportVersion == "1.2.0" && support->requiredMenu == "0.1");
    CHECK(toText(*support).contains("version 1.2.0\nrequires 0.1\n"));
    CHECK(!parseManifest("game\n", error) && error == "line 1: game needs a value"); // the same in every kit
    CHECK(!parseManifest("version 1.x\n", error) && error.starts_with("line 1: version"));
    CHECK(!parseManifest("requires 99.0.0\nunknownkey x\n", error) && error.starts_with("this game's support needs Pausewand 99.0.0"));
    CHECK(xm::versionNumbers("1.2.0") == (std::vector<int>{1, 2, 0}) && !xm::versionNumbers("1.2.3.4") && !xm::versionNumbers("1..2"));
    const auto checked = parseManifest("map marker MapMarkerSystem at=0x568 check=MapLibrary.IsMarkerSet {object:MapMarkerSystem}\n", error);
    CHECK(checked && checked->marker->isSetClass == "MapLibrary" && checked->marker->isSetFunction == "IsMarkerSet" &&
          checked->marker->isSetArgs == std::vector<std::string>{"{object:MapMarkerSystem}"});
    CHECK(toText(*checked).contains("map marker MapMarkerSystem at=0x568 check=MapLibrary.IsMarkerSet {object:MapMarkerSystem}\n"));
    CHECK(!parseManifest("map marker MapMarkerSystem at=0x568 check=MapLibrary\n", error));
}

static void describeLines()
{
    std::string error;
    const auto manifest = parseManifest("describe \"Unlimited item use\" \"Items used are not consumed.\"\n"
                                        "describe Slow Everything goes slower.\n", error);
    CHECK(manifest && manifest->descriptions.size() == 2);
    CHECK(manifest->descriptions.at("Unlimited item use") == "Items used are not consumed.");
    CHECK(manifest->descriptions.at("Slow") == "Everything goes slower.");
    const std::string text = toText(*manifest);
    CHECK(text.contains("describe \"Unlimited item use\" \"Items used are not consumed.\"\n") &&
          text.contains("describe Slow \"Everything goes slower.\"\n"));
    CHECK(parseManifest(text, error)->descriptions == manifest->descriptions);
    CHECK(!parseManifest("describe \"Unlimited item use\"\n", error) && error.starts_with("line 1: describe"));
}

static void setLines()
{
    std::string error;
    const auto manifest = parseManifest("set \"Unlimited item use\" ThingDataAsset ConsumedOnUse false\n"
                                        "set Slow GameSettings TimeScale 0.5\n", error);
    CHECK(manifest && manifest->sets.size() == 2);
    CHECK(manifest->sets[0].label == "Unlimited item use" && manifest->sets[0].objectClass == "ThingDataAsset" &&
          manifest->sets[0].field == "ConsumedOnUse" && manifest->sets[0].value == "false");
    CHECK(manifest->sets[1].label == "Slow" && manifest->sets[1].value == "0.5");
    const std::string text = toText(*manifest);
    CHECK(text.contains("set \"Unlimited item use\" ThingDataAsset ConsumedOnUse false\n") && text.contains("set Slow GameSettings TimeScale 0.5\n"));
    CHECK(parseManifest(text, error)->sets.size() == 2);
    CHECK(!parseManifest("set Slow GameSettings TimeScale\n", error) && error.starts_with("line 1: set"));
    // A field with spaces (a blueprint's), quoted, read and written back so.
    const auto spaced = parseManifest("set Parry CombatConfig \"Perfect Window Frames\" 24\n", error);
    CHECK(spaced && spaced->sets[0].field == "Perfect Window Frames" && spaced->sets[0].value == "24" &&
          toText(*spaced).contains("set Parry CombatConfig \"Perfect Window Frames\" 24\n"));
    CHECK(!parseManifest("set Parry CombatConfig \"Perfect Window 24\n", error) && error.starts_with("line 1: set")); // unclosed
    CHECK(!parseManifest("set Parry CombatConfig \"\" 24\n", error) && error.starts_with("line 1: set"));           // empty

    // Choice lines: a label, an option (the first the game's own), a field by name or by offset and size.
    const auto choices = parseManifest("choice \"Segments per phase\" 8 ClockSystemImpl 0x418:i32 8\n"
                                       "choice \"Segments per phase\" 12 ClockSystemImpl 0x1E8:i64 3600000\n"
                                       "choice Deadline \"Game's own\" TaskSettings HoursToWait 31\n", error);
    CHECK(choices && choices->choices.size() == 3);
    CHECK(choices && choices->choices[1].set.label == "Segments per phase" && choices->choices[1].option == "12" &&
          choices->choices[1].set.objectClass == "ClockSystemImpl" && choices->choices[1].set.field == "0x1E8:i64" &&
          choices->choices[1].set.value == "3600000");
    CHECK(choices && choices->choices[2].set.label == "Deadline" && choices->choices[2].option == "Game's own");
    CHECK(choices && parseManifest(toText(*choices), error)->choices.size() == 3);
    // A field by offset and size: its offset and bytes; one inside UObject's fields, misaligned or of no size is none.
    CHECK(rawField("0x1E8:i64") && rawField("0x1E8:i64")->offset == 0x1E8 && rawField("0x1E8:i64")->size == 8);
    CHECK(rawField("0x41B:i8") && rawField("0x41B:i8")->size == 1);
    const auto entry = rawField("0xD8[Backpack/32].0xC:i32");
    CHECK(entry && entry->table == 0xD8 && entry->entries == std::vector<std::string>(1, "Backpack") && entry->stride == 32 && entry->offset == 0xC && entry->size == 4);
    CHECK(rawField("0x1E8:i64")->table == -1);
    const auto both = rawField("0xD8[Backpack,Pouch/32].0xC:i32");
    CHECK(both && both->entries.size() == 2 && both->entries.back() == "Pouch" && !rawField("0xD8[Backpack,/32].0xC:i32"));
    for (const char* bad : {"0xD8[Backpack].0xC:i32", "0xD8[/32].0xC:i32", "0xD8[Backpack/32]0xC:i32", "0xD8[Backpack/32].0xC", "0xD8[Backpack/32].0x20:i32",
                            "0xD8[Backpack/32].0x4:i32", "0xD8[Backpack/x].0xC:i32", "0xD4[Backpack/32].0xC:i32", "0xD8[Backpack/32].0xD:i32", "0xD8[Backpack/4].0xC:i32"})
        CHECK(!rawField(bad));
    // A factor in a table of the executable: only as the exe class's, with a build line; 0 allowed among the factors.
    const auto inExe = exeField("0x1234560[/24].0x8>0x80:half");
    CHECK(inExe && inExe->table == 0x1234560 && inExe->stride == 24 && inExe->pointers == std::vector<std::int32_t>{8} && inExe->inner == 0x80);
    const auto some = exeField("0x1234560[35,84-149/24].0x8>0x80:half");
    CHECK(inExe && inExe->takes(0)); // no list: every entry
    CHECK(some && some->stride == 24 && some->takes(35) && some->takes(84) && some->takes(149));
    CHECK(some && !some->takes(36) && !some->takes(150));
    for (const char* bad : {"-1", "9-3", "35,", "3-", "a"})
        CHECK(!exeField("0x1234560[" + std::string(bad) + "/24].0x8>0x80:half"));
    for (const char* bad : {"0x1234560[/24].0x8>0x80", "0x1234560[/24].0x8>0x80:i64", "0x1234560[/24].0x8>0x81:half", "0x1234560[/24].0x14>0x80:half",
                            "0x1234560[/24].0x18>0x80:half", "0x1234560[/4].0x0>0x80:half", "0x1234564[/24].0x8>0x80:half", "1234560[/24].0x8>0x80:half",
                            "0x1234560[A/24].0x8>0x80:half", "0x1234560[/24]0x8>0x80:half", "0x1234560[/24].0x8:half", "0x1234560[/24].0x8>0x80:halfx", ""})
        CHECK(!exeField(bad));
    const auto real = exeField("0x1234560[/24].0x8>0x64:float"), divisor = exeField("0x1234560[/24].0x8>0x64:1/float");
    CHECK(real && real->number == ExeField::Number::Float && divisor && divisor->number == ExeField::Number::Divisor && divisor->inner == 0x64);
    CHECK(!exeField("0x1234560[/24].0x8>0x62:float") && !exeField("0x1234560[/24].0x8>0x64:1/half")); // a float's place: every 4 bytes
    // More pointers after the entry's own, each one's place a pointer's.
    const auto further = exeField("0x1234560[/24].0x8>0xC0>0x10>0x4:float");
    CHECK(further && (further->pointers == std::vector<std::int32_t>{8, 0xC0, 0x10}) && further->inner == 4);
    for (const char* bad : {"0xC4>0x4:float", "C0>0x4:float", ">0x4:float", "0xC0>:float", "0x10000>0x4:float"})
        CHECK(!exeField("0x1234560[/24].0x8>" + std::string(bad)));
    // The table's place and its entries' size, at their limits.
    CHECK(exeField("0x8[/8].0x0>0x80:half") && exeField("0x1234560[/1024].0x8>0x80:half"));
    CHECK(!exeField("0x0[/24].0x8>0x80:half") && !exeField("0x1234560[/1025].0x8>0x80:half"));
    // Through lists: each its place, which of its elements (an int of theirs), their size.
    const auto listed = exeField("0x1234560[/24].0x8>0x18[0x4=1,5-6/96].0x8[/48].0x4:i32");
    CHECK(listed && listed->number == ExeField::Number::Int && listed->inner == 4 && listed->lists.size() == 2 && inExe->number == ExeField::Number::Half && inExe->lists.empty());
    CHECK(listed && listed->lists[0].at == 0x18 && listed->lists[0].stride == 96 && listed->lists[0].kindAt == 4 && listed->lists[0].takes(5) && !listed->lists[0].takes(2));
    CHECK(listed && listed->lists[1].at == 8 && listed->lists[1].stride == 48 && listed->lists[1].takes(2)); // no list of kinds: every one
    for (const char* bad : {"0x18[0x4=/96].0x4:i32", "0x18[4=1/96].0x4:i32", "0x18[0x4=1/96]0x4:i32", "0x18[0x5=1/96].0x4:i32", "0x18[0x60=1/96].0x4:i32", "0x18[/96].0x60:i32",
                            "0x14[/96].0x4:i32", "0x18[/96].0x58[/48].0x4:i32", "0x18[/0].0x4:i32", "0x18[96].0x4:i32", "0x18[/96]:i32",
                            "0x7FFFFFFE:half", "0x7FFFFFF8[/96].0x4:i32", "0x18[0x7FFFFFFC=1/96].0x4:i32"}) // the last three: past an int once their size is added
        CHECK(!exeField("0x1234560[/24].0x8>" + std::string(bad)));
    const std::string exeLine = "choice Prices factors=1,0.5,0 exe 0x1234560[/24].0x8>0x80:half\n";
    const auto prices = parseManifest("build 1-2\n" + exeLine, error);
    CHECK(prices && (prices->choices[0].factors == std::vector<float>{1, 0.5f, 0}) && toText(*prices).contains(exeLine));
    CHECK(!parseManifest(exeLine, error) && error.contains("build line"));
    CHECK(!parseManifest("build 1-2\nchoice Prices factors=1,2 exe Cost\n", error) && error.contains("exe 0xTABLE"));
    CHECK(!parseManifest("build 1-2\nchoice Prices factors=1,2 C 0x1234560[/24].0x8>0x80:half\n", error));
    CHECK(!parseManifest("build 1-2\nchoice Prices Free exe 0x1234560[/24].0x8>0x80:half 0\n", error));
    CHECK(!parseManifest("build 1-2\nchoice Prices factors=1,2 exe 0x1234560[/24].0x8>0x80:half where Item=A\n", error));
    CHECK(!parseManifest("build 1-2\nchoice Prices Free exe Cost 0\n", error)); // the executable's: by factors only
    CHECK(parseManifest("choice Rich factors=1,0 Store Sets[].Max\n", error).has_value()); // a curve's keys: none ever rebuilt
    CHECK(parseManifest("choice Rich factors=1,0 Store Max\n", error).has_value());
    CHECK(!parseManifest("choice A factors=0,1 C F\n", error) && !parseManifest("choice A factors=1,-1 C F\n", error));
    CHECK(!rawField("0x10:i32") && !rawField("0x41A:i32") && !rawField("0x418") && !rawField("0x418:i16") && !rawField("HoursToWait"));
    // Refresh lines: a label, a class, a function quoted when it has spaces.
    const auto refreshes = parseManifest("refresh \"Segments per phase\" WBP_HudClock_C \"Setup Segment Display\"\n", error);
    CHECK(refreshes && refreshes->refreshes.size() == 1 && refreshes->refreshes[0].label == "Segments per phase" &&
          refreshes->refreshes[0].objectClass == "WBP_HudClock_C" && refreshes->refreshes[0].function == "Setup Segment Display");
    CHECK(refreshes && parseManifest(toText(*refreshes), error)->refreshes[0].function == "Setup Segment Display");
    CHECK(!parseManifest("refresh A WBP_HudClock_C\n", error) && error.starts_with("line 1: refresh"));
    CHECK(!parseManifest("refresh A C F extra\n", error) && error.starts_with("line 1: refresh"));
    // Empty quotes are no word; a tab separates words as a space does.
    CHECK(!parseManifest("choice A \"\" Cls Field 5\n", error) && error.starts_with("line 1: choice"));
    const auto tabbed = parseManifest("refresh A\tCls F\n", error);
    CHECK(tabbed && tabbed->refreshes[0].label == "A" && tabbed->refreshes[0].objectClass == "Cls");
    // An offset without its size, a size unknown, an offset inside UObject's own fields, a misaligned one, no number.
    for (const char* bad : {"choice A 1 C 0x418 8\n", "choice A 1 C 0x418:i16 8\n", "choice A 1 C 0x10:i32 8\n",
                            "choice A 1 C 0x41A:i32 8\n", "choice A 1 C 0x418:i32 many\n", "choice A 1 C 0x418:i32 12abc\n",
                            "choice A 1 C Field\n"})
        CHECK(!parseManifest(bad, error) && error.starts_with("line 1: choice"));
    // The times form: the factors (the first 1), a field by name, the label's lines all of it with the same factors.
    const auto timesChoice = parseManifest("choice \"Fast run\" factors=1,1.25,1.5,2,3 Profile:DA_Run Config.BaseSpeedScale\n"
                                           "choice \"Fast run\" factors=1,1.25,1.5,2,3 Profile:DA_Sprint Config.BaseSpeedScale\n", error);
    CHECK(timesChoice && timesChoice->choices.size() == 2 && timesChoice->choices[1].factors == std::vector<float>({1, 1.25f, 1.5f, 2, 3}) &&
          timesChoice->choices[1].set.objectClass == "Profile:DA_Sprint" && timesChoice->choices[1].set.value == "times");
    CHECK(timesChoice && parseManifest(toText(*timesChoice), error) &&
          parseManifest(toText(*timesChoice), error)->choices[0].factors == timesChoice->choices[0].factors);
    for (const char* bad : {"choice A factors=2,3 C F\n", "choice A factors=1 C F\n", "choice A factors=1,2 C 0x418:i32\n"})
        CHECK(!parseManifest(bad, error) && error.starts_with("line 1: choice"));
    CHECK(!parseManifest("choice A factors=1,2 C F\nchoice A factors=1,3 C G\n", error) && error.starts_with("choice A"));
    CHECK(!parseManifest("choice A 1,2 C F times\n", error)); // the older form: gone
    CHECK(!parseManifest("choice A factors=1,2 C F\nchoice A 8 C G 8\n", error) && error.starts_with("choice A"));
    CHECK(!parseManifest("set Slow GameSettings TimeScale 0.5 extra\n", error));
    // "watch": objects the game makes often (a menu's widgets) looked for every second.
    const auto watched = parseManifest("set \"Travel anywhere\" MapScreen TravelEnabled true watch\n", error);
    CHECK(watched && watched->sets[0].watch && watched->sets[0].value == "true" && !manifest->sets[0].watch);
    CHECK(toText(*watched).contains("set \"Travel anywhere\" MapScreen TravelEnabled true watch\n"));
    CHECK(!parseManifest("set Slow GameSettings TimeScale 0.5 watch extra\n", error));
    // A field through containers, and the elements chosen by a field beside it (an object's, a name's) or a map's key.
    const auto nested = parseManifest("set Quiet Config Overrides{}.Limit 0 where key=Tag.A,Tag.B watch\n"
                                      "choice Rich factors=1,2,5 StoreAsset Sets[].Items[].MostHeld where Item=ITM_Coin\n"
                                      "choice More factors=1,2 LootAsset Levels[].MostMoney\n", error);
    const std::vector<std::string> tags{"Tag.A", "Tag.B"};
    CHECK(nested && nested->sets[0].nested() && nested->sets[0].whereField == "key" && nested->sets[0].watch &&
          nested->sets[0].whereNames == tags);
    CHECK(nested && nested->choices[0].set.whereField == "Item" && nested->choices[0].set.whereNames.size() == 1 &&
          nested->choices[1].set.whereField.empty() && nested->choices[1].set.nested());
    CHECK(nested && toText(*nested).contains("set Quiet Config Overrides{}.Limit 0 where key=Tag.A,Tag.B watch\n") &&
          toText(*nested).contains("choice Rich factors=1,2,5 StoreAsset Sets[].Items[].MostHeld where Item=ITM_Coin\n"));
    CHECK(!parseManifest("set Quiet Config Limit 0 where key=Tag.A\n", error) && error.starts_with("line 1: set")); // no container
    CHECK(!parseManifest("set Quiet Config A{}.Limit 0 where key\n", error) && error.starts_with("line 1: set"));   // no names
    CHECK(!parseManifest("set Quiet Config A{}.Limit 0 where key=A,,B\n", error));                                 // an empty name
    CHECK(!parseManifest("set Quiet Config A{}.Limit 0 where =A\n", error) && error.starts_with("line 1: set"));     // no field
    CHECK(!parseManifest("set Quiet Config A{}.Limit 0 where key=\n", error) && error.starts_with("line 1: set"));   // no name
    CHECK(!parseManifest("set Quiet Config A{}.Limit 0 where key=A,\n", error) && error.starts_with("line 1: set")); // the last empty
    // A where that could never match: a key with no map as the last container, a field beside elements themselves.
    CHECK(!parseManifest("set Quiet Config A[].Limit 0 where key=A\n", error) && error.starts_with("line 1: set"));
    CHECK(!parseManifest("set Quiet Config A{}.B[].Limit 0 where key=A\n", error) && error.starts_with("line 1: set"));
    CHECK(!parseManifest("set Quiet Config Cooldowns{} 0 where Item=A\n", error) && error.starts_with("line 1: set"));
    CHECK(parseManifest("set Quiet Config Cooldowns{} 0 where key=A\n", error) && parseManifest("set Quiet Config A[].B{}.C 0 where key=A\n", error));
    CHECK(!parseManifest("choice Rich 2 Store Sets[].Max 5 where Item=Coin\n", error) && error.starts_with("line 1: choice"));
}

static void blockLines()
{
    std::string error;
    // After the parameter, the path from the player's character to the object it holds, when it is not the character
    // itself (its AI stub: the character's AgentComponent, then that component's Stub).
    const auto manifest = parseManifest("block Invisibility OnSomeoneNoticed Actor\n"
                                        "block \"Quiet steps\" OnNoiseHeard Instigator\n"
                                        "block Invisibility BP_MarkEnemy Agent AgentComponent.Agent\n"
                                        "answer Invisibility IsWatchedByGuards false\n", error);
    CHECK(manifest && manifest->blocks.size() == 4);
    CHECK(manifest->blocks[3].label == "Invisibility" && manifest->blocks[3].function == "IsWatchedByGuards" &&
          manifest->blocks[3].answer == "false" && manifest->blocks[3].parameter.empty());
    CHECK(manifest->blocks[0].answer.empty());
    CHECK(!parseManifest("answer Invisibility IsWatchedByGuards\n", error) && error.contains("answer <label>"));
    CHECK(!parseManifest("answer Invisibility IsWatchedByGuards false extra\n", error));
    CHECK(manifest->blocks[0].label == "Invisibility" && manifest->blocks[0].function == "OnSomeoneNoticed" &&
          manifest->blocks[0].parameter == "Actor" && manifest->blocks[0].fromPlayer.empty());
    CHECK(manifest->blocks[1].label == "Quiet steps");
    CHECK(manifest->blocks[2].fromPlayer == (std::vector<std::string>{"AgentComponent", "Agent"}));
    const std::string text = toText(*manifest);
    CHECK(text.contains("block Invisibility OnSomeoneNoticed Actor\n") && text.contains("block \"Quiet steps\" OnNoiseHeard Instigator\n") &&
          text.contains("block Invisibility BP_MarkEnemy Agent AgentComponent.Agent\n") &&
          text.contains("answer Invisibility IsWatchedByGuards false\n"));
    CHECK(parseManifest(text, error)->blocks[3].answer == "false");
    CHECK(!parseManifest("block Invisibility OnSomeoneNoticed\n", error) && error.starts_with("line 1: block"));
    CHECK(!parseManifest("block Invisibility BP_MarkEnemy Agent AgentComponent..Agent\n", error) && error.starts_with("line 1: block"));
}

// A place in a function's parameters given by hand: a word at an offset, or behind the pointer at one; written back as
// read, and anything else refused.
static void locations()
{
    using xm::unreal::parseLocation;
    using xm::unreal::locationText;
    CHECK(parseLocation("+0x20") && parseLocation("+0x20")->offset == 0x20 && parseLocation("+0x20")->inner == -1);
    CHECK(parseLocation("+0x8>+0x10") && parseLocation("+0x8>+0x10")->offset == 8 && parseLocation("+0x8>+0x10")->inner == 0x10);
    CHECK(locationText(*parseLocation("+0x8>+0x10")) == "+0x8>+0x10" && locationText(*parseLocation("+0x20")) == "+0x20");
    CHECK(!parseLocation("Actor") && !parseLocation("+0x") && !parseLocation("0x20") && !parseLocation("+0x8>") &&
          !parseLocation("+0x8>Actor") && !parseLocation("+0xZZ"));
}

// The artwork line: a game texture by its asset path, and the hex offsets from it to its Direct3D texture; it
// round-trips, and a line without offsets, or with one not in hex, is refused.
static void artworkLine()
{
    std::string error;
    const auto manifest = parseManifest("artwork /Game/UI/T_Loading_Fresco2.T_Loading_Fresco2 0x110 0x10 0xB8 0x20\n", error);
    CHECK(manifest && manifest->artwork && manifest->artwork->path == "/Game/UI/T_Loading_Fresco2.T_Loading_Fresco2" &&
          manifest->artwork->offsets == (std::vector<std::int32_t>{0x110, 0x10, 0xB8, 0x20}));
    CHECK(toText(*manifest).contains("artwork /Game/UI/T_Loading_Fresco2.T_Loading_Fresco2 0x110 0x10 0xB8 0x20\n"));
    CHECK(!parseManifest("artwork /Game/UI/T_Loading_Fresco2.T_Loading_Fresco2\n", error) && error.starts_with("line 1: artwork"));
    CHECK(!parseManifest("artwork /Game/UI/T.T 110\n", error) && error.starts_with("line 1: artwork"));
}

// The worldmap line: the map's pictures (a grid of textures), its calibration and the offsets down to Direct3D; it
// round-trips, and a wrong axis or a missing option is refused.
static void worldMapLine()
{
    std::string error;
    const std::string line = "worldmap Map grid=12x15 tile=2048 right=+Y up=-X origin=64666,-372834 scale=0.050436 "
                             "/Game/Map/AtlasTile_4_{x}_{y}.AtlasTile_4_{x}_{y} 0x110 0x10\n";
    const auto manifest = parseManifest(line, error);
    CHECK(manifest && manifest->worldMaps.size() == 1);
    if (manifest && manifest->worldMaps.size() == 1) {
        const auto& map = manifest->worldMaps[0];
        CHECK(map.label == "Map" && map.columns == 12 && map.rows == 15 && map.tile == 2048 && map.rightAxis == 'Y' &&
              map.rightSign == 1 && map.upAxis == 'X' && map.upSign == -1 && map.left == 64666 && map.bottom == -372834 &&
              map.scale == 0.050436 && map.path == "/Game/Map/AtlasTile_4_{x}_{y}.AtlasTile_4_{x}_{y}" &&
              map.offsets == (std::vector<std::int32_t>{0x110, 0x10}));
        CHECK(toText(*manifest).contains(line));
    }
    std::string sameAxis = line;
    sameAxis.replace(sameAxis.find("up=-X"), 5, "up=-Y");
    CHECK(!parseManifest(sameAxis, error) && error.starts_with("line 1: worldmap"));
    CHECK(!parseManifest("worldmap Map grid=1x1 tile=4096 right=+Y up=+X origin=0,0 /Game/M.M 0x10\n", error) &&
          error.starts_with("line 1: worldmap"));
    const std::string places = line + "map places /Game/Map/DT_Travel.DT_Travel field=Location_2_AB\nmap place 1-1_camp \"Woodcutters' camp\"\n";
    const auto placed = parseManifest(places, error);
    CHECK(placed && placed->worldMaps.size() == 1 && placed->worldMaps[0].placesTable == "/Game/Map/DT_Travel.DT_Travel" &&
          placed->worldMaps[0].placesField == "Location_2_AB" && placed->worldMaps[0].places.size() == 1 &&
          placed->worldMaps[0].places[0].first == "1-1_camp" && placed->worldMaps[0].places[0].second == "Woodcutters' camp");
    CHECK(placed && toText(*placed).contains("map places /Game/Map/DT_Travel.DT_Travel field=Location_2_AB\nmap place 1-1_camp \"Woodcutters' camp\"\n"));
    CHECK(!parseManifest("map places /Game/T.T field=Location\n", error) && error.starts_with("line 1: map places"));
    CHECK(!parseManifest(line + "map place 1-1_camp \"Camp\"\n", error) && error.starts_with("line 2: map place"));
    CHECK(!parseManifest(line + "map places /Game/T.T field=Location\nmap place 1-1_camp\n", error) && error.starts_with("line 3: map place"));
    // map places' names=: the rows' names read from the game; another word is refused.
    const auto named = parseManifest(line + "map places /Game/T.T field=SpotPosition names=SpotName\n", error);
    CHECK(named && named->worldMaps[0].placesNames == "SpotName" && toText(*named).contains("map places /Game/T.T field=SpotPosition names=SpotName\n"));
    CHECK(!parseManifest(line + "map places /Game/T.T field=SpotPosition names=SpotName extra\n", error) && error.starts_with("line 2: map places"));
    // Refused rather than read otherwise: a spaced value the inner line would split, an empty or repeated option.
    CHECK(!parseManifest(line + "map places /Game/T.T field=\"Bell Location\"\n", error) && error.starts_with("line 2: map places"));
    CHECK(!parseManifest(line + "map places /Game/T.T field=SpotPosition names=\n", error) && error.starts_with("line 2: map places"));
    CHECK(!parseManifest(line + "map places /Game/T.T field=A field=B\n", error) && error.starts_with("line 2: map places"));
    CHECK(!parseManifest(line + "map places /Game/T.T field=L\nmap place \"row a\" \"Camp\"\n", error) && error.starts_with("line 3: map place"));
    // A place of its own, by its world location: no table needed.
    const auto spot = parseManifest(line + "map place \"Old mill\" at=398700,545500,1090.5\n", error);
    CHECK(spot && spot->worldMaps.back().spots.size() == 1 && spot->worldMaps.back().spots[0].label == "Old mill" &&
          spot->worldMaps.back().spots[0].at == (std::array{398700.0, 545500.0, 1090.5}) &&
          toText(*spot).contains("map place \"Old mill\" at=398700,545500,1090.5\n"));
    CHECK(!parseManifest(line + "map place \"Mill\" at=1,2\n", error) && error.starts_with("line 2: map place"));
    CHECK(!parseManifest(line + "map place \"Mill\" at=1,2,3x\n", error) && error.starts_with("line 2: map place"));
    // Pins written in the manifest: a kind by its type, each a map place of that type.
    const std::string inlinePins = line + "map pins inline\nmap pin \"Stashes\" types=1 icon=gem\nmap place \"Stash\" at=10,20,30 type=1\n";
    const auto inlined = parseManifest(inlinePins, error);
    CHECK(inlined && inlined->worldMaps.back().pinsInline() && inlined->worldMaps.back().spots.size() == 1 &&
          inlined->worldMaps.back().spots[0].type == 1 && toText(*inlined).contains(inlinePins.substr(line.size())));
    CHECK(!parseManifest(line + "map pins inline\nmap pin \"Stashes\" types=1 icon=gem\nmap place \"Stash\" at=1,2,3 type=2\n", error) &&
          error.starts_with("line 4: map place")); // no kind of that type
    CHECK(!parseManifest(line + "map place \"Stash\" at=1,2,3 type=1\n", error) && error.starts_with("line 2: map place")); // no inline pins
    // Another map of the same world: the same pins, not the travel places, and none of its own.
    const std::string samePins = inlinePins + "map place \"Mill\" at=1,2,3\n" + xm::replaced(line, "worldmap ", "worldmap Second") + "map pins same\n";
    const auto same = parseManifest(samePins, error);
    CHECK(same && same->worldMaps.size() == 2 && same->worldMaps[1].spots.size() == 1 && same->worldMaps[1].spots[0].label == "Stash" &&
          toText(*same).ends_with("map pins same\n") && toText(*parseManifest(toText(*same), error)) == toText(*same));
    CHECK(!parseManifest(samePins + "map place \"Stash 2\" at=1,2,3 type=1\n", error) && error.contains("map place"));
    // Their taken state out of the saves: a pin with its spawn's id; a kind without any, state=none.
    const std::string savedPins = line + "map pins inline state=saves:Game/Saves\nmap pin \"Places\" types=1 icon=pin state=none\n"
                                         "map pin \"Weapons\" types=2 icon=sword\nmap place \"Rifle\" at=1,2,3 type=2 id=313349B240F127917CD5A9A2556CD7A5\n";
    const auto saved = parseManifest(savedPins, error);
    CHECK(saved && saved->worldMaps.back().pinsSaveFolder == "Game/Saves" && saved->worldMaps.back().pinsHaveState() &&
          saved->worldMaps.back().pinKinds[0].stateless && saved->worldMaps.back().spots[0].id == "313349B240F127917CD5A9A2556CD7A5" &&
          toText(*saved).contains(savedPins.substr(line.size())));
    CHECK(!parseManifest(line + "map pins inline\nmap pin \"W\" types=2 icon=sword\nmap place \"R\" at=1,2,3 type=2 id=12AB\n", error) &&
          error.starts_with("line 4: map place")); // not 32 hex digits
    CHECK(!parseManifest(line + "map place \"R\" at=1,2,3 id=313349B240F127917CD5A9A2556CD7A5\n", error) && error.starts_with("line 2: map place")); // an id without a type
    // A quoted label holding "=" is a label, not an option.
    const auto equalsLabel = parseManifest(line + "map places /Game/T.T field=L\nmap place r \"camp=north\"\n", error);
    CHECK(equalsLabel && equalsLabel->worldMaps[0].places.at(0).second == "camp=north");
    // map label: the layer named by a table row's text, after worldmap.
    const auto labelled = parseManifest(line + "map label /Game/DT.DT row=OldVillage text=MapName\n", error);
    CHECK(labelled && labelled->worldMaps[0].labelRow == "OldVillage" && labelled->worldMaps[0].labelField == "MapName" &&
          toText(*labelled).contains("map label /Game/DT.DT row=OldVillage text=MapName\n"));
    CHECK(!parseManifest("map label /Game/DT.DT row=OldVillage text=MapName\n", error) && error.starts_with("line 1: map label"));
    // map project: the character placed by the game's own projection; after worldmap only.
    const auto projected = parseManifest(line + "map project AtlasSubsystem.WorldPointToAtlas maps=OldVillage\n", error);
    CHECK(projected && projected->worldMaps[0].projectClass == "AtlasSubsystem" && projected->worldMaps[0].projectFunction == "WorldPointToAtlas" &&
          projected->worldMaps[0].projectMap == "OldVillage");
    CHECK(projected && toText(*projected).contains("map project AtlasSubsystem.WorldPointToAtlas maps=OldVillage\n"));
    CHECK(!parseManifest("map project AtlasSubsystem.Project maps=OldVillage\n", error) && error.starts_with("line 1: map project"));
    const auto regions = parseManifest(line + "map regions ZonesSubsystem.GetZoneIndexAtPoint table=/Game/DT_Regions.DT_Regions text=ZoneShownText\n", error);
    CHECK(regions && regions->worldMaps.at(0).regionClass == "ZonesSubsystem" && regions->worldMaps[0].regionTable == "/Game/DT_Regions.DT_Regions" &&
          toText(*regions).contains("map regions ZonesSubsystem.GetZoneIndexAtPoint table=/Game/DT_Regions.DT_Regions text=ZoneShownText\n"));
    CHECK(!parseManifest(line + "map regions ZonesSubsystem.GetZoneIndexAtPoint table=DT_Regions text=ZoneShownText\n", error) &&
          error.contains("map regions")); // a table's object path
    const auto outlined = parseManifest(line + "map regions outlines:BP_Region_C key=ZoneTitle names=UIManager.Translate\n", error);
    CHECK(outlined && outlined->worldMaps[0].regionOutlines() && outlined->worldMaps[0].regionClass == "BP_Region_C" &&
          toText(*outlined).contains("map regions outlines:BP_Region_C key=ZoneTitle names=UIManager.Translate\n"));
    CHECK(regions && !regions->worldMaps[0].regionOutlines());
    CHECK(!parseManifest(line + "map regions outlines:BP_Region_C key=ZoneTitle\n", error) && error.contains("map regions")); // no names
    CHECK(!parseManifest(line + "map regions outlines: key=ZoneTitle names=UIManager.Translate\n", error));                   // no class
    // The region of a place: the smallest outline around it.
    const std::vector<xm::unreal::Outline> land{{{{0, 0}, {10, 0}, {10, 10}, {0, 10}}, 1}, {{{2, 2}, {4, 2}, {4, 4}, {2, 4}}, 2}};
    CHECK(xm::unreal::regionAt(land, 8, 8) == 1);
    CHECK(xm::unreal::regionAt(land, 3, 3) == 2);
    CHECK(xm::unreal::regionAt(land, 11, 3) == 0);
    CHECK(xm::unreal::areaOf(land[1]) == 4);
    const auto visited = parseManifest(line + "map regions R.F table=/Game/T.T text=Name visited=HasSeenZone\n", error);
    CHECK(visited && visited->worldMaps[0].regionVisited == "HasSeenZone" &&
          toText(*visited).contains("map regions R.F table=/Game/T.T text=Name visited=HasSeenZone\n"));
    CHECK(!parseManifest(line + "map regions R.F table=/Game/T.T text=Name HasSeenZone\n", error) && error.contains("map regions"));
    CHECK(!parseManifest(line + "map regions R.F table=/Game/T.T text=Name visited=\n", error) && error.contains("map regions"));
    CHECK(!parseManifest(line + "map regions R.F table=/Game/T.T text=Name visited=A B\n", error) && error.contains("map regions"));
    // map pins and its kinds (map pin): the game's pins, their state from a TMap of the system's.
    const std::string pins = "map pins /Game/C.C place=MarkerPosition type=MarkerKind system=MarkerSystemImpl map=0x338 stride=32 library=Lib placeof=GetLocation stateof=GetState done=5 known=4,5\n";
    const auto pinned = parseManifest(line + pins + "map pin \"Camps and outposts\" types=37,38 icon=flame\nmap pin \"Monster nests\" types=42 icon=spirit\n", error);
    CHECK(pinned && pinned->worldMaps[0].pinsMap == 0x338 && pinned->worldMaps[0].pinsStride == 32 && pinned->worldMaps[0].pinsDone == 5 &&
          (pinned->worldMaps[0].pinsKnown == std::vector<int>{4, 5}) && pinned->worldMaps[0].pinKinds.size() == 2 &&
          (pinned->worldMaps[0].pinKinds[0].types == std::vector<int>{37, 38}) && pinned->worldMaps[0].pinKinds[0].label == "Camps and outposts");
    CHECK(pinned && toText(*pinned).contains(pins) && toText(*pinned).contains("map pin \"Camps and outposts\" types=37,38 icon=flame\n"));
    for (const char* wrong : {"map pins /Game/C.C place=L type=T system=Sys map=0x338 stride= library=Lib placeof=F stateof=G done=5 known=4\n", "map pins /Game/C.C place=L type=T system=Sys map=338 stride=32 library=Lib placeof=F stateof=G done=5 known=4\n",
                              "map pins /Game/C.C place=L type=T system=Sys map=0x338 stride=32 library=Lib placeof=F stateof=G done=5,6 known=4\n", "map pins C place=L type=T system=Sys map=0x338 stride=32 library=Lib placeof=F stateof=G done=5 known=4\n",
                              "map pins /Game/C.C place=L type=T system=Sys map=0x338 stride=32 library=Lib placeof=F stateof=G done=5 known=4,\n"})
        CHECK(!parseManifest(line + wrong, error) && error.contains("map pins"));
    CHECK(!parseManifest(line + "map pin \"Camps\" types=37 icon=flame\n", error) && error.contains("map pin")); // no map pins before
    CHECK(!parseManifest(line + pins + "map pin \"Camps\" types=300 icon=flame\n", error) && error.contains("map pin"));
    CHECK(!parseManifest(line + pins + "map pin types=37 icon=flame\n", error) && error.contains("map pin"));
    CHECK(!parseManifest(line + pins + "map pin \"Camps\" types=37 icon=flame colour=red\n", error) && error.contains("map pin")); // no such option
    CHECK(!parseManifest(line + "map project AtlasSubsystem.Project\n", error) && error.starts_with("line 2: map project"));
    CHECK(!parseManifest(line + "map project AtlasSubsystem maps=A\n", error) && error.starts_with("line 2: map project")); // no .Function
    CHECK(!parseManifest(line + "map project AtlasSubsystem.Project maps=A,\n", error) && error.starts_with("line 2: map project"));
    CHECK(!parseManifest(line + "map project AtlasSubsystem.Project maps=A,,B\n", error) && error.starts_with("line 2: map project"));
    CHECK(parseManifest(line + "map project AtlasSubsystem.Project maps=A,B\n", error));
    // Several worldmap lines: a layer each, the lines after one its own, kept in order through toText.
    const std::string second = "worldmap Valley grid=1x1 tile=2048 right=+Y up=+X origin=0,0 scale=1 /Game/V.V 0x10\n";
    const auto layered = parseManifest(line + "map project AtlasSubsystem.Project maps=OldVillage\n" + second + "map project AtlasSubsystem.Project maps=XiGu\n", error);
    CHECK(layered && layered->worldMaps.size() == 2 && layered->worldMaps[0].projectMap == "OldVillage" &&
          layered->worldMaps[1].label == "Valley" && layered->worldMaps[1].projectMap == "XiGu");
    const auto again = layered ? parseManifest(toText(*layered), error) : std::nullopt;
    CHECK(again && again->worldMaps.size() == 2 && again->worldMaps[1].projectMap == "XiGu" && again->worldMaps[0].projectMap == "OldVillage");
    // map travel: the game's own travel actor and its string field, quoted when it holds spaces; after map places only.
    const auto travelled = parseManifest(places + "map travel gs_transfer_step_C field=\"Trigger ID\"\n", error);
    CHECK(travelled && travelled->worldMaps[0].travelClass == "gs_transfer_step_C" && travelled->worldMaps[0].travelField == "Trigger ID");
    CHECK(travelled && toText(*travelled).contains("map travel gs_transfer_step_C field=\"Trigger ID\"\n"));
    CHECK(!parseManifest(line + "map travel gs_transfer_step_C field=\"Trigger ID\"\n", error) && error.starts_with("line 2: map travel"));
    CHECK(!parseManifest(places + "map travel gs_transfer_step_C field=\n", error) && error.starts_with("line 4: map travel"));
    // Places named by a localization key with their own number, the game's travel taking that number; a level's own map.
    const std::string level = "worldmap \"Old Camps\" grid=1x1 tile=4096 right=+X up=-Y origin=-100,-200 scale=0.5 world=Level_Two /Game/UI/T_Map.T_Map 0xA8\n";
    const std::string numbered = level + "map label ST_Game:map_2_name\nmap places ST_Game:place_{}_name\n"
                                         "map travel TravelTrigger.Notify field=PlaceId\nmap place \"12\" at=1,2,3\n";
    const auto camps = parseManifest(numbered, error);
    CHECK(camps && toText(*camps).contains(numbered));
    CHECK(camps && camps->worldMaps[0].world == "Level_Two" && camps->worldMaps[0].placesNumbered() && camps->worldMaps[0].labelRow.empty());
    const auto variants = parseManifest("worldmap Land grid=1x1 tile=64 right=+X up=-Y origin=0,0 scale=1 world=Land_A,Land_B /Game/UI/T_Map.T_Map 0xA8\n", error);
    CHECK(variants && variants->worldMaps[0].ofWorld("Land_A") && variants->worldMaps[0].ofWorld("land_b") && !variants->worldMaps[0].ofWorld("Land") &&
          !variants->worldMaps[0].ofWorld(""));
    CHECK(camps && camps->worldMaps[0].travelClass == "TravelTrigger" && camps->worldMaps[0].travelFunction == "Notify");
    CHECK(!parseManifest(level + "map places ST_Game:place_{}_name\nmap place Camp at=1,2,3\n", error));       // not a number
    CHECK(!parseManifest(level + "map places ST_Game:place_{}_name\nmap travel Notify field=PlaceId\n", error)); // no function
    CHECK(!parseManifest(level + "map places ST_Game:place_name\n", error) && !parseManifest(level + "map label ST_Game\n", error));
    // The same lines before the first map are every map's; one map above the other, each between its heights.
    const auto levelAt = [](const std::string& label, const std::string& heights) {
        return "worldmap " + label + " grid=1x1 tile=64 right=+X up=-Y origin=0,0 scale=1 " + heights + "/Game/UI/T_Map.T_Map 0xA8\n";
    };
    const std::string every = "map label ST_Game:map_{}_name\nmap places ST_Game:place_{}_name\nmap travel TravelTrigger.Notify field=PlaceId\n";
    const auto deep = parseManifest(every + levelAt("7.1", "heights=-50,100.5 ") + "map place 3 at=1,2,3\n" + levelAt("7.2", ""), error);
    CHECK(deep && deep->worldMaps.size() == 2 && deep->worldMaps[1].travelFunction == "Notify" && deep->worldMaps[1].labelTable == "ST_Game:map_{}_name");
    CHECK(deep && deep->worldMaps[0].atHeight(-50) && !deep->worldMaps[0].atHeight(100.5) && deep->worldMaps[1].atHeight(1e9));
    CHECK(deep && parseManifest(toText(*deep), error) && toText(*parseManifest(toText(*deep), error)) == toText(*deep));
    CHECK(!parseManifest(levelAt("7.1", "heights=5,5 "), error) && !parseManifest(levelAt("7.1", "") + levelAt("7.1", ""), error));
    CHECK(!parseManifest("map place 3 at=1,2,3\n" + level, error) && !parseManifest("map label /Game/T.T row=A text=Name\n" + level, error));
}

// The enemies line: where characters other than the player keep their health (for super damage); it round-trips, and a
// short line is refused.
static void enemiesLine()
{
    std::string error;
    const auto manifest = parseManifest("enemies CreatureAttributeSet Health\n", error);
    CHECK(manifest && manifest->enemies && manifest->enemies->setClass == "CreatureAttributeSet" &&
          manifest->enemies->health == "Health");
    CHECK(toText(*manifest).contains("enemies CreatureAttributeSet Health\n"));
    CHECK(!parseManifest("enemies CreatureAttributeSet\n", error) && error.starts_with("line 1:"));
    const auto hostile = parseManifest("hostiles AgentComponent/Agent AISubsystem GetEnemiesInRange {AgentComponent/Agent} 4000\n", error);
    CHECK(hostile && hostile->hostiles && hostile->hostiles->fromCharacter == "AgentComponent/Agent" &&
          hostile->hostiles->function == "GetEnemiesInRange" && hostile->hostiles->args.size() == 2);
    CHECK(toText(*hostile).contains("hostiles AgentComponent/Agent AISubsystem GetEnemiesInRange {AgentComponent/Agent} 4000\n"));
    CHECK(!parseManifest("hostiles AgentComponent/Agent AISubsystem\n", error) && error.starts_with("line 1: hostiles"));
}

// A file saved with a UTF-8 byte order mark (Notepad, PowerShell 5) reads as the same text: a creator's theme or
// manifest edited there is not refused for its first three bytes.
static void byteOrderMark()
{
    std::string error;
    const auto theme = parseTheme("\xEF\xBB\xBF# edited in Notepad\nname Marked\n", error);
    CHECK(theme && theme->name == "Marked");
    const auto manifest = parseManifest("\xEF\xBB\xBFgame Marked\nexe Marked.exe\n", error);
    CHECK(manifest && manifest->game == "Marked");
}

// PW_HAS: a field newer than the runtime's structure is told missing, so that a module built with a later 1.x can still
// start on an older runtime and do without it.
static void sdkFieldsAdded()
{
    PwHost host{};
    host.size = static_cast<std::uint32_t>(offsetof(PwHost, info)); // an older runtime: its structure ends before info
    CHECK(PW_HAS(&host, pointerMotion) && !PW_HAS(&host, info));
    host.size = sizeof(PwHost);
    CHECK(PW_HAS(&host, info) && PW_HAS(&host, section));
}

// Section lines, in every kit: a title then rows' labels (quoted with spaces), a title again kept as its own line (the
// menu adds them up); refused without a title, without a row, or with a quote not closed, with the line's number.
static void sectionLines()
{
    std::string error;
    const auto section = xm::syntax::section("\"Inventory and economy\" \"Unlimited carry weight\" Gold", error);
    CHECK((section && section->title == "Inventory and economy" &&
           section->labels == std::vector<std::string>{"Unlimited carry weight", "Gold"}));
    CHECK(!xm::syntax::section("", error) && error == "no title");
    CHECK(!xm::syntax::section("Combat", error) && error == "no row");
    CHECK(!xm::syntax::section("Combat \"Super damage", error) && error.contains("quote"));
    CHECK(!xm::syntax::section("Combat \"\"", error));
    CHECK(!xm::syntax::section("\"Open Combat", error) && error.contains("quote"));
    CHECK(!xm::syntax::section("\"Combat | Magic\" Parry", error) && error.contains("|")); // kept between titles

    const std::string lines = "section Combat \"Super damage\" Parry\nsection Survival \"Infinite Health\"\nsection Combat Dodge\n";
    const auto expected = std::vector<std::string>{"Combat", "Survival", "Combat"};
    const auto titles = [](const std::vector<xm::syntax::Section>& sections) {
        std::vector<std::string> found;
        for (const auto& each : sections)
            found.push_back(each.title);
        return found;
    };
    const auto unreal = parseManifest(lines, error);
    CHECK(unreal && titles(unreal->sections) == expected && unreal->sections[0].labels.size() == 2 && unreal->order.empty());
    CHECK(unreal && titles(parseManifest(toText(*unreal), error)->sections) == expected); // written back as read
    CHECK(!parseManifest("section Combat\n", error) && error.starts_with("line 1: section"));
    const auto cry = cry::parseManifest("exe G.exe\nengine cryengine\n" + lines, error);
    CHECK(cry && titles(cry->sections) == expected);
    CHECK(!cry::parseManifest("exe G.exe\nengine cryengine\nsection\n", error) && error.starts_with("line 3: section"));
    const auto red3 = xm::red3::parseManifest("game G\nexe G.exe\nengine redengine3\n" + lines, error);
    CHECK(red3 && titles(red3->sections) == expected);
    CHECK(!xm::red3::parseManifest("game G\nexe G.exe\nengine redengine3\nsection Combat\n", error) && error.starts_with("line 4: section"));
    const std::string red4Head = "game G\nexe G.exe\nengine redengine4\naddresses g.json\n";
    const auto red4 = xm::red4::parseManifest(red4Head + lines, error);
    CHECK(red4 && titles(red4->sections) == expected && red4->sections[2].labels == std::vector<std::string>{"Dodge"});
    CHECK(!xm::red4::parseManifest(red4Head + "section \"Open Combat\n", error) && error.starts_with("line 5: section"));
}

// A page in sections: headings, rows under them by kind (values to switches), those none names under "Other"; Up and Down
// skip what a closed section holds; Enter, Right, Left and a click fold; Left on a slider still steps; the closed
// sections kept in the settings; one section open at a time when asked; a page without sections as before.
static void menuSections()
{
    Menu menu("Root");
    bool health = true, stamina = false, fly = false;
    float speed = 1.0f;
    Page& player = menu.page("Player");
    player.toggle("Fly", &fly);
    player.toggle("Infinite Health", &health);
    player.slider("Run speed", &speed, 0.5f, 2.0f, 0.5f);
    player.toggle("Infinite Stamina", &stamina);
    player.info("Level", [] { return std::string("3"); });
    Page& world = menu.page("World");
    world.toggle("Freeze time", &fly);
    CHECK(player.sections().empty() && player.lines({}).size() == 5); // no section yet: the rows alone
    for (const char* label : {"Infinite Stamina", "Infinite Health", "Nowhere"})
        player.section("Survival", label);
    player.section("Movement", "Run speed");
    {
        Menu order("Root");
        bool on = false;
        float factor = 1.0f;
        Page& page = order.page("Order");
        page.toggle("Switch", &on);
        page.action("Action", [] {});
        page.slider("Factor", &factor, 1.0f, 3.0f, 1.0f);
        page.info("Value", [] { return std::string("1"); });
        for (const char* label : {"Switch", "Action", "Factor", "Value"})
            page.section("All", label);
        CHECK((page.sections()[0].rows == std::vector<std::size_t>{3, 2, 1, 0})); // values, factors, actions, switches
    }
    player.section("Survival", "Infinite Health"); // twice: the first kept
    world.section("Survival", "Infinite Health");  // no row of the World page: no sections there
    CHECK(world.sections().empty());
    const auto sections = player.sections();
    CHECK((sections.size() == 3 && sections[0].title == "Survival" && sections[0].rows == std::vector<std::size_t>{3, 1} &&
           sections[1].title == "Movement" && sections[2].title == kOtherSection && sections[2].rows == std::vector<std::size_t>{4, 0})); // values before switches
    CHECK(player.lines(sections).size() == 8); // three headings, five rows
    Page& gear = menu.page("Gear");
    gear.toggle("Fly", &fly);
    gear.toggle("Freeze time", &fly);
    gear.info("Weight", [] { return std::string("12"); });
    gear.section(kOtherSection, "Fly"); // a section titled "Other" takes the rows none names: one heading of that title
    CHECK((gear.sections().size() == 1 && gear.sections()[0].rows == std::vector<std::size_t>{2, 0, 1})); // sorted whole

    menu.toggleOpen();
    CHECK(!menu.play("s") && menu.current().headingFocused()); // the page opens on its first heading
    CHECK(!menu.play("d") && menu.current().selected() == 3);    // Infinite Stamina, the first named
    CHECK(!menu.play("l") && menu.current().headingFocused() && !player.open("Survival")); // Left on a switch: closed
    CHECK(!menu.play("d") && menu.current().headingFocused());   // Movement's heading, Survival's rows skipped
    CHECK(!menu.play("d") && menu.current().selected() == 2);
    CHECK(!menu.play("l") && near(speed, 0.5f) && player.open("Movement")); // a slider's Left steps, nothing closes
    CHECK(!menu.play("ul") && !player.open("Movement") && !menu.play("r") && player.open("Movement")); // Left, Right
    CHECK(!menu.play("s") && !player.open("Movement") && !menu.play("P") && menu.pinned().empty()); // Enter; no pin
    CHECK(!menu.play("uu") && menu.current().selected() == 0); // up wraps to the last row, Fly (after Level)
    menu.click(Spot::Heading, 0, false); // a click on Survival's heading opens it
    CHECK(player.open("Survival") && menu.current().headingFocused());

    const std::string saved = menu.settings();
    CHECK(saved.contains("Player/#closed\tMovement\n"));
    CHECK(menu.settings("Player/#closed\tSurvival\n") == saved); // an older line of the page: replaced, not kept
    Menu again("Root");
    bool more[3] = {};
    float speed2 = 1.0f;
    Page& page = again.page("Player");
    page.toggle("Infinite Health", &more[0]);
    page.slider("Run speed", &speed2, 0.5f, 2.0f, 0.5f);
    page.section("Survival", "Infinite Health");
    page.section("Movement", "Run speed");
    again.applySettings(saved);
    CHECK(page.open("Survival") && !page.open("Movement"));
    CHECK(again.go("Player>Run speed") && page.open("Movement")); // a row gone to: its section opened

    // One section open at a time: opening one closes the others on that page.
    again.oneSectionOpen() = true;
    CHECK(!again.play("{Player>Infinite Health}l") && !page.open("Survival") && page.open("Movement"));
    CHECK(!again.play("s") && page.open("Survival") && !page.open("Movement"));

    // A page rebuilt without the heading focused (here without any section): the focus on the selected row, the one
    // Enter acts on, not on the first line.
    Menu rebuilt("Root");
    bool grouped = true, first = false, second = false;
    rebuilt.root().dynamic("Live", [&](Page& live) {
        live.toggle("First", &first);
        live.toggle("Second", &second);
        if (grouped)
            live.section("Group", "Second");
    });
    CHECK(!rebuilt.play("{Live}sdd") && rebuilt.current().headingFocused() && rebuilt.current().selected() == 1); // Other's
    grouped = false;
    rebuilt.refill();
    const Page& live = rebuilt.current();
    CHECK(!live.headingFocused() && live.focus(live.sections(), live.lines(live.sections())) == 1);
    CHECK(!rebuilt.play("s") && second && !first);
}

// A REDengine 3 manifest: console commands, quoted labels, an amount's default, the {on} and {count} values.
// The grammar every engine's manifest shares (core/manifest_syntax): lines, then a row's parts.
static void manifestSyntax()
{
    std::string error;
    // Comments and blank lines left out, a BOM and CRLF ends taken off, a continuation joined with a line break, each
    // line numbered from its first.
    const auto read = xm::syntax::lines("\xEF\xBB\xBF# a comment\r\ngame My Game\r\n\r\nhold Health\r\n\tplayer.health = 100\r\n"
                                        "button world \"One hour\" wait(1)\n",
                                        error);
    CHECK(read && read->size() == 3);
    CHECK(read && (*read)[0].number == 2 && (*read)[0].kind == "game" && (*read)[0].rest == "My Game");
    CHECK(read && (*read)[1].number == 4 && (*read)[1].kind == "hold" && (*read)[1].rest == "Health\n\tplayer.health = 100");
    CHECK(read && (*read)[2].number == 6 && (*read)[2].kind == "button");
    // A continuation with no line before it, or after a comment: refused, with its line.
    CHECK(!xm::syntax::lines("  orphan\n", error) && error.find("line 1") != std::string::npos);
    CHECK(!xm::syntax::lines("# c\n  orphan\n", error) && error.find("line 2") != std::string::npos);
    // A line of its kind only: its rest starts with the continuation, no line break before it (a quoted label stays first).
    const auto headOnly = xm::syntax::lines("paramswitch\n  \"Carry more\" Capacity=2\n", error);
    CHECK(headOnly && (*headOnly)[0].rest == "\"Carry more\" Capacity=2");
    // Spaces ending a continuation line are not part of the text, as on a first line.
    const auto ending = xm::syntax::lines("hold X  \n\ta()  \t\n", error);
    CHECK(ending && (*ending)[0].rest == "X\n\ta()");

    // A row: a page word, a quoted label, options, flags, then the payload as written.
    // A setting line: its words (a quoted phrase one word, never an option), options anywhere after the first word (a
    // value quoted when it has spaces), flags; an empty or repeated option, an open quote refused.
    {
        const auto set = xm::syntax::setting("pin \"a=b c\" types=1,2 field=\"Trigger ID\" +loud x", error);
        CHECK(set && (set->words == std::vector<std::string>{"pin", "a=b c", "x"}) && set->options.at("types") == "1,2" &&
              set->options.at("field") == "Trigger ID" && set->flags.contains("loud"));
        CHECK(xm::syntax::setting("a=b c", error) && xm::syntax::setting("a=b c", error)->words.front() == "a=b"); // the first word is what
        CHECK(!xm::syntax::setting("pins t a=", error) && error.contains("empty"));
        CHECK(!xm::syntax::setting("pins t a=1 a=2", error) && error.contains("twice"));
        CHECK(!xm::syntax::setting("pin \"open", error) && error.contains("quote"));
    }
    auto r = xm::syntax::row("world \"Freeze time\" icon=clock +hostile testpause() / testunpause()", xm::syntax::Pages::PlayerOrWorld, error);
    CHECK(r && r->page == xm::syntax::Page::World && r->label == "Freeze time" && r->quoted);
    CHECK(r && r->options.size() == 1 && r->options.at("icon") == "clock" && r->flags == std::set<std::string>{"hostile"});
    CHECK(r && r->payload == "testpause() / testunpause()");
    // No page word: the player's page; a one-word label.
    r = xm::syntax::row("Invincible god()", xm::syntax::Pages::PlayerOrWorld, error);
    CHECK(r && r->page == xm::syntax::Page::Player && r->label == "Invincible" && !r->quoted && r->payload == "god()");
    // A page word as the label is quoted; without pages allowed, the first word is the label.
    r = xm::syntax::row("\"world\" go()", xm::syntax::Pages::PlayerOrWorld, error);
    CHECK(r && r->page == xm::syntax::Page::Player && r->label == "world");
    r = xm::syntax::row("world go()", xm::syntax::Pages::Player, error);
    CHECK(r && r->label == "world" && r->payload == "go()");
    // :: ends the options, for a payload that looks like one.
    r = xm::syntax::row("Count +minimum :: x=1 return x", xm::syntax::Pages::PlayerOrWorld, error);
    CHECK(r && r->flags == std::set<std::string>{"minimum"} && r->payload == "x=1 return x");
    // The options end at the first word that is neither; a payload keeps its line breaks.
    r = xm::syntax::row("Health player.soul:SetState('health', 9999)\n\tother()", xm::syntax::Pages::PlayerOrWorld, error);
    CHECK(r && r->options.empty() && r->payload == "player.soul:SetState('health', 9999)\n\tother()");
    // No payload where one is needed, an unclosed quote, no label: refused, said.
    CHECK(!xm::syntax::row("Lonely", xm::syntax::Pages::PlayerOrWorld, error) && error.find("nothing after") != std::string::npos);
    CHECK(!xm::syntax::row("\"Unclosed go()", xm::syntax::Pages::PlayerOrWorld, error) && error.find("quote") != std::string::npos);
    CHECK(!xm::syntax::row("", xm::syntax::Pages::PlayerOrWorld, error) && error.find("label") != std::string::npos);
    CHECK(!xm::syntax::row("world", xm::syntax::Pages::PlayerOrWorld, error) && error.find("label") != std::string::npos);
    // An error said with its line.
    CHECK(xm::syntax::at(12, "no value") == "line 12: no value");
    // A manifest's currency word names the money row and its notices; without one, the menu's own gold texts.
    CHECK(xm::syntax::goldLabel("") == "Gold to add" && xm::syntax::goldLabel("groschen") == "Groschen to add" &&
          xm::syntax::goldNotice("dust", 50) == "Added 50 dust" && xm::syntax::goldNotice("dust", -5) == "Removed 5 dust" &&
          xm::syntax::goldNotice("", 7) == "Added 7 gold");
}

// REDengine 4: the player's movement keys, from UserSettings.json as the game writes it (a player on E S D F, Q to jump).
// Two rows on one field (a switch's 0 over a multiplier): the game's own number is kept through both, in any order.
static void rowsSharingAField()
{
    struct Row {
        std::optional<ManifestValue> value;
        std::uintptr_t address = 0x1000, savedAt = 0;
    };
    std::vector<std::unique_ptr<Row>> rows;
    for (int i = 0; i < 3; ++i) {
        rows.push_back(std::make_unique<Row>());
        rows.back()->value.emplace();
    }
    Row &invincible = *rows[0], &taken = *rows[1], &elsewhere = *rows[2];
    taken.value->scale.emplace();
    elsewhere.address = elsewhere.savedAt = 0x2000;
    using unreal::sharing;
    CHECK(!sharing(rows, invincible) && !sharing(rows, taken));
    taken.savedAt = 0x1000;
    CHECK(sharing(rows, invincible) == &taken);      // turned on after: the field holds the multiplier's number
    CHECK(!sharing(rows, invincible, true));         // and a multiplier does not win over the switch
    invincible.savedAt = 0x1000;
    CHECK(sharing(rows, taken, true) == &invincible); // the switch does
    taken.savedAt = 0;
    CHECK(!sharing(rows, invincible));               // the last one gives the field back
    invincible.address = 0;
    CHECK(!sharing(rows, invincible));               // its field not found: shared with no one
    invincible.address = 0x1000;
    taken.savedAt = 0x1000;
    taken.value->kind = invincible.value->kind = ValueKind::Flag;
    CHECK(!sharing(rows, invincible));               // flags: each its own bits
}

static void red4Bindings()
{
    const std::string json = R"({
  "data": [
    {
      "group_name": "/key_bindings/SettingsGeneral",
      "options": [ { "name": "forward", "type": "name", "value": "IK_Z", "default_value": "IK_Z" } ]
    },
    {
      "group_name": "/key_bindings/SettingsLocomotion",
      "options": [
        { "name": "forward", "type": "name", "value": "IK_E", "default_value": "IK_W" },
        { "name": "back", "type": "name", "value": "IK_D", "default_value": "IK_S" },
        { "name": "left", "type": "name", "default_value": "IK_A" },
        { "name": "right", "type": "name", "value": "IK_F", "default_value": "IK_D" },
        { "name": "jump", "type": "name", "value": "IK_Q", "default_value": "IK_Space" },
        { "name": "sprintHold", "type": "name", "value": "IK_RShift", "default_value": "IK_RShift" },
        { "name": "crouchHold", "type": "name", "value": "IK_RControl", "default_value": "IK_RControl" },
        { "name": "crouchToggle", "type": "name", "value": "IK_C", "default_value": "IK_C" }
      ]
    },
    { "group_name": "/key_bindings/SettingsVehicle", "options": [ { "name": "jump", "type": "name", "value": "IK_X" } ] }
  ]
})";
    const xm::red4::Bindings keys = xm::red4::parseBindings(json);
    CHECK(keys.found() && keys.forward == std::vector<int>{'E'} && keys.back == std::vector<int>{'D'});
    CHECK(keys.left == std::vector<int>{'A'}); // no value: its default
    CHECK(keys.right == std::vector<int>{'F'} && keys.up == std::vector<int>{'Q'});
    CHECK(keys.down == (std::vector<int>{xm::red3::virtualKey("IK_RControl"), 'C'}) &&
          keys.fast == std::vector<int>{xm::red3::virtualKey("IK_RShift")} && keys.fast[0] != 0);
    CHECK(!xm::red4::parseBindings("{}").found());
}

// Little-endian bytes of a number, for the files the tests build.
template <typename T>
static std::string le(T value)
{
    std::string bytes(sizeof(T), '\0');
    std::memcpy(bytes.data(), &value, sizeof(T));
    return bytes;
}

// A CR2W property: its name's and type's indexes, its size (counting itself), its value.
static std::string cr2wProperty(std::uint16_t name, std::uint16_t type, const std::string& value)
{
    return le(name) + le(type) + le(static_cast<std::uint32_t>(4 + value.size())) + value;
}

// A CR2W struct's value: a zero byte, its fields, a zero name.
static std::string cr2wStruct(const std::string& fields)
{
    return std::string(1, '\0') + fields + std::string(2, '\0');
}

// A CR2W file as the engine writes one: its names (the first empty), imports, and one object of `klass` (a name's index)
// holding `fields`.
static std::string cr2wFile(const std::vector<std::string>& names, const std::vector<std::string>& imports, std::uint16_t klass,
                            const std::string& fields)
{
    std::string strings, nameTable, importTable;
    for (const std::string& name : names) {
        nameTable += le(static_cast<std::uint32_t>(strings.size())) + le(std::uint32_t{0});
        strings += name + '\0';
    }
    for (const std::string& path : imports) {
        importTable += le(static_cast<std::uint32_t>(strings.size())) + le(std::uint32_t{0});
        strings += path + '\0';
    }
    const std::string chunk = std::string(1, '\0') + fields;
    const std::uint32_t stringsAt = 160, namesAt = stringsAt + static_cast<std::uint32_t>(strings.size());
    const std::uint32_t importsAt = namesAt + static_cast<std::uint32_t>(nameTable.size());
    const std::uint32_t exportsAt = importsAt + static_cast<std::uint32_t>(importTable.size()), chunkAt = exportsAt + 24;
    std::string file = "CR2W" + std::string(36, '\0');
    const std::pair<std::uint32_t, std::uint32_t> tables[10] = {{stringsAt, static_cast<std::uint32_t>(strings.size())},
                                                                {namesAt, static_cast<std::uint32_t>(names.size())},
                                                                {importsAt, static_cast<std::uint32_t>(imports.size())},
                                                                {0, 0},
                                                                {exportsAt, 1}};
    for (const auto& [offset, count] : tables)
        file += le(offset) + le(count) + le(std::uint32_t{0});
    file += strings + nameTable + importTable;
    file += le(klass) + le(std::uint16_t{0}) + le(std::uint32_t{0}) + le(static_cast<std::uint32_t>(chunk.size())) + le(chunkAt) +
            le(std::uint32_t{0}) + le(std::uint32_t{0});
    return file + chunk;
}

// REDengine 4's files: an icon atlas and its texture read from CR2W files, an icon cut from it, an archive's file.
static void red4Resources()
{
    // An atlas: an enum first (a plain value of two bytes), then its slots, the first naming its texture and a part.
    enum : std::uint16_t { kAtlas = 1, kSlots, kSlotsType, kTexture, kTextureType, kParts, kPartsType, kPartName, kCName,
                           kIcon, kRect, kRectF, kLeft, kFloat, kTop, kRight, kBottom, kPlatform, kPlatformType, kPc };
    const std::vector<std::string> names = {"", "inkTextureAtlas", "slots", "[3]inkTextureSlot", "texture", "raRef:CBitmapTexture",
        "parts", "array:inkTextureAtlasMapper", "partName", "CName", "icon_a", "clippingRectInUVCoords", "RectF", "Left",
        "Float", "Top", "Right", "Bottom", "cookingPlatform", "ECookingPlatform", "PLATFORM_PC"};
    const std::string rect = cr2wStruct(cr2wProperty(kLeft, kFloat, le(0.25f)) + cr2wProperty(kTop, kFloat, le(0.0f)) +
                                        cr2wProperty(kRight, kFloat, le(0.75f)) + cr2wProperty(kBottom, kFloat, le(0.5f)));
    const std::string part = cr2wStruct(cr2wProperty(kPartName, kCName, le(std::uint16_t{kIcon})) + cr2wProperty(kRect, kRectF, rect));
    const std::string slot = cr2wStruct(cr2wProperty(kTexture, kTextureType, le(std::uint16_t{1})) +
                                        cr2wProperty(kParts, kPartsType, le(std::uint32_t{1}) + part));
    const std::string atlasFields = cr2wProperty(kPlatform, kPlatformType, le(std::uint16_t{kPc})) +
                                    cr2wProperty(kSlots, kSlotsType, le(std::uint32_t{2}) + slot + cr2wStruct(""));
    std::string error;
    const auto atlasFile = xm::red4::readCr2w(cr2wFile(names, {"base\\icons\\a.xbm"}, kAtlas, atlasFields), error);
    CHECK(atlasFile && error.empty() && atlasFile->chunks.size() == 1);
    const xm::red4::Node* platform = atlasFile && !atlasFile->chunks.empty() ? atlasFile->chunks[0].second.field("cookingPlatform") : nullptr;
    CHECK(platform && atlasFile->name(*platform) == "PLATFORM_PC");
    const auto atlas = atlasFile ? xm::red4::readAtlas(*atlasFile, error) : std::nullopt;
    CHECK(atlas && atlas->texture == "base\\icons\\a.xbm" && atlas->parts.size() == 1);
    CHECK(atlas && atlas->parts.contains(xm::red4::nameHash("icon_a")) &&
          atlas->parts.at(xm::red4::nameHash("icon_a")) == (std::array<float, 4>{0.25f, 0.0f, 0.75f, 0.5f}));
    CHECK(!xm::red4::readCr2w("CR2W", error) && !error.empty());                        // cut short
    CHECK(!xm::red4::readCr2w(cr2wFile(names, {}, kAtlas, atlasFields).substr(0, 300), error)); // an object past its end
    const std::string damagedCount = cr2wProperty(kSlots, kSlotsType, le(std::uint32_t{0xFFFFFFFF}) + slot);
    const auto damaged = xm::red4::readCr2w(cr2wFile(names, {}, kAtlas, damagedCount), error);
    CHECK(damaged && !xm::red4::readAtlas(*damaged, error)); // stops at its end, not at 4 billion items: its bytes, no slots
    // A journal path's hash: checked once against a game's own list (554 of 554 found, 2026-12-15).
    CHECK(xm::red4::journalHash("points_of_interest/some_group/one_of_its_points") == 3001377020u);

    // A texture, 4 x 2, 8-bit RGBA (no compression written: the default), its rows bottom up: read upright.
    const std::vector<std::string> textureNames = {"", "CBitmapTexture", "width", "Uint32", "height"};
    const std::string textureFields = cr2wProperty(2, 3, le(std::uint32_t{4})) + cr2wProperty(4, 3, le(std::uint32_t{2}));
    const auto textureFile = xm::red4::readCr2w(cr2wFile(textureNames, {}, 1, textureFields), error);
    std::string pixels(4 * 2 * 4, '\0');
    for (int x = 0; x < 4; ++x) {
        pixels[x * 4] = static_cast<char>(200);     // the bottom row, first in the file: red
        pixels[16 + x * 4 + 1] = static_cast<char>(200); // the top row: green
        pixels[x * 4 + 3] = pixels[16 + x * 4 + 3] = static_cast<char>(255);
    }
    int width = 0, height = 0;
    const std::vector<std::uint8_t> rgba = textureFile ? xm::red4::readTexture(*textureFile, pixels, width, height, error)
                                                       : std::vector<std::uint8_t>{};
    CHECK(width == 4 && height == 2 && rgba.size() == 32 && rgba[1] == 200 && rgba[16] == 200);

    // The atlas's part (its middle half, the top row): 2 x 1, centered in a transparent square of 2.
    int side = 0;
    const std::array<float, 4> partRect = atlas && !atlas->parts.empty() ? atlas->parts.begin()->second : std::array<float, 4>{};
    const std::vector<std::uint8_t> icon = xm::red4::iconOf(rgba, width, height, partRect, 128, side);
    CHECK(side == 2 && icon.size() == 16 && icon[3] == 255 && icon[1] == 200 && icon[11] == 0); // the row on top here: 0 of 1
    const std::vector<std::uint8_t> small = xm::red4::iconOf(rgba, width, height, {0, 0, 1, 1}, 2, side);
    // The whole texture in a square of 4 (a transparent row above and below), averaged into 2 x 2: half covered.
    CHECK(side == 2 && small[1] == 200 && small[8] == 200 && small[3] == 128);
    CHECK(xm::red4::iconOf(rgba, width, height, {0.5f, 0, 0.5f, 1}, 128, side).empty() && side == 0); // no pixel

    // An archive holding one file of two stored segments (its CR2W, its buffer); a packed one, nothing to unpack it.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "pw_red4_archive";
    std::filesystem::create_directories(folder);
    const std::string first = "CR2Wbytes", second = "pixels", packed = "KARK0000kraken";
    std::string data = first + second + packed;
    std::string index = le(std::uint32_t{0}) + le(std::uint32_t{0}) + le(std::uint64_t{0}) + le(std::uint32_t{2}) +
                        le(std::uint32_t{3}) + le(std::uint32_t{0});
    const auto fileEntry = [](std::uint64_t hash, std::uint32_t first, std::uint32_t end) {
        return le(hash) + le(std::uint64_t{0}) + le(std::uint32_t{0}) + le(first) + le(end) + le(std::uint64_t{0}) + std::string(20, '\0');
    };
    index += fileEntry(xm::red4::nameHash("base\\a.xbm"), 0, 2) + fileEntry(xm::red4::nameHash("base\\b.xbm"), 2, 3);
    const std::uint64_t dataAt = 20;
    index += le(dataAt) + le(static_cast<std::uint32_t>(first.size())) + le(static_cast<std::uint32_t>(first.size()));
    index += le(dataAt + first.size()) + le(static_cast<std::uint32_t>(second.size())) + le(static_cast<std::uint32_t>(second.size()));
    index += le(dataAt + first.size() + second.size()) + le(static_cast<std::uint32_t>(packed.size())) + le(std::uint32_t{100});
    std::ofstream(folder / "test.archive", std::ios::binary)
        << "RDAR" << le(std::uint32_t{12}) << le(dataAt + data.size()) << le(static_cast<std::uint32_t>(index.size())) << data << index;
    const xm::red4::Archives archives({folder, folder / "missing"}, nullptr);
    CHECK(archives.size() == 2);
    const std::vector<std::string> parts = archives.read(xm::red4::nameHash("base\\a.xbm"), error);
    CHECK(parts == (std::vector<std::string>{first, second}));
    CHECK(archives.read(xm::red4::nameHash("base\\b.xbm"), error).empty() && error.find("unpack") != std::string::npos);
    CHECK(archives.read(xm::red4::nameHash("base\\c.xbm"), error).empty() && error == "in no archive");
    // A damaged count of segments, far more than the index holds: the archive left out.
    std::string badIndex = index;
    badIndex.replace(20, 4, "\xFF\xFF\xFF\xFF");
    std::ofstream(folder / "test.archive", std::ios::binary)
        << "RDAR" << le(std::uint32_t{12}) << le(dataAt + data.size()) << le(static_cast<std::uint32_t>(badIndex.size())) << data << badIndex;
    CHECK(xm::red4::Archives({folder}, nullptr).size() == 0);
    std::filesystem::remove_all(folder);
}

// REDengine 4: a manifest of function calls, each call's parts, the engine's hashes.
static void red4Manifest()
{
    std::string error;
    const auto red4Lines = [&](const std::string& lines) {
        return xm::red4::parseManifest("game G\nexe G.exe\nengine redengine4\naddresses g.json\n" + lines, error);
    };
    const auto manifest = red4Lines("gold gameTransactionSystem.GiveItemByTDBID(player, Items.money, {count})\n"
                                    "button \"Heal\" player.Heal(100)\nbutton world Night SetTime(22, \"a b, c\")\n"
                                    "amount Bullets default=50 :: T.Give(player, Ammo.x, {count}); T.Done()\n"
                                    "describe Heal Back to full health.\n");
    CHECK(manifest && manifest->addresses == "g.json" && manifest->calls.size() == 1 && manifest->worldCalls.size() == 1 &&
          manifest->amounts.size() == 1 && manifest->amounts[0].amount == "50" && manifest->descriptions.at("Heal") == "Back to full health.");
    // A button to a place: its flag, its lines needed; no other kind takes it.
    const std::string goes = "position player.Here()\nteleport T.Go(player, {x} {y} {z} 1)\n";
    const auto placed = red4Lines(goes + "button world Objective +place $m = Pins.Tracked(); $m.Where()\nbutton Heal player.Heal(1)\n");
    CHECK(placed && placed->worldCalls.at(0).place && placed->worldCalls[0].call == "$m = Pins.Tracked(); $m.Where()" && !placed->calls.at(0).place);
    CHECK(!red4Lines("button Objective +place Pins.Where()\n") && error.contains("position and teleport"));
    CHECK(!red4Lines(goes + "hold Objective +place Pins.Where()\n") && error.contains("+place"));
    // A title line: its calls, as written.
    // Auto loot's: a hold naming where from, and the remove line's options; a plain remove line as before.
    const std::string bag = "give T.Give(player, {key}, {count})\ngroup Gun Weapons\n";
    const std::string taking = " if Full unless Kept T.Take($each, player, {item}, {count}) if $each.Shut(player) == 0\n";
    const std::string rules = "group Things.coin Money\nremove quest=Quest,Hidden graded=Weapons value=T.Sells(game,$item) combat=?player.Fights() full=T.Has(playerid,Too.Much) T.Drop(player, {item}, {count})\n";
    const auto loots = red4Lines(bag + rules + "hold \"Auto loot\" near=5 loot=chests owned=Theirs quest=Kept TSQ_ALL Chest" + taking);
    CHECK(loots && loots->holds[0].quest == "Kept");
    CHECK(loots && loots->holds.size() == 1 && loots->holds[0].source == 3 && loots->holds[0].owned == "Theirs" && loots->holds[0].within == 5);
    CHECK(loots && loots->remove == "T.Drop(player, {item}, {count})" && loots->loot.quest.size() == 2 && loots->loot.graded.size() == 1 &&
          loots->loot.combat == "?player.Fights()" && loots->loot.value == "T.Sells(game,$item)" && loots->groups.contains("Things.coin") && loots->loot.full == "T.Has(playerid,Too.Much)");
    const auto plain = red4Lines(bag + "remove T.Drop(player, {item}, {count})\nhold Heal near=5 TSQ_ALL T.Heal($each)\n");
    CHECK(plain && plain->remove == "T.Drop(player, {item}, {count})" && plain->loot.combat.empty() && !plain->holds.at(0).source);
    for (const char* wrong : {"near=5 loot=roof", "loot=chests", "near=5 owned=Theirs", "near=5 quest=Kept", "near=5 loot=chests quest=a,b", "near=5 loot=chests owned=a,b", "near=5 every=100 loot=chests"})
        CHECK(!red4Lines(bag + rules + "hold \"Auto loot\" " + wrong + " TSQ_ALL Chest" + taking) && error.contains("hold"));
    CHECK(!red4Lines(bag + rules + "hold \"Auto loot\" near=5 loot=chests TSQ_ALL T.Take($each, player)\n") && error.contains("{item}"));
    CHECK(!red4Lines(bag + "hold \"Auto loot\" near=5 loot=chests TSQ_ALL Chest" + taking) && error.contains("remove"));
    for (const char* wrong : {"remove quest=a,,b T.Drop(1)\n", "remove combat=nothing T.Drop(1)\n", "remove heavy=1 T.Drop(1)\n", "remove quest=Quest\n",
                              "remove value=T.Sells(game) T.Drop(1)\n"})
        CHECK(!red4Lines(bag + wrong) && error.contains("remove"));
    CHECK(!red4Lines("group Things. Money\n") && error.contains("group"));
    // The map: the square drawn, the model's meshes and blocks, the points of interest and the kinds shown.
    const std::string red4Map = "worldmap \"Old Town\" from=-8192,-8192 size=16384 detail=2 levels=6 tile=512\n";
    const auto city = red4Lines(red4Map + "map mesh a\\t.mesh part=terrain at=-2255,-3050\nmap mesh a\\r.mesh part=roads +turned\n"
                                          "map blocks a\\w.xbm least=-1,-2,-3 most=4,5,6 size=197.5\nmap pins a.poi journal=b.journal,c.journal\n"
                                          "map pin \"Assault in Progress\" types=GangWatch,Outpost icon=swords +done\n");
    CHECK(city && city->worldMap && city->worldMap->label == "Old Town" && city->worldMap->x == -8192 && city->worldMap->levels == 6 &&
          city->worldMap->models.size() == 2 && city->worldMap->models[0].x == -2255.0f && !city->worldMap->models[0].turned &&
          city->worldMap->models[1].turned && city->worldMap->models[1].part == xm::red4::WorldMap::Part::Roads &&
          city->worldMap->blocks.size() == 1 && city->worldMap->blocks[0].most[2] == 6.0f && city->worldMap->blocks[0].size == 197.5f);
    CHECK(city && city->mapPins && city->mapPins->journals.size() == 2 && city->mapPins->kinds.size() == 1 && city->mapPins->kinds[0].ends);
    CHECK(!red4Lines("worldmap A from=0,0 size=1000 detail=2 levels=6 tile=512\n") && error.contains("whole number of tiles"));
    for (const char* wrong : {"levels=0.5 tile=512", "levels=1.5 tile=512", "levels=9 tile=512", "levels=1 tile=0.5", "levels=1 tile=2048"})
        CHECK(!red4Lines(std::string("worldmap A from=0,0 size=16384 detail=2 ") + wrong + "\n") && error.contains("worldmap"));
    CHECK(!red4Lines("worldmap A from=nan,0 size=16384 detail=2 levels=6 tile=512\n") && !red4Lines("worldmap A from=0,0 size=inf detail=2 levels=6 tile=512\n"));
    CHECK(!red4Lines(red4Map + red4Map) && error.contains("once"));
    CHECK(!red4Lines("map mesh a part=terrain\n") && error.contains("after the worldmap"));
    CHECK(!red4Lines(red4Map + "map mesh a part=sky\n") && error.contains("part="));
    CHECK(!red4Lines(red4Map + "map blocks a least=1,2 most=3,4,5 size=6\n") && error.contains("least="));
    CHECK(!red4Lines(red4Map + "map pin A types=B icon=chest\n") && error.contains("after the map pins"));
    const auto titled = red4Lines("title $h = inkMenuScenario.GetSystemRequestsHandler(); $h.IsPreGame()\n");
    CHECK(titled && titled->title == "$h = inkMenuScenario.GetSystemRequestsHandler(); $h.IsPreGame()");
    // An inmenu line: its calls, as written, checked as calls.
    const std::string inMenuCalls = "$d = GetAllBlackboardDefs(); $bb = gameBlackboardSystem.Get($d); ?$bb.GetBool(none)";
    const auto inMenu = red4Lines("inmenu " + inMenuCalls + "\n");
    CHECK(inMenu && inMenu->inMenus.size() == 1 && inMenu->inMenus[0].calls == inMenuCalls && !inMenu->inMenus[0].from);
    // A second one, a number from which it hides.
    const auto scenes = red4Lines("inmenu " + inMenuCalls + "\ninmenu from=3 ?$bb.GetInt(1)\n");
    CHECK(!scenes && error.find("not kept") != std::string::npos); // each line keeps its own values
    const auto scene = red4Lines("inmenu A.Menu(1)\ninmenu from=3 A.Scene(1)\n");
    CHECK(scene && scene->inMenus.size() == 2 && scene->inMenus[1].calls == "A.Scene(1)" && scene->inMenus[1].from == 3.0);
    CHECK(scene && scene->inMenus[0].holds(1) && scene->inMenus[0].holds(-1) && !scene->inMenus[0].holds(0) && // any but 0
          scene->inMenus[1].holds(3) && scene->inMenus[1].holds(4) && !scene->inMenus[1].holds(2));
    // The view out of the character's eyes: its place, its three parts, each knowing $camera; beside it, how far and when not.
    const std::string cameraLine = "freecamera $camera = player.Camera()\n", outside = "hold pausewand \"Third person\" view=3.8,0.4,-0.2 ";
    const auto behind = red4Lines(cameraLine + outside + "$b = player.Part(Body); $b.swap($camera, $b) / A.Pose(1) / A.Back($camera)\n"
                                  "choice pausewand Distance +view 1,0.7,2\ninmenu +view under=1 A.Empty(1)\ninmenu A.Menu(1)\n");
    CHECK((behind && behind->view && behind->view->label == "Third person" && behind->view->view == std::array{3.8f, 0.4f, -0.2f} &&
          behind->view->call == "$b = player.Part(Body); $b.swap($camera, $b)" && behind->view->again == "A.Pose(1)" && behind->view->off == "A.Back($camera)"));
    CHECK((behind && behind->holds.empty() && behind->viewFactors && behind->viewFactors->options == std::vector{1.0f, 0.7f, 2.0f}));
    CHECK(behind && behind->inMenus.size() == 2 && behind->inMenus[0].viewOnly && !behind->inMenus[1].viewOnly &&
          behind->inMenus[0].holds(0) && !behind->inMenus[0].holds(1) && behind->inMenus[1].holds(1));
    const std::string viewCalls = "A.Out(1) / A.Pose(1) / A.Back(1)\n";
    CHECK(red4Lines(cameraLine + outside + viewCalls) && !red4Lines(outside + viewCalls) && error.contains("freecamera"));
    for (const std::string& wrong : {outside + "A.Out(1) / A.Back(1)\n", outside + "A.Out($b) / A.Pose(1) / A.Back(1)\n", outside + viewCalls + outside + viewCalls,
                                     "hold pausewand T view=3.8,0.4 " + viewCalls, "hold pausewand T view=0,0.4,-0.2 " + viewCalls, "hold pausewand T " + viewCalls,
                                     "hold T view=3.8,0.4,-0.2 " + viewCalls, "hold pausewand T view=3,0,0 every=100 " + viewCalls,
                                     std::string("choice pausewand D +view 1,2\n"), outside + viewCalls + "choice pausewand D 1,2\n",
                                     std::string("inmenu +view A.Empty(1)\n"), std::string("inmenu from=1 under=2 A.Empty(1)\n")})
        CHECK(!red4Lines(cameraLine + wrong));
    for (const char* wrong : {"inmenu from=x A.Scene(1)\n", "inmenu from=3\n", "inmenu from=inf A.Scene(1)\n", "inmenu\n"})
        CHECK(!red4Lines(wrong) && error.find("inmenu") != std::string::npos);
    CHECK(!red4Lines("inmenu Give(1,,2)\n") && error.find("empty argument") != std::string::npos);
    // A describe line's text quoted whole: read without its quotes, as the Unreal kit reads it.
    const auto quoted = red4Lines("describe \"Reset perks\" \"Every perk point comes back.\"\n");
    CHECK(quoted && quoted->descriptions.at("Reset perks") == "Every perk point comes back.");
    const auto inner = red4Lines("describe Gold Say \"hello\" twice\n");
    CHECK(inner && inner->descriptions.at("Gold") == "Say \"hello\" twice");
    CHECK(!red4Lines("describe Gold \"\"\n") && error.find("describe") != std::string::npos); // quoted, but empty
    // A new argument: one class's name after it, refused when read otherwise.
    CHECK(red4Lines("button Open $s = T.Find(game, 1); $s.QueueEvent(new OpenStash)\n"));
    CHECK(!red4Lines("button Open $s = T.Find(game, 1); $s.QueueEvent(new Open Stash)\n") && error.find("new takes") != std::string::npos);
    CHECK(!red4Lines("title Give(1,,2)\n") && error.find("empty argument") != std::string::npos); // checked as calls
    CHECK(!xm::red4::parseManifest("game G\nexe G.exe\nengine redengine4\n", error) && error.find("addresses") != std::string::npos);
    // The menu's own page's patches: what the game does before any save.
    const std::string redHead = "game G\nexe G.exe\nengine redengine4\naddresses g.json\nbase Wait +code 40 53 48 83\nbase Data 48 8B 05 ?? ?? ?? ??\n";
    const auto patched = xm::red4::parseManifest(redHead + "patch pausewand \"Skip the logos\" Wait+2 B0 01\n", error);
    CHECK(patched && patched->startPatches.patches.size() == 1 && patched->startPatches.patches[0].pausewand && patched->startPatches.patches[0].place.offset == 2 && patched->startPatches.bases.size() == 2);
    CHECK(!xm::red4::parseManifest(redHead + "patch pausewand Skip Missing 90\n", error) && error.contains("no base line named Missing"));
    CHECK(!xm::red4::parseManifest(redHead + "patch pausewand Skip Data 90\n", error) && error.contains("is no code"));
    for (const char* wrong : {"patch Skip Wait 90\n", "patch world Skip Wait 90\n", "patch pausewand Skip +menuopen Wait 90\n", "patch pausewand Skip Wait 9\n"})
        CHECK(!xm::red4::parseManifest(redHead + wrong, error) && error.contains("patch pausewand <label>"));
    CHECK(!red4Lines("button Broken player.Heal\n") && error.find("line 5") != std::string::npos);
    CHECK(!red4Lines("gold Give(1,,2)\n") && error.find("empty argument") != std::string::npos);
    CHECK(!red4Lines("button X a.b.C()\n"));
    const auto switches = red4Lines("switch Invincible G.Add(playerid, 0, Pausewand) / G.Remove(playerid, 0, Pausewand)\n"
                                    "switch world Night T.On(); T.Hold() / T.Off()\n");
    CHECK(switches && switches->toggles.size() == 1 && switches->toggles[0].call == "G.Add(playerid, 0, Pausewand)" &&
          switches->toggles[0].off == "G.Remove(playerid, 0, Pausewand)" && switches->worldToggles.size() == 1);
    CHECK(!red4Lines("switch Half G.Add(1)\n") && error.find("<on calls> / <off calls>") != std::string::npos);
    CHECK(!red4Lines("switch Broken G.Add(1) / G.Remove\n"));
    // Choice lines: factors with {factor} or {bonus}, amounts (+, the first 0) with {amount}; the option's calls filled.
    const auto choices = red4Lines("choice Run 1,1.5,2 ?S.Remove(playerid, $m); $m = S.Make(Speed, Multiplier, {factor}); S.Add(playerid, $m) "
                                   "/ ?S.Remove(playerid, $m)\n"
                                   "choice world Damage 1,3 $m = S.Make(Bonus, Additive, {bonus}) / ?S.Remove(playerid, $m)\n"
                                   "choice Capacity +0,50,500 $m = S.Make(Humanity, Additive, {amount}) / ?S.Remove(playerid, $m)\n");
    CHECK(choices && choices->choices.size() == 2 && choices->worldChoices.size() == 1 &&
          choices->choices[0].options == std::vector<float>({1, 1.5f, 2}) && !choices->choices[0].amounts &&
          choices->choices[1].options == std::vector<float>({0, 50, 500}) && choices->choices[1].amounts);
    CHECK(choices && xm::red4::choiceCalls(choices->choices[0], 1.5f).contains("S.Make(Speed, Multiplier, 1.5)") &&
          xm::red4::choiceCalls(choices->worldChoices[0], 3).contains("S.Make(Bonus, Additive, 2)") &&
          xm::red4::choiceCalls(choices->choices[1], 50).contains("S.Make(Humanity, Additive, 50)"));
    CHECK(choices && xm::red4::choiceName(choices->choices[0], 1.5f) == "×1.5" && xm::red4::choiceName(choices->choices[1], 50) == "+50");
    for (const char* bad : {"choice A 1,2 S.Set({factor})\n",                // no off calls
                            "choice A 2,3 S.Set({factor}) / S.Off()\n",      // the first factor not 1
                            "choice A +5,10 S.Set({amount}) / S.Off()\n",    // the first amount not 0
                            "choice A 1,2 S.Set(2) / S.Off()\n",             // the factor used nowhere
                            "choice A 1,2 S.Set({amount}) / S.Off()\n",      // an amount's placeholder with factors
                            "choice A +0,5 S.Set({factor}) / S.Off()\n",     // a factor's with amounts
                            "choice A 1,2 S.Set({factor} / S.Off()\n",       // a call broken
                            "choice A 1,2,2 S.Set({factor}) / S.Off()\n",   // twice the same
                            "choice A 1,0.5 S.Set({bonus}) / S.Off()\n",    // a bonus below 0 (×0.5 less 1)
                            "choice A +0,5 S.Set({inverse}) / S.Off()\n",   // an inverse with amounts
                            "choice A 1,2 S.Set({inverse}, {amount}) / S.Off()\n", // both kinds
                            "choice A 1,0,2 S.Set({inverse}) / S.Off()\n",  // a factor of 0: no inverse
                            "choice A every=100 1,2 S.Set({factor}) / S.Off()\n",       // every= without +hold
                            "choice A +hold every=20 1,2 S.Set({factor}) / S.Off()\n",  // shorter than 50 ms
                            "choice A +hold every=x 1,2 S.Set({factor}) / S.Off()\n",   // not a number
                            "choice A +held 1,2 S.Set({factor}) / S.Off()\n",           // an unknown flag
                            "choice A +hold 1,2 S.Set({factor})\n"})                    // no off calls
        CHECK(!red4Lines(bad) && error.find("choice") != std::string::npos);
    // near=: a hold's calls for each thing around the character, named as a mark line's, $each the thing.
    const auto around = red4Lines("hold \"Auto loot\" near=4.5 every=300 TSQ_ALL gameBag,gameDrop if IsFull unless IsQuest() $t = S.Of($each); S.Take($t, player) if $each.IsDead() == 0\n"
                                  "hold world Open near=2 TSQ_ALL $each.Open()\nhold Plain S.On(player)\n");
    CHECK(around && around->holds.size() == 2 && around->worldHolds.size() == 1);
    if (around && around->holds.size() == 2 && around->worldHolds.size() == 1) {
        const auto& loot = around->holds[0];
        CHECK(near(loot.within, 4.5f) && loot.every == 300 && loot.things.query == "TSQ_ALL" && loot.things.only == "IsFull" && loot.things.unless == "IsQuest" &&
              loot.things.classes == std::vector<std::string>({"gameBag", "gameDrop"}) && loot.call.starts_with("$t = S.Of($each)") && loot.off.empty());
        CHECK(around->worldHolds[0].call == "$each.Open()" && around->worldHolds[0].things.classes.empty() && around->holds[1].within == 0);
    }
    // Its calls on continuation lines all kept; with each=, $each the same thing for every word, the rest kept apart.
    const auto more = red4Lines("hold A near=4 TSQ_ALL\n  $a = S.Of($each)\n  S.Take($a, player)\n"
                                "hold B near=4 each=Left,Right TSQ_ALL $t = S.Of($each, {each}); S.Take($t)\n");
    CHECK(more && more->holds.size() == 2 && xm::red4::calls(more->holds[0].call).size() == 2 &&
          more->holds[1].call == "$t = S.Of($each, Left); S.Take($t); $t_2 = S.Of($each, Right); S.Take($t_2)");
    for (const char* bad : {"hold A near=0 TSQ_ALL S.Take($each)\n", "hold A near=x TSQ_ALL S.Take($each)\n", "hold A near=4 S.Take($each)\n",
                            "hold A near=4 TSQ_ALL gameBag\n", "hold A near=4 TSQ_ALL S.Take($other)\n", "hold A S.Take($each)\n",
                            "hold A near=4 TSQ_ALL S.Take($each) / S.Off()\n", "hold A near=4 TSQ_ALL if S.Take($each)\n", "button A near=4 TSQ_ALL S.Take($each)\n"})
        CHECK(!red4Lines(bad) && !error.empty());
    // {inverse}: 1 / the factor (a time where smaller is faster), printed as the float reads back.
    const auto inverse = red4Lines("choice Reload 1,2,3 $m = S.Make(ReloadTime, Multiplier, {inverse}) / ?S.Remove(playerid, $m)\n");
    CHECK(inverse && !inverse->choices[0].held && xm::red4::choiceCalls(inverse->choices[0], 2) == "$m = S.Make(ReloadTime, Multiplier, 0.5)" &&
          xm::red4::choiceCalls(inverse->choices[0], 3) == "$m = S.Make(ReloadTime, Multiplier, 0.33333334)");
    // {inverse100}: 100 / the factor: a discount of 15 % and these, times 0.5, takes 57.5 %: half of the price left.
    const auto prices = red4Lines("choice Prices 1,0.5 $m = S.Make(Discount, Additive, {inverse100}) / ?S.Remove(playerid, $m)\n");
    CHECK(prices && xm::red4::choiceCalls(prices->choices[0], 0.5f) == "$m = S.Make(Discount, Additive, 200)");
    CHECK(!red4Lines("choice A +0,5 S.Set({inverse100}) / S.Off()\n"));
    // items=: a group of the Add items page, {key} each of its records.
    const std::string items = "give S.Give(player, {key}, {count})\ngroup Wear_Hat Clothing\n";
    const auto outfits = red4Lines(items + "button Outfits items=Clothing ?S.Store({key})\n");
    CHECK(outfits && outfits->calls[0].items == "Clothing" && outfits->calls[0].call == "?S.Store({key})");
    for (const char* bad : {"button Outfits items=Hats ?S.Store({key})\n", "button Outfits items=Clothing ?S.Store(1)\n", "button Outfits ?S.Store({key})\n"})
        CHECK(!red4Lines(items + bad) && error.contains("items="));
    CHECK(!red4Lines(items + "position P.Get()\nteleport P.Set({x}, {y}, {z})\nbutton Outfits +place items=Clothing S.Place({key})\n") && error.contains("+place"));
    // A held choice (+hold, maybe every=): its on calls run as a hold's while past its first option, the option filled in;
    // the kept modifier taken off the kept weapon before the weapon in hand is read again (never stacked on the old one).
    const auto held = red4Lines("choice \"Fire rate\" +hold every=100 1,2,4 ?S.Remove($id, $m); $w = T.Get(player); $id = $w.Id(); "
                                "$m = S.Make(CycleTime, Multiplier, {inverse}); S.Add($id, $m) / ?S.Remove($id, $m)\n"
                                "choice world Slow +hold 1,2 S.Set({factor}) / S.Off()\n");
    CHECK(held && held->choices.size() == 1 && held->choices[0].held && held->choices[0].every == 100 &&
          held->choices[0].options == std::vector<float>({1, 2, 4}) && held->choices[0].label == "Fire rate" &&
          xm::red4::choiceCalls(held->choices[0], 4).contains("S.Make(CycleTime, Multiplier, 0.25)") &&
          held->choices[0].off == "?S.Remove($id, $m)");
    CHECK(held && held->worldChoices.size() == 1 && held->worldChoices[0].held && held->worldChoices[0].every == 0);
    CHECK(xm::nameMatches("Hero_*_A**,Hero_*_C", "Hero_Sword_AAB_Ex") && xm::nameMatches("Hero_*_A**,Hero_*_C", "Hero_Axe_C"));
    CHECK(!xm::nameMatches("Hero_*_A**,Hero_*_C", "Hero_Finish_M_04_A") && !xm::nameMatches("Hero_*_C", "Hero_Axe_Climb") &&
          xm::nameMatches("One", "One") && !xm::nameMatches("One", "One2"));
    // each=: the calls for each word, what they keep apart.
    const auto hands = red4Lines("hold Aim every=100 each=Right,Left $w = T.Get(player, S.{each}); $m ?= F(1); S.Add($w, $m) / ?S.Remove($w, $m)\n"
                                 "choice Rate +hold each=Right,Left 1,2 $w = T.Get(S.{each}); $w.Set({factor}) / $w.Off()\n");
    CHECK(hands && hands->holds.size() == 1 && hands->holds[0].every == 100 &&
          hands->holds[0].call == "$w = T.Get(player, S.Right); $m ?= F(1); S.Add($w, $m); $w_2 = T.Get(player, S.Left); $m_2 ?= F(1); S.Add($w_2, $m_2)" &&
          hands->holds[0].off == "?S.Remove($w, $m); ?S.Remove($w_2, $m_2)");
    CHECK(hands && hands->choices.size() == 1 && xm::red4::choiceCalls(hands->choices[0], 2).ends_with("$w_2 = T.Get(S.Left); $w_2.Set(2)") &&
          hands->choices[0].off == "$w.Off(); $w_2.Off()");
    for (const char* wrong : {"hold A each=R,L T.Get(player)\n", "hold A T.Get(S.{each})\n", "hold A each=R,,L T.Get(S.{each})\n",
                              "choice A each=R,L 1,2 T.Set(S.{each}, {factor}) / T.Off()\n", "button A each=R,L T.Get(S.{each})\n"})
        CHECK(!red4Lines(wrong) && error.find("each") != std::string::npos);
    const auto holds = red4Lines("hold \"Infinite health\" P.Max(playerid, Health, player)\nhold world Day T.Set(12, 0, 0, P)\n");
    CHECK(holds && holds->holds.size() == 1 && holds->holds[0].call == "P.Max(playerid, Health, player)" && holds->worldHolds.size() == 1);

    const auto call = xm::red4::parseCall(" gameTransactionSystem.GiveItemByTDBID( player , Items.money, 1000 ) ", error);
    CHECK(call && call->receiver == "gameTransactionSystem" && call->function == "GiveItemByTDBID" &&
          call->arguments == std::vector<std::string>({"player", "Items.money", "1000"}));
    const auto global = xm::red4::parseCall("Say(\"a, b\", \"\")", error);
    CHECK(global && global->receiver.empty() && global->arguments == std::vector<std::string>({"a, b", ""}));
    CHECK(xm::red4::parseCall("GetPlayer()", error)->arguments.empty());
    CHECK(!xm::red4::parseCall("Say(\"open)", error) && error.find("quote") != std::string::npos);
    CHECK(!xm::red4::parseCall("Say(\"a\" b)", error));
    CHECK(!xm::red4::parseCall("Give(player, Items.\"money\", 5)", error) && !xm::red4::parseCall("Say(\"a\"\"b\", 2)", error));
    CHECK(xm::red4::calls("A(\"x; y\"); B()\n  C()") == std::vector<std::string>({"A(\"x; y\")", "B()", "C()"}));
    CHECK(xm::syntax::fill("G({count})", {{"count", "5"}}) == "G(5)");
    const auto guarded = xm::red4::parseGuarded("T.Give(player, Ammo.X, 999) if T.Count(player, Ammo.X) < 999", error);
    CHECK(guarded && guarded->call.function == "Give" && guarded->condition && guarded->condition->getter.function == "Count" &&
          guarded->condition->op == "<" && guarded->condition->value == 999 && guarded->condition->holds(998) &&
          !guarded->condition->holds(999));
    CHECK(xm::red4::parseGuarded("Say(\"a if b\")", error) && !xm::red4::parseGuarded("Say(\"a if b\")", error)->condition);
    CHECK(!xm::red4::parseGuarded("T.Give(1) if T.Count() ~ 3", error) && error.find("condition") != std::string::npos);
    CHECK(!xm::red4::parseGuarded("T.Give(1) if T.Count() < 3 more", error));
    CHECK(!red4Lines("hold Bad T.Give(1) if T.Count < 3\n"));
    const auto kept = xm::red4::parseGuarded(" $w = T.GetItemInSlot(player, Slots.Right) ", error);
    CHECK(kept && kept->name == "$w" && kept->call.function == "GetItemInSlot");
    const auto onKept = xm::red4::parseGuarded("$w.StartReload(0) if T.Has($w) == 1", error);
    CHECK(onKept && onKept->name.empty() && onKept->call.receiver == "$w" && onKept->condition);
    CHECK(!xm::red4::parseGuarded("$ = T.F()", error) && !xm::red4::parseGuarded("$w == T.F()", error));
    const auto fast = red4Lines("hold \"Infinite ammo\" every=100 $w = T.Get(player); $w.Reload(0)\n");
    CHECK(fast && fast->holds[0].every == 100 && fast->holds[0].off.empty());
    const auto undone = red4Lines("hold Ammo T.Apply(playerid) / T.Remove(playerid)\n");
    CHECK(undone && undone->holds[0].call == "T.Apply(playerid)" && undone->holds[0].off == "T.Remove(playerid)");
    const auto shown = red4Lines("show Level $s = C.Get(PlayerDevelopmentSystem); $s.GetProficiencyLevel(player, Level)\n"
                                 "speed T.SetTimeDilation(Pausewand, {speed}, 0, none, none, none)\n");
    CHECK(shown && shown->shows.size() == 1 && shown->shows[0].label == "Level" && !shown->speed.empty());
    const auto places = red4Lines("position player.GetWorldPosition()\nteleport T.Teleport(player, {x} {y} {z} 1, 0 0 0)\n");
    CHECK(places && places->position == "player.GetWorldPosition()" && !places->teleport.empty());
    CHECK(!red4Lines("position player.GetWorldPosition()\n") && error.find("together") != std::string::npos);
    const auto view = red4Lines("fov $c = player.GetFPPCameraComponent(); $c.GetFOV()\n"
                                "setfov $c = player.GetFPPCameraComponent(); $c.SetFOV({degrees})\n");
    CHECK(view && view->fov == "$c = player.GetFPPCameraComponent(); $c.GetFOV()" && !view->setFov.empty());
    CHECK(!red4Lines("setfov player.SetFOV({degrees})\n") && error.find("fov and setfov together") != std::string::npos);
    CHECK(!red4Lines("fov $c.GetFOV()\nsetfov player.SetFOV({degrees})\n")); // $c never kept
    const auto catalog = red4Lines("give gameTransactionSystem.GiveItemByTDBID(player, {key}, {count})\n"
                                   "group Wea_AssaultRifle Weapons\ngroup Con_Sample Food and drinks\n");
    CHECK(catalog && !catalog->give.empty() && catalog->groups.at("Con_Sample") == "Food and drinks");
    CHECK(!red4Lines("group Wea_AssaultRifle\n") && error.find("group <item type | record, Items.x> <group>") != std::string::npos);
    CHECK(!red4Lines("remove S.RemoveItem(player, {item}, {count})\n") && error.find("give and group") != std::string::npos);
    CHECK(!red4Lines("give S.Give(player, {key}, {count})\n")); // no group line: no Add items page
    const auto camera = red4Lines("freecamera $camera = player.GetFPPCameraComponent()\n");
    CHECK(camera && camera->freeCamera == "$camera = player.GetFPPCameraComponent()");
    CHECK(!red4Lines("freecamera $cam = player.GetFPPCameraComponent()\n") && error.find("$camera") != std::string::npos);
    CHECK(!red4Lines("fly T.Teleport(player, {x} {y} {z} 1, 0 0 0)\n") &&
          error.find("fly needs the position and facing lines") != std::string::npos);
    const std::string flyPlaces = "position player.GetWorldPosition()\nteleport T.Teleport(player, {x} {y} {z} 1, 0 0 0)\n"
                                  "facing player.GetWorldForward()\n";
    const auto flying = red4Lines(flyPlaces + "fly $q = player.GetWorldOrientation(); T.Teleport(player, {x} {y} {z} 1, $q)\n"
                                              "summoner character S.RequestUnitSpawn({key}, {x} {y} {z})\n");
    CHECK(flying && flying->facing == "player.GetWorldForward()" && flying->fly.starts_with("$q = ") &&
          flying->summonCharacter == "S.RequestUnitSpawn({key}, {x} {y} {z})");
    CHECK(!red4Lines("position player.GetWorldPosition()\nteleport T.Teleport(player, {x} {y} {z} 1, 0 0 0)\n"
                     "summoner character S.RequestUnitSpawn({key}, {x} {y} {z})\n") &&
          error.find("summoner character needs the position and facing lines") != std::string::npos);
    CHECK(!red4Lines("summonrow Companions Flathead C.Spawn()\n") && !red4Lines("summoncharacter S.Spawn({key})\n")); // the older kinds: gone
    const auto rows = red4Lines("summon Companions Flathead C.SpawnSubcharacter(Character.helperbot_new, 3, 0 1 0)\n"
                                "summon \"Police AV\" \"MaxTac AV\" S.RequestAVSpawn(Vehicle.max_tac_av, 20 40, false)\n");
    CHECK(rows && rows->summonRows.size() == 2 && rows->summonRows[0].group == "Companions" &&
          rows->summonRows[1].label == "MaxTac AV" && rows->summonRows[1].group == "Police AV");
    CHECK(!red4Lines("summon Companions\n") && error.find("summon <group> <label> <calls>") != std::string::npos);
    const auto marks = red4Lines("mark Enemies icon=swords +hostile TSQ_EnemyNPC\n"
                                 "mark \"Loot containers\" icon=chest +treasure TSQ_ALL gameLootContainerBase,gameItemDropObject\n");
    const std::vector<std::string> lootClasses{"gameLootContainerBase", "gameItemDropObject"};
    CHECK(marks && marks->marks.size() == 2 && marks->marks[0].hostile && marks->marks[0].query == "TSQ_EnemyNPC" &&
          marks->marks[0].classes.empty() && marks->marks[1].label == "Loot containers" && marks->marks[1].treasure &&
          marks->marks[1].classes == lootClasses);
    const std::string aMap = "worldmap City from=-8,-8 size=16 detail=2 levels=1 tile=32\nmap pins a.poi journal=b.journal\n";
    const auto left = red4Lines("mark Places icon=flame pins\n" + aMap + "map pin Races types=Racing icon=leaf +done\n");
    CHECK(left && left->marks[0].pins && left->marks[0].query.empty() && !marks->marks[0].pins);
    CHECK(!red4Lines("mark Places icon=flame pins\n"));                                                    // no map pins
    CHECK(!red4Lines("mark Places icon=flame pins\n" + aMap + "map pin Shop types=Shop icon=scales\n"));    // none that ends
    // What a line's points are to the player: one of the three flags, in every kit.
    const auto sides = red4Lines("mark Guests icon=pin +neutral TSQ_NPC\nmark Mates icon=spirit +friend TSQ_NPC if IsMate\n");
    CHECK(sides && sides->marks[0].neutral && !sides->marks[0].hostile && !sides->marks[0].ally && sides->marks[1].ally && !sides->marks[1].neutral);
    CHECK(!red4Lines("mark Guests icon=pin +neutral +hostile TSQ_NPC\n") && !red4Lines("mark Guests icon=pin +neutral +friend TSQ_NPC\n"));
    CHECK(!red4Lines("mark Enemies TSQ_EnemyNPC\n"));                              // no icon
    CHECK(!red4Lines("mark Enemies icon=swords player.GetHostiles()\n"));          // not a TSQ_ query
    CHECK(!red4Lines("mark Enemies icon=swords TSQ_ALL gameNPC, gameDevice\n"));   // a space in the classes
    CHECK(!red4Lines("mark Enemies icon=swords +glowing TSQ_ALL\n"));              // an unknown flag
    const auto unless = red4Lines("mark Chests icon=chest TSQ_ALL gameLootContainerBase unless IsEmpty\n"
                                  "mark Alive icon=swords TSQ_EnemyNPC unless IsDead()\n"); // "()" or not, as in REDengine 3
    CHECK(unless && unless->marks[0].unless == "IsEmpty" && unless->marks[0].classes.size() == 1 &&
          unless->marks[1].unless == "IsDead" && unless->marks[1].classes.empty());
    CHECK(!red4Lines("mark Chests icon=chest TSQ_ALL gameLootContainerBase unless Is.Empty\n")); // not a getter's name
    CHECK(!red4Lines("mark Chests icon=chest TSQ_ALL unless\n"));
    const auto both = red4Lines("mark Chiefs icon=sword TSQ_EnemyNPC if IsChief unless IsDead()\n");
    CHECK(both && both->marks[0].only == "IsChief" && both->marks[0].unless == "IsDead" && both->marks[0].classes.empty());
    CHECK(!red4Lines("mark Chiefs icon=sword TSQ_EnemyNPC if\n") && !red4Lines("mark Chiefs icon=sword TSQ_EnemyNPC unless IsDead if IsChief\n"));
    const auto summoning = red4Lines("summoner $q = player.GetQuickSlotsManager(); $q.SummonVehicle(true, {type}, {key}, false)\n");
    CHECK(summoning && summoning->summon.ends_with("SummonVehicle(true, {type}, {key}, false)"));
    const auto mixed = red4Lines("switch B S.On(player) / S.Off(player)\nhold A S.Fill(player)\n"); // shown B, then A
    CHECK(mixed && mixed->toggles[0].order < mixed->holds[0].order);
    const auto ignored = xm::red4::parseGuarded("?S.RemoveModifier(playerid, $m)", error);
    CHECK(ignored && ignored->ignoreFalse && !ignored->once && ignored->call.function == "RemoveModifier");
    CHECK(!red4Lines("button Typo $m = S.Make(); S.Use($mod)\n") && error.find("$mod is not kept") != std::string::npos);
    CHECK(red4Lines("switch Kept $m = S.Make(); S.Add($m) / ?S.Remove($m)\n").has_value());
    CHECK(!red4Lines("switch Unkept S.Add(1) / ?S.Remove($m)\n"));
    CHECK(red4Lines("switch Again ?S.Remove($m); $m = S.Make(); S.Add($m) / ?S.Remove($m)\n").has_value());
    CHECK(!red4Lines("button Order ?S.Remove($m); $m = S.Make()\n"));
    const auto once = xm::red4::parseGuarded("$t ?= T.GetGameTime()", error);
    CHECK(once && once->once && once->name == "$t" && !once->ignoreFalse);
    CHECK(!red4Lines("hold Fast every=10 T.F()\n") && !red4Lines("button Fast every=100 T.F()\n"));

    CHECK(xm::red4::tweakDbId("Items.money") == 0x0BF5E188ECull); // seen in the game 2026-12-07: EC88E1F50B000000
    CHECK(xm::red4::nameHash("") == 0xCBF29CE484222325ull && xm::red4::nameHash("a") == 0xAF63DC4C8601EC8Cull);
}

static int g_beforeCalls = 0;
static volatile float g_clobber = 0; // written from the floating registers, so that `before` does use them
static void beforeCall()
{
    ++g_beforeCalls;
    float a = 3.5f, b = g_clobber;
    for (int i = 0; i < 4; ++i)
        a = a * 1.5f + b; // xmm registers in use: the stub must put the arguments back
    g_clobber = a;
}

// Two small functions written into executable memory to detour: at `code`, long long plusOne(long long x) (mov rax, rcx;
// add rax, 1; ret: 7 bytes before the ret, enough to move); 64 bytes on, float plusTwice(float x, float y) (addss xmm0,
// xmm1 twice; ret).
static void writeTestFunctions(std::uint8_t* code)
{
    const std::uint8_t plusOne[] = {0x48, 0x89, 0xC8, 0x48, 0x83, 0xC0, 0x01, 0xC3};
    const std::uint8_t plusTwice[] = {0xF3, 0x0F, 0x58, 0xC1, 0xF3, 0x0F, 0x58, 0xC1, 0xC3};
    std::memcpy(code, plusOne, sizeof(plusOne));
    std::memcpy(code + 64, plusTwice, sizeof(plusTwice));
}

// core/detour's callBefore on small functions written in memory: `before` runs first, the arguments are kept.
static void detourCallBefore()
{
    constexpr std::size_t kPage = 4096;
    std::uint8_t* code = xm::detour::allocateNear(reinterpret_cast<std::uintptr_t>(&beforeCall), kPage); // executable
    CHECK(code != nullptr);
    if (!code)
        return;
    writeTestFunctions(code);
    const auto integer = reinterpret_cast<long long (*)(long long)>(code);
    const auto floating = reinterpret_cast<float (*)(float, float)>(code + 64);
    CHECK(integer(41) == 42 && floating(1.0f, 2.0f) == 5.0f && g_beforeCalls == 0);
    CHECK(xm::detour::callBefore(reinterpret_cast<std::uintptr_t>(code), beforeCall).empty());
    CHECK(xm::detour::callBefore(reinterpret_cast<std::uintptr_t>(code + 64), beforeCall).empty());
    CHECK(integer(41) == 42 && g_beforeCalls == 1);
    CHECK(floating(1.0f, 2.0f) == 5.0f && g_beforeCalls == 2);
    CHECK(code[0] == 0xE9); // the start is now a jump
    // Memory Windows lets nobody write (reserved only): refused, neither a crash nor a matter of timing.
    void* const reserved = VirtualAlloc(nullptr, kPage, MEM_RESERVE, PAGE_NOACCESS);
    const std::uint8_t ret = 0xC3;
    CHECK(reserved && xm::detour::writePatch(reinterpret_cast<std::uintptr_t>(reserved), &ret, sizeof(ret)) == xm::detour::Patched::Refused);
    VirtualFree(reserved, 0, MEM_RELEASE);
}

// A word read behind a pointer, in its page and past it: where the memory ends, nothing, and no fault (none is caught here).
static void checkWordBehind()
{
    constexpr std::size_t kPage = 0x1000;
    auto* const two = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 3 * kPage, MEM_RESERVE, PAGE_NOACCESS));
    CHECK(two && VirtualAlloc(two, 2 * kPage, MEM_COMMIT, PAGE_READWRITE));
    const auto base = reinterpret_cast<std::uintptr_t>(two);
    const auto put = [&](std::size_t at, std::uintptr_t value) { std::memcpy(two + at, &value, sizeof(value)); };
    put(0x18, 0x1234), put(kPage - 8, 0x5678), put(kPage, 0x9ABC), put(2 * kPage - 8, 0xDEF0);
    CHECK(xm::own_memory::wordBehind(base + 8, 0x10) == 0x1234);
    CHECK(xm::own_memory::wordBehind(base + kPage - 0x10, 8) == 0x5678); // the page's last word
    CHECK(xm::own_memory::wordBehind(base + kPage - 0x10, 0x10) == 0x9ABC); // the next page's first
    CHECK(xm::own_memory::wordBehind(base + 2 * kPage - 0x10, 8) == 0xDEF0);
    CHECK(xm::own_memory::wordBehind(base + 2 * kPage - 0x10, 0x10) == 0); // no memory there
    VirtualFree(two, 0, MEM_RELEASE);
}

static bool g_answer = false;
static bool answerCall()
{
    beforeCall(); // the floating registers used
    return g_answer;
}

// core/detour: answerFor runs the function as it was, or returns 1 in its place.
static void detourAnswers()
{
    constexpr std::size_t kPage = 4096;
    std::uint8_t* code = xm::detour::allocateNear(reinterpret_cast<std::uintptr_t>(&answerCall), kPage); // executable
    CHECK(code != nullptr);
    if (!code)
        return;
    writeTestFunctions(code);
    const auto integer = reinterpret_cast<long long (*)(long long)>(code);
    const auto floating = reinterpret_cast<float (*)(float, float)>(code + 64);
    CHECK(xm::detour::answerFor(reinterpret_cast<std::uintptr_t>(code), answerCall).empty());
    CHECK(xm::detour::answerFor(reinterpret_cast<std::uintptr_t>(code + 64), answerCall).empty());
    g_answer = false;
    CHECK(integer(41) == 42 && floating(1.0f, 2.0f) == 5.0f);
    g_answer = true;
    CHECK(integer(41) == 1 && reinterpret_cast<bool (*)()>(code + 64)());
}

static void* g_afterFirst = nullptr;
static int g_afterCalls = 0;
static void afterCall(void* first)
{
    g_afterFirst = first;
    ++g_afterCalls;
}

// `function` called, a fault in it caught here (no C++ object: __try allows none).
static bool faultCaught(long long (*function)(long long))
{
    __try {
        function(0);
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// core/detour: callAfter runs after the function, with its first argument; what the function returns is kept.
static void detourCallAfter()
{
    constexpr std::size_t kPage = 4096;
    std::uint8_t* code = xm::detour::allocateNear(reinterpret_cast<std::uintptr_t>(&afterCall), kPage); // executable
    CHECK(code != nullptr);
    if (!code)
        return;
    writeTestFunctions(code);
    const auto integer = reinterpret_cast<long long (*)(long long)>(code);
    const auto floating = reinterpret_cast<float (*)(float, float)>(code + 64);
    CHECK(xm::detour::callAfter(reinterpret_cast<std::uintptr_t>(code), afterCall).empty());
    CHECK(xm::detour::callAfter(reinterpret_cast<std::uintptr_t>(code + 64), afterCall).empty());
    CHECK(integer(41) == 42 && g_afterCalls == 1 && g_afterFirst == reinterpret_cast<void*>(41));
    CHECK(floating(1.0f, 2.0f) == 5.0f && g_afterCalls == 2);
    // __m128i loaded(const void* p): movdqu xmm0, [rcx]; nop; ret (all of xmm0 given back)
    const std::uint8_t loaded[] = {0xF3, 0x0F, 0x6F, 0x01, 0x90, 0xC3};
    std::memcpy(code + 128, loaded, sizeof(loaded));
    CHECK(xm::detour::callAfter(reinterpret_cast<std::uintptr_t>(code + 128), afterCall).empty());
    alignas(16) const std::uint32_t lanes[4] = {1, 2, 3, 4};
    const __m128i vector = reinterpret_cast<__m128i (*)(const void*)>(code + 128)(lanes);
    std::uint32_t back[4] = {};
    std::memcpy(back, &vector, sizeof(back));
    CHECK(std::memcmp(back, lanes, sizeof(back)) == 0 && g_afterCalls == 3);
    // A fault in the function caught by its caller: the unwinder crosses the stub's frame.
    // long long faults(long long x): mov rax, rcx; add rax, 1; ud2
    const std::uint8_t faulting[] = {0x48, 0x89, 0xC8, 0x48, 0x83, 0xC0, 0x01, 0x0F, 0x0B};
    std::memcpy(code + 192, faulting, sizeof(faulting));
    CHECK(xm::detour::callAfter(reinterpret_cast<std::uintptr_t>(code + 192), afterCall).empty());
    CHECK(faultCaught(reinterpret_cast<long long (*)(long long)>(code + 192)) && g_afterCalls == 3);
}

static std::atomic<void*> g_replaced{nullptr};
static long long replacing(long long x)
{
    return 10 * reinterpret_cast<long long (*)(long long)>(g_replaced.load())(x + 1);
}

// core/detour: replaceWith runs ours in the function's place, which reaches the function as it was.
static void detourReplaceWith()
{
    constexpr std::size_t kPage = 4096;
    std::uint8_t* code = xm::detour::allocateNear(reinterpret_cast<std::uintptr_t>(&replacing), kPage); // executable
    CHECK(code != nullptr);
    if (!code)
        return;
    writeTestFunctions(code);
    CHECK(xm::detour::replaceWith(reinterpret_cast<std::uintptr_t>(code), reinterpret_cast<const void*>(&replacing), g_replaced).empty());
    CHECK(reinterpret_cast<long long (*)(long long)>(code)(4) == 60); // 10 * ((4 + 1) + 1)
    std::atomic<void*> none{code};
    CHECK(!xm::detour::replaceWith(0x10, reinterpret_cast<const void*>(&replacing), none).empty());
}

// memory/archives: a name's hash, then an index, a container, a compressed file and a texture file built by hand.
static void memoryArchives()
{
    namespace archives = xm::memory::archives;
    CHECK(archives::pathHash("/menu/hi/00_pics.tpfbhd") == 0x4AF24A8FB9B3A4B7ull); // as the game's index holds it
    CHECK(archives::pathHash("MENU\\HI\\00_pics.tpfbhd") == archives::pathHash("/menu/hi/00_pics.tpfbhd"));

    std::vector<std::uint8_t> bytes;
    const auto put = [&](std::size_t at, auto value) {
        if (bytes.size() < at + sizeof(value))
            bytes.resize(at + sizeof(value));
        std::memcpy(bytes.data() + at, &value, sizeof(value));
    };
    // BHD5: one bucket of one file, its AES at 0x60 (a key, one range and one unused).
    bytes.assign(0x90, 0);
    std::memcpy(bytes.data(), "BHD5", 4);
    put(0x10, std::uint32_t{1});
    put(0x14, std::uint32_t{0x20});
    put(0x20, std::uint32_t{1});
    put(0x24, std::uint32_t{0x30});
    put(0x30, std::uint64_t{0xABCDEF});
    put(0x38, std::uint32_t{0x200});
    put(0x3C, std::uint32_t{0x1F0});
    put(0x40, std::uint64_t{0x1000});
    put(0x50, std::uint64_t{0x60});
    for (int i = 0; i < 16; ++i)
        bytes[0x60 + i] = static_cast<std::uint8_t>(i);
    put(0x70, std::int32_t{2});
    put(0x74, std::int64_t{0x10});
    put(0x7C, std::int64_t{0x40});
    put(0x84, std::int64_t{-1});
    put(0x8C, std::int64_t{-1});
    CHECK(archives::isArchiveIndex(bytes) && !archives::isArchiveIndex(std::span(bytes).subspan(1)));
    const auto files = archives::archiveFiles(bytes);
    CHECK(files && files->size() == 1 && files->at(0xABCDEF).size == 0x1F0 && files->at(0xABCDEF).offset == 0x1000 &&
          files->at(0xABCDEF).aesAt == 0x60);
    const auto aes = archives::aesRanges(bytes, 0x60);
    const auto firstRange = std::pair<std::uint64_t, std::uint64_t>(0x10, 0x40);
    CHECK(aes && aes->key[15] == 15 && aes->ranges.size() == 1 && aes->ranges[0] == firstRange);
    CHECK(!archives::archiveFiles(std::span<const std::uint8_t>(bytes.data(), 8)));
    for (const std::uint64_t beyond : {std::uint64_t{bytes.size()}, ~std::uint64_t{7}}) // a damaged index's: one past 64 bits once added
        CHECK(!archives::aesRanges(bytes, beyond));

    // BHF4: one file named "A.tpf", 36-byte headers, UTF-16 names.
    bytes.assign(0x80, 0);
    std::memcpy(bytes.data(), "BHF4", 4);
    put(0x0C, std::uint32_t{1});
    put(0x20, std::uint64_t{36});
    bytes[0x30] = 1;
    put(0x40 + 8, std::uint64_t{123});
    put(0x40 + 24, std::uint32_t{0x30});
    put(0x40 + 32, std::uint32_t{0x70});
    put(0x70, u'A'); put(0x72, u'.'); put(0x74, u't'); put(0x76, u'p'); put(0x78, u'f');
    const auto contained = archives::containedFiles(bytes);
    CHECK(contained && contained->size() == 1 && contained->at(0).name == "A.tpf" && contained->at(0).size == 123 &&
          contained->at(0).offset == 0x30);
    std::memcpy(bytes.data(), "BND4", 4); // a bundle: the same headers
    CHECK(archives::containedFiles(bytes) && archives::containedFiles(bytes)->at(0).name == "A.tpf");
    std::memcpy(bytes.data(), "BXF4", 4);
    CHECK(!archives::containedFiles(bytes));

    // Tile masks: two tiles, one entry without its mask.
    const auto masks = archives::tileMasks(
        "<MapTileMaskList id=\"0\">\n<MapTileMask exists=\"1\" id=\"0\" mask=\"16384\"/>\n"
        "<MapTileMask exists=\"1\" id=\"20505\" mask=\"825344\"/>\n<MapTileMask exists=\"1\" id=\"7\"/>\n</MapTileMaskList>");
    CHECK(masks.size() == 2 && masks.at(0) == 16384 && masks.at(20505) == 825344);
    CHECK(archives::tileId({2, 5, 7}) == 20507 && archives::tileId({0, 40, 0}) == 4000);
    const auto tile = archives::tileOf(13012);
    CHECK(tile.level == 1 && tile.x == 30 && tile.y == 12);

    // DCX: 4 compressed bytes, "KRAK", 8 when unpacked (sizes big-endian).
    bytes.assign(0x50, 0);
    std::memcpy(bytes.data(), "DCX\0", 4);
    bytes[0x1F] = 8;
    bytes[0x23] = 4;
    std::memcpy(bytes.data() + 0x28, "KRAK", 4);
    const auto packed = archives::compressed(bytes);
    CHECK(packed && packed->format == "KRAK" && packed->size == 8 && packed->body.size() == 4);
    bytes[0x23] = 9; // more compressed bytes than the file holds
    CHECK(!archives::compressed(bytes));
    bytes[0x23] = 0; // cut short after its compression's name, no body left to point at
    CHECK(!archives::compressed(std::span(bytes).first(0x2C)));

    // A mod's compressed body: a zlib stream (one stored block of "abc"), its size checked.
    const std::vector<std::uint8_t> zlib{0x78, 0x01, 0x01, 0x03, 0x00, 0xFC, 0xFF, 'a', 'b', 'c', 0x02, 0x4D, 0x01, 0x27};
    CHECK(xm::cry::unzlib(zlib, 3) == (std::vector<std::uint8_t>{'a', 'b', 'c'}));
    CHECK(!xm::cry::unzlib(zlib, 4) && !xm::cry::unzlib(std::vector<std::uint8_t>{1, 2}, 3));

    // TPF: one texture, 4 bytes at 0x20.
    bytes.assign(0x24, 0);
    std::memcpy(bytes.data(), "TPF\0", 4);
    put(8, std::uint32_t{1});
    put(0x10, std::uint32_t{0x20});
    put(0x14, std::uint32_t{4});
    std::memcpy(bytes.data() + 0x20, "DDS ", 4);
    const auto texture = archives::firstTexture(bytes);
    CHECK(texture && texture->size() == 4 && (*texture)[0] == 'D');
    put(0x14, std::uint32_t{5});
    CHECK(!archives::firstTexture(bytes));
}

static void memoryTexts()
{
    // A text file of one group, ids 10 and 11: its offsets one a pointer (loaded at 0x1000), one still an offset.
    constexpr std::uint64_t kLoadedAt = 0x1000;
    std::vector<std::uint8_t> file(0x60, 0);
    const auto put = [&](std::size_t at, auto value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
    put(4, std::uint32_t{0x60});
    put(0xC, std::uint32_t{1});              // groups
    put(0x10, std::uint32_t{2});             // texts
    put(0x18, std::uint64_t{kLoadedAt + 0x38}); // the offsets table, as a pointer
    put(0x28, std::int32_t{0});              // the group: its first offset's index, its first and last ids
    put(0x2C, std::int32_t{10});
    put(0x30, std::int32_t{11});
    put(0x38, std::uint64_t{kLoadedAt + 0x48}); // id 10: a pointer
    put(0x40, std::uint64_t{0x50});             // id 11: an offset
    put(0x48, u'A'); put(0x4A, u'b');
    put(0x50, u'C');
    const auto texts = xm::memory::parseTexts(file, kLoadedAt);
    CHECK(texts.size() == 2 && texts.at(10) == u"Ab" && texts.at(11) == u"C");
    // Its colours taken out; another tag, and one never closed, kept.
    const std::u16string coloured = u"<font color=\"#a\">x</font> <?k?><font ";
    std::vector<std::uint8_t> painted = file;
    painted.resize(0x50 + 2 * (coloured.size() + 1));
    std::memcpy(painted.data() + 0x50, coloured.c_str(), 2 * (coloured.size() + 1));
    CHECK(xm::memory::parseTexts(painted, kLoadedAt).at(11) == u"x <?k?><font ");
    put(0x30, std::int32_t{0x7FFFFFFF}); // a group past the count of texts: not a text file, nothing read
    CHECK(xm::memory::parseTexts(file, kLoadedAt).empty());
    CHECK(xm::memory::parseTexts(std::span<const std::uint8_t>(file.data(), 8), kLoadedAt).empty()); // no header
}

// A character sent far: lifted as it falls, let go once held, walking off, or after a minute without a ground.
static void landing()
{
    using namespace std::chrono_literals;
    using xm::memory::Landing;
    const std::chrono::steady_clock::time_point start{};
    xm::memory::Lander lander(start);
    CHECK(lander.look(start + 16ms, 0.1, 0) == Landing::Wait);
    CHECK(lander.look(start + 900ms, 0.6, 0) == Landing::Lift && lander.look(start + 1800ms, -1.4, 0) == Landing::Wait); // counted from the lift
    CHECK(!lander.gone(start + 1850ms) && xm::memory::Lander(start).gone(start + 60s)); // back at the title screen: given up
    CHECK(lander.look(start + 2700ms, -1.1, 0) == Landing::Wait && lander.look(start + 2900ms, -1.1, 0) == Landing::Done);
    xm::memory::Lander walking(start);
    for (const auto early : {4ms, 8ms, 12ms, 16ms})
        CHECK(walking.look(start + early, 40, 500) == Landing::Wait); // still where it was
    CHECK(walking.look(start + 20ms, 0, 0) == Landing::Wait && walking.look(start + 24ms, 3, 256) == Landing::Wait && // one look aside: not yet
          walking.look(start + 32ms, 3, 0) == Landing::Lift);
    CHECK(walking.look(start + 48ms, 1, 3) == Landing::Wait && walking.look(start + 64ms, 1, 3) == Landing::Wait &&
          walking.look(start + 80ms, 1, 3) == Landing::Done);
    xm::memory::Lander groundless(start);
    CHECK(groundless.look(start + 59s, 1, 0) == Landing::Lift && groundless.look(start + 60s, 1, 0) == Landing::Done);
    // The ground 1.3 m under the place (saved while riding): lifted once, then left to stand there.
    xm::memory::Lander above(start);
    CHECK(above.look(start + 300ms, 0.6, 0) == Landing::Lift && above.look(start + 600ms, -0.5, 0) == Landing::Wait);
    CHECK(above.look(start + 1100ms, 1.3, 0) == Landing::Wait && above.look(start + 1500ms, 1.3, 0) == Landing::Wait && // held from 1100 ms
          above.look(start + 2100ms, 1.3, 0) == Landing::Done);
    xm::memory::Lander falling(start);
    CHECK(falling.look(start + 300ms, 0.6, 0) == Landing::Lift && falling.look(start + 1300ms, 1.9, 0) == Landing::Wait && // still sinking
          falling.look(start + 1350ms, 2.1, 0) == Landing::Lift);
}

// The Add items page's lines: texts, tables, groups and the function giving them, and the catalog's naming rules.
static void memoryCatalog()
{
    std::string error;
    const auto memoryLines = [&](const std::string& lines) {
        return xm::memory::parseManifest("game G\nexe G.exe\nengine memory\n" + lines, error);
    };
    // The Add items page: texts, tables, groups and the function giving them.
    const std::string catalogHead = "base Texts 48 8B 3D ?? ?? ?? ??\nbase Tables 48 8B 0D ?? ?? ?? ??\n"
                                    "base Items 48 8B 0D ?? ?? ?? ?? C7\nbase Spawn +code 48 8B C4 56 57\n"
                                    "messages Texts 8 0\nparams Tables+18\ngive Spawn Items\n";
    const auto catalog = memoryLines(catalogHead + "items Spirits names=10 captions=24 kind=40000000 +nolevels Goods byte@3E=7,8\n"
                                                   "items Daggers names=11 kind=0 weight=float@10 value=int@20 Weapons id%10000=0 u16@1A6=1\n"
                                                   "items Helms names=12 kind=10000000 Armor digit2=0\n");
    CHECK(!memoryLines(catalogHead + "items Daggers names=11 kind=0 weight=10 Weapons\n") && error.contains("weight=<byte|u16|int|float>@<hex>"));
    CHECK(catalog && catalog->catalog() && catalog->items.size() == 3 && catalog->bases[3].code && !catalog->bases[0].code &&
          catalog->giveFunction == "Spawn" && catalog->giveManager->base == "Items");
    if (catalog) {
        const auto& spirits = catalog->items[0];
        CHECK(spirits.group == "Spirits" && spirits.table == "Goods" && spirits.names == std::vector<int>({10}) &&
              spirits.captions == std::vector<int>({24}) &&
              spirits.kind == 0x40000000 && spirits.noLevels && spirits.filters.size() == 1 &&
              spirits.filters[0].field == xm::memory::ItemFilter::Field::Byte && spirits.filters[0].at == 0x3E &&
              spirits.filters[0].values == std::vector<std::int64_t>({7, 8}));
        const auto row = [](std::uint8_t byte, std::uint16_t word) {
            return std::pair{std::function<std::optional<std::uint8_t>(std::uint32_t)>([=](std::uint32_t) { return std::optional(byte); }),
                             std::function<std::optional<std::uint16_t>(std::uint32_t)>([=](std::uint32_t) { return std::optional(word); })};
        };
        CHECK(!spirits.weight && catalog->items[1].weight && catalog->items[1].weight->width == xm::memory::TableField::Width::Float &&
              catalog->items[1].weight->at == 0x10 && catalog->items[1].value && catalog->items[1].value->at == 0x20);
        const auto [goodsByte, goodsWord] = row(8, 0);
        CHECK(xm::memory::holdsAll(spirits.filters, 200000, goodsByte, goodsWord));
        const auto [otherByte, otherWord] = row(1, 0);
        CHECK(!xm::memory::holdsAll(spirits.filters, 200000, otherByte, otherWord));
        const auto [dagByte, dagWord] = row(0, 1);
        CHECK(xm::memory::holdsAll(catalog->items[1].filters, 1010000, dagByte, dagWord) && !xm::memory::holdsAll(catalog->items[1].filters, 1010100, dagByte, dagWord));
        CHECK(xm::memory::holdsAll(catalog->items[2].filters, 40000, dagByte, dagWord) && !xm::memory::holdsAll(catalog->items[2].filters, 40100, dagByte, dagWord));
    }
    // addon=: a paid add-on's items, by their pictures or their own numbers.
    const std::string noGive = catalogHead.substr(0, catalogHead.find("give Spawn")), swords = "items Swords names=11 kind=0 Weapons\n";
    const auto paid = memoryLines(noGive + "give Spawn Items addon=480 icons=7,20-29 ids=40000010-4000001F\n" + swords);
    CHECK(paid && paid->giveManager->base == "Items" && paid->addOn && paid->addOn->app == 480);
    if (paid && paid->addOn)
        CHECK(paid->addOn->has(1, 7) && paid->addOn->has(1, 20) && paid->addOn->has(1, 29) && !paid->addOn->has(1, 30) && !paid->addOn->has(1, std::nullopt) &&
              paid->addOn->has(0x40000010, std::nullopt) && paid->addOn->has(0x4000001F, 1) && !paid->addOn->has(0x40000020, 1));
    CHECK(catalog && !catalog->addOn);
    for (const char* wrong : {"addon=480", "icons=7", "addon=x icons=7", "addon=480 icons=9-7", "addon=480 icons=7,,8", "addon=480 icons=7 ids=4G"})
        CHECK(!memoryLines(noGive + "give Spawn Items " + wrong + "\n" + swords) && error.contains("addon="));
    const auto expanded = memoryLines(catalogHead + "items Swords names=11,310 captions=25,312 kind=0 Weapons\n");
    // mapicon=: a drawn icon for the Map tab, another name refused.
    const auto iconed = memoryLines(catalogHead + "items Keys names=10 kind=40000000 mapicon=key Goods\n");
    CHECK(iconed && iconed->items.at(0).mapIcon == "key");
    CHECK(!memoryLines(catalogHead + "items Keys names=10 kind=40000000 mapicon=kee Goods\n") && error.contains("mapicon"));
    CHECK(expanded && expanded->items.at(0).names == std::vector<int>({11, 310}) && expanded->items[0].captions == std::vector<int>({25, 312}));
    CHECK(!memoryLines(catalogHead + "items Swords names=11,,310 kind=0 Weapons\n") && error.contains("items"));
    // The Overlay page: the camera, the characters around, a switch per mark line.
    const std::string overlayHead = "base World 48 8B 05 ?? ?? ?? ??\n";
    const auto marked = memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 +yup\n"
                                                  "characters World 1B7D8 entry=10 position=120,48,50 health=120,0,A8 most=120,0,AC posture=120,40,10\n"
                                                  "mark Enemies icon=swords +hostile byte@6C=6,7\nmark \"Other characters\" icon=ring byte@68=5\n");
    CHECK(marked && marked->camera && marked->characters && marked->marks.size() == 2);
    if (marked && marked->camera && marked->characters && marked->marks.size() == 2) {
        CHECK(marked->camera->matrix == 0x10 && marked->camera->fov == 0x50 && marked->camera->yUp && marked->camera->widest == 0 &&
              marked->camera->place.hops == std::vector<std::uint32_t>({0x1B2A0, 0}));
        CHECK(marked->characters->list.entry == 0x10 && marked->characters->position.hops == std::vector<std::uint32_t>({0x120, 0x48, 0x50}) &&
              marked->characters->most.hops == std::vector<std::uint32_t>({0x120, 0, 0xAC}));
        CHECK(marked->characters->posture.hops == std::vector<std::uint32_t>({0x120, 0x40, 0x10}));
        CHECK(marked->marks[0].label == "Enemies" && marked->marks[0].icon == "swords" && marked->marks[0].hostile &&
              marked->marks[0].filters.size() == 1 && marked->marks[0].filters[0].at == 0x6C && !marked->marks[1].hostile &&
              marked->marks[1].filters.size() == 1);
    }
    // widest=: the picture's widest aspect; refused without two whole numbers.
    const auto banded = memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 widest=16:9 +yup\n"
                                                  "characters World 1B7D8 entry=10 position=120,48,50\nmark Enemies icon=swords +hostile byte@6C=6,7\n");
    CHECK(banded && banded->camera && std::abs(banded->camera->widest - 16.0 / 9.0) < 1e-9);
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 widest=16\n") && error.contains("widest"));
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 widest=16:0\n") && error.contains("widest"));
    // Negated filters, +named and +unnamed: bosses and people by the name the game gives them.
    const std::string namesHead = overlayHead + "base Texts 48 8B 3D ?? ?? ?? ??\nmessages Texts 8 0\nparams World+18\n"
                                                "camera World 1B2A0 0 matrix=10 fov=50\n"
                                                "characters World 1B7D8 entry=10 position=120,48,50 name=60:FoeTable@C:18\n";
    const auto people = memoryLines(namesHead + "mark Bosses icon=sword +hostile +named byte@6C=6,7\nmark People icon=scales +named byte@6C!=6,7,48\n");
    CHECK(people && people->marks.size() == 2);
    if (people && people->marks.size() == 2) {
        using Named = xm::memory::MarkLine::Named;
        CHECK(people->marks[0].named == Named::Named && !people->marks[0].filters[0].negated && people->marks[1].named == Named::Named &&
              people->marks[1].filters[0].negated && people->marks[1].filters[0].values == std::vector<std::int64_t>({6, 7, 48}));
    }
    CHECK(!memoryLines(namesHead + "mark M icon=ring +named +unnamed byte@6C=0\n") && error.contains("not both"));
    const auto sided = memoryLines(namesHead + "mark Guests icon=pin +neutral +named byte@6C=5\nmark Mates icon=spirit +friend byte@6C=4\n");
    CHECK(sided && sided->marks[0].neutral && sided->marks[1].ally && !sided->marks[1].hostile);
    CHECK(!memoryLines(namesHead + "mark M icon=ring +neutral +hostile byte@6C=0\n") && error.contains("one of them"));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=10 position=120,48,50 posture=120,40,10\n") && error.contains("posture=")); // no health
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50\ncharacters World 1B7D8 entry=10 position=0\n"
                                     "mark M icon=ring +named byte@6C=0\n") && error.contains("need the characters line's name="));
    // Asset marks: objects placed on the maps, with the assets line and the map frames.
    const std::string assetsHead = namesHead + "position World 1A4C0 120 48 50\narea tile=256 World 1A4C0 5B0\nlocated World 1A4C0 5A0\n"
                                               "base Geom 4C 39 3D ?? ?? ?? ??\nassets Geom 20 list=290 part=48 position=20\n";
    std::string mountHead = assetsHead;
    mountHead.replace(mountHead.find("World 1A4C0 120 48 50\n"), 22, "World 1A4C0 120 48 50 mount=World,1CD10,20\n");
    const std::string twoMarks = "mark Enemies icon=swords +hostile byte@6C=6\nmark Chests icon=chest +asset OBJ012_630\n";
    const auto mounted = memoryLines(mountHead + twoMarks);
    CHECK(mounted && mounted->mount && mounted->mount->base == "World" && mounted->mount->hops == std::vector<std::uint32_t>({0x1CD10, 0x20}) &&
          mounted->position->hops.size() == 4);
    std::string saveHead = mountHead;
    saveHead.replace(saveHead.find("mount=World,1CD10,20"), 20, "nosave=World,A4:2");
    const auto unsaved = memoryLines(saveHead + twoMarks);
    CHECK(unsaved && !unsaved->mount && unsaved->noSave && unsaved->noSave->base == "World" &&
          unsaved->noSave->hops == std::vector<std::uint32_t>({0xA4}) && unsaved->noSaveBit == 4);
    saveHead.replace(saveHead.find("nosave=World,A4:2"), 17, "nosave=World,A4:9"); // no such bit
    CHECK(!memoryLines(saveHead + twoMarks) && error.contains("[nosave=<base>,<hex>,...:<bit>]"));
    mountHead.replace(mountHead.find("mount=World,1CD10,20"), 20, "mount=World");
    CHECK(!memoryLines(mountHead + twoMarks) && error.contains("[mount=<base>,<hex>,...]"));
    const auto chests = memoryLines(assetsHead + "mark Enemies icon=swords +hostile byte@6C=6\nmark Chests icon=chest +asset OBJ012_630 OBJ100_10\n");
    CHECK(chests && chests->assets && chests->assets->list == 0x290 && chests->assets->part == 0x48 && chests->assets->position == 0x20 &&
          chests->marks.size() == 2 && chests->marks[1].assets == std::vector<std::string>({"OBJ012_630", "OBJ100_10"}));
    CHECK(!memoryLines(assetsHead + "mark Chests icon=chest +asset +hostile OBJ012_630\n") && error.contains("no other flag"));
    CHECK(!memoryLines(namesHead + "mark Chests icon=chest +asset OBJ012_630\n") && error.contains("go together"));
    CHECK(!memoryLines(namesHead + "base Geom 4C 39 3D ?? ?? ?? ??\nassets Geom 20 list=290 part=48 position=20\nmark Chests icon=chest +asset A\n") &&
          error.contains("needs position, area with tile="));
    CHECK(!memoryLines(namesHead + "base Geom 4C 39 3D ?? ?? ?? ??\nassets Geom 20 list=290 part=48\n") && error.contains("assets <base>"));
    CHECK(!memoryLines(assetsHead + "mark Chests icon=chest +asset\n") && error.contains("nothing after the label"));
    // Table marks: a table's rows as places on the maps (the sites of grace), with the map frames (no assets line: the
    // rows come from the params table).
    const std::string placesHead = namesHead + "position World 1A4C0 120 48 50\narea tile=256 World 1A4C0 5B0\nlocated World 1A4C0 5A0\n";
    const auto graces = memoryLines(placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n"
                                                 "mark \"Sites of grace\" icon=flame +table map=20 position=24 PlaceTable id%1000000!=0\n");
    CHECK(graces && graces->marks.size() == 2 && graces->marks[1].table && graces->marks[1].table->name == "PlaceTable" &&
          graces->marks[1].table->map == 0x20 && graces->marks[1].table->position == 0x24 && graces->marks[1].filters.size() == 1 &&
          graces->marks[1].objects());
    CHECK(!memoryLines(assetsHead + "mark G icon=flame +table position=24 PlaceTable\n") && error.contains("+table map="));
    const auto namedGraces = memoryLines(placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n"
                                                      "mark G icon=flame +table map=20 position=24 name=30:19 PlaceTable\n");
    CHECK(namedGraces && namedGraces->marks[1].table->nameAt == 0x30u && namedGraces->marks[1].table->nameCategories == std::vector<int>({19}) &&
          !namedGraces->marks[1].table->regionAt);
    const auto regionGraces = memoryLines(placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n"
                                                       "mark G icon=flame +table map=20 position=24 name=30:19 region=14:19 PlaceTable\n");
    CHECK(regionGraces && regionGraces->marks[1].table->regionAt == 0x14u && regionGraces->marks[1].table->regionCategories == std::vector<int>({19}));
    CHECK(!memoryLines(placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n"
                                    "mark G icon=flame +table map=20 position=24 region=14 PlaceTable\n") && error.contains("region=<hex>:<category>"));
    CHECK(!memoryLines(placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n"
                                    "mark G icon=flame +table map=20 position=24 name=30 PlaceTable\n") && error.contains("name=<hex>:<category>"));
    // rows=: some rows alone, named by a text and gone once their flag is set, the row's own id without one.
    const std::string foesHead = placesHead + "mark Enemies icon=swords +hostile byte@6C=6\n", flagsLines = "base Flags 48 8B 3D ?? ?? ?? ??\neventflags Flags 0 divisor=1C size=20 blocks=28 tree=38\n";
    const std::string listed = "mark Giants icon=sword +table map=20 position=24 rows=18:7100=900,7200=901:7255 PlaceTable\n";
    const auto giants = memoryLines(foesHead + flagsLines + listed);
    CHECK(giants && giants->marks[1].table->rowsCategories == std::vector<int>({18}) && giants->marks[1].table->rows.size() == 2);
    if (giants && giants->marks[1].table->rows.size() == 2) {
        const auto &first = giants->marks[1].table->rows[0], &second = giants->marks[1].table->rows[1];
        CHECK(first.id == 7100 && first.text == 900 && first.flag == 7100 && second.id == 7200 && second.text == 901 && second.flag == 7255);
    }
    CHECK(!memoryLines(foesHead + listed) && error.contains("rows=: needs messages and eventflags"));
    for (const char* wrong : {"rows=7100=900", "rows=18:", "rows=18:7100", "rows=18:7100=900:x", "rows=18:7100=900,", "name=30:19 rows=18:7100=900"})
        CHECK(!memoryLines(foesHead + flagsLines + "mark G icon=sword +table map=20 position=24 " + wrong + " PlaceTable\n") && error.contains("+table map="));
    CHECK(!memoryLines(foesHead + flagsLines + "mark G icon=sword rows=18:7100=900 byte@6C=6\n") && error.contains("go with +table"));
    CHECK(!memoryLines(assetsHead + "mark G icon=flame +table map=20 position=24 PlaceTable\n") && error.contains("assets line go together"));
    CHECK(!memoryLines(assetsHead + "mark G icon=flame map=20 byte@6C=6\n") && error.contains("go with +table"));
    // +landmark: places known by name, not travelled to; a name in several text categories, the first that has it.
    const auto churches = memoryLines(foesHead + "mark Churches icon=drop +table +landmark map=20 position=24 name=30:19,329 PlaceTable u16@C=3,20\n");
    CHECK(churches && churches->marks[1].table->landmark && !churches->marks[1].table->travels() && churches->marks[1].filters.size() == 1 &&
          churches->marks[1].table->nameCategories == std::vector<int>({19, 329}));
    CHECK(graces && graces->marks[1].table->travels() && giants && !giants->marks[1].table->travels());
    for (const char* wrong : {"+landmark", "+landmark +hostile name=30:19", "name=30:19,", "name=30:,19", "name=30:19,x"}) // unnamed, another flag, a category
        CHECK(!memoryLines(foesHead + "mark G icon=drop +table map=20 position=24 " + wrong + " PlaceTable\n") && error.contains("+table map="));
    CHECK(!memoryLines(foesHead + "mark G icon=drop +landmark byte@6C=6\n") && error.contains("go with +table"));
    // Treasure marks: the maps' files' treasure events, their lots' taken flags.
    const std::string treasuresHead = assetsHead + flagsLines + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 LotTable_map@80\n";
    // names=: a lot's first item (its id at 0, its kind's byte at 20) named by its kind's text category.
    const auto namedLots = memoryLines(assetsHead + flagsLines + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 position=20 "
                                                "names=0@20:1=10,2=11 LotTable_map@80\nmark Items icon=bag +treasure *\n");
    CHECK(namedLots && namedLots->treasures && namedLots->treasures->itemAt == 0u && namedLots->treasures->itemKindAt == 0x20 &&
          namedLots->treasures->position == 0x20 && namedLots->treasures->itemTexts.size() == 2 && namedLots->treasures->itemTexts[1].second == 11);
    CHECK(!memoryLines(assetsHead + flagsLines + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 names=0:20 LotTable_map@80\n"));
    // given=: lots the scripts give, each where the part of its entity number stands.
    const std::string givenHead = assetsHead + flagsLines + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 ";
    const auto givenLots = memoryLines(givenHead + "position=20 entity=60 given=7300=900,7301=901 LotTable_map@80\nmark Items icon=bag +treasure *\n");
    CHECK(givenLots && givenLots->treasures->entity == 0x60 &&
          (givenLots->treasures->given == std::vector<std::pair<std::uint32_t, std::uint32_t>>({{7300, 900}, {7301, 901}})));
    for (const char* wrong : {"position=20 entity=60", "position=20 given=7300=900", "entity=60 given=7300=900", "position=20 entity=60 given=7300",
                              "position=20 entity=60 given=0=900", "position=20 entity=60 given=7300=x",
                              "position=20 entity=60 given=x=900", "position=20 entity=0 given=7300=900"})
        CHECK(!memoryLines(givenHead + wrong + " LotTable_map@80\nmark Items icon=bag +treasure *\n"));
    // names= without a messages line: no texts to name the items with.
    std::string noTexts = assetsHead + flagsLines + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 names=0@20:1=10 "
                                       "LotTable_map@80\nmark Items icon=bag +treasure *\n";
    noTexts.erase(noTexts.find("messages Texts 8 0\n"), std::string_view("messages Texts 8 0\n").size());
    CHECK(!memoryLines(noTexts) && error.contains("names="));
    // Gather marks: the objects whose model gives a lot, not gathered yet.
    std::string gatherHead = treasuresHead;
    gatherHead.replace(gatherHead.find("list=290 part=48 position=20"), 28, "list=290 part=48 position=20 gather=ObjectTable@B8 gathered=26B:4");
    gatherHead.replace(gatherHead.find("LotTable_map@80"), 15, "position=20 names=0@20:1=10 LotTable_map@80");
    const std::string gatherMarks = "mark Stones icon=stone +gather OBJ012_86 OBJ012_87\nmark Herbs icon=leaf +gather *\nmark Items icon=bag +treasure *\n";
    const auto gathers = memoryLines(gatherHead + gatherMarks);
    CHECK(gathers && gathers->assets->gatherTable == "ObjectTable" && gathers->assets->gatherLot == 0xB8 && gathers->assets->gatheredAt == 0x26B &&
          gathers->assets->gatheredBit == 0x10 && gathers->marks[0].gather && gathers->marks[0].assets.size() == 2 && gathers->marks[1].gather &&
          gathers->marks[1].assets.empty() && gathers->marks[1].objects() && !gathers->marks[2].gather);
    CHECK(!memoryLines(treasuresHead + gatherMarks) && error.contains("mark +gather: needs the assets line's gather="));
    // Auto loot: lying things by the game's lists, plants by the +gather marks.
    const std::string lootHead = gatherHead + gatherMarks + "base Items 48 8B 0D ?? ?? ?? ?? C7\nbase Spawn +code 48 8B C4 56 57\n"
                                 "give Spawn Items\ntick Spawn\nitems Herbs names=10 kind=40000000 Goods\nitems \"Key things\" names=10 kind=40000000 Goods\n"
                                 "base Take +code 48 8B C4 55 56\nbase Press +code 48 8B C4 55 57\nbase Sound 48 8B 05 ?? ?? ?? ??\n";
    const std::string lying = "hold \"Auto loot\" near=5 loot=ground lists=18,28 node=1C,3C,4C,5C,60:20 ready=54:3 chain=C,14 quest=Key_things combat=Sound,310,8 Take Items\n",
                      plants = "hold \"Auto loot\" near=5 loot=plants part=510 button=Press Take\n";
    const auto loots = memoryLines(lootHead + lying + plants);
    CHECK(loots && loots->loots.size() == 2 && loots->holds.empty());
    if (loots && loots->loots.size() == 2) {
        const auto &ground = loots->loots[0], &grown = loots->loots[1];
        CHECK(ground.source == 0 && ground.within == 5 && ground.function == "Take" && ground.manager && ground.manager->base == "Items" &&
              ground.lists == std::vector<std::uint32_t>({0x18, 0x28}) && ground.id == 0x1C && ground.area == 0x3C && ground.position == 0x4C &&
              ground.count == 0x5C && ground.items == 0x60 && ground.itemSize == 0x20 && ground.readyAt == 0x54 && ground.readyBit == 8 &&
              ground.chain == std::pair(0xCu, 0x14u) &&
              ground.quest == std::vector<std::string>({"Key things"}) && ground.combat && ground.combat->hops.size() == 2);
        CHECK(grown.source == 2 && !grown.manager && grown.part == 0x510 && grown.button == "Press" && !grown.combat);
    }
    for (const auto& [part, wrong] : {std::pair{"near=5", "near=0"}, std::pair{"loot=ground", "loot=plants"}, std::pair{"lists=18,28 ", ""},
                                      std::pair{",60:20", ":20"}, std::pair{":20", ":2"}, std::pair{"54:3", "54:8"}, std::pair{"chain=C,14", "chain=C"}, std::pair{"=Sound,310,8", "=Sound"},
                                      std::pair{"Take Items", "Take"}, std::pair{"near=5", "near=5 button=Press"}, std::pair{"near=5", "near=5 size=2"}}) {
        std::string line = lying;
        line.replace(line.find(part), std::string_view(part).size(), wrong);
        CHECK(!memoryLines(lootHead + line) && error.contains("loot="));
    }
    CHECK(!memoryLines(lootHead + "hold A near=5 loot=plants part=510 button=Press Take Items\n") && error.contains("loot="));
    CHECK(!memoryLines(lootHead + "hold A near=5 loot=plants part=510 button=Sound Take\n") && error.contains("is no function"));
    std::string noGroup = lying;
    noGroup.replace(noGroup.find("Key_things"), 10, "Others");
    CHECK(!memoryLines(lootHead + noGroup) && error.contains("no items line Others"));
    std::string noTick = lootHead;
    noTick.erase(noTick.find("tick Spawn\n"), 11);
    CHECK(!memoryLines(noTick + lying) && error.contains("needs the tick"));
    CHECK(!memoryLines(gatherHead + "mark Herbs icon=leaf +gather * OBJ012_86\n") && !memoryLines(gatherHead + "mark Herbs +gather *\n"));
    std::string halfGather = gatherHead;
    halfGather.replace(halfGather.find(" gathered=26B:4"), 15, "");
    CHECK(!memoryLines(halfGather + gatherMarks) && error.contains("[gather=<Table>@<hex> gathered=<hex>:<bit>]"));
    CHECK(xm::memory::modelRow("OBJ012_630_9004") == 12630u && xm::memory::modelRow("m60_43_40_00-OBJ004_853_1007") == 4853u &&
          xm::memory::modelName("m60_43_40_00-OBJ004_853_1007") == "OBJ004_853_1007" && xm::memory::modelName("OBJ012_630") == "OBJ012_630" &&
          !xm::memory::modelRow("OBJ012") && !xm::memory::modelRow("") && !xm::memory::modelRow("c1000_9000"));
    // A map page: its tiles in the archives, the pieces of the map obtained by their event flags.
    const std::string mapHead = treasuresHead + "mark Items icon=bag +treasure *\narchives Data0 Data1\n";
    const std::string mapLine = "worldmap \"Far Lands\" area=3C world=8000,7000,0.25 tiles=/menu/t.tpfbhd,/menu/t.tpfbdt "
                                "masks=/menu/t.mtmskbnd.dcx:0 levels=1,0.75,0.2:0.5:-218.7 pieces=PieceTable:0-2,70 flag=4 "
                                "MENU_AtlasPart_M00_L{level}_{x}_{y}_{mask}.tpf.dcx\n";
    const auto mapped = memoryLines(mapHead + mapLine);
    CHECK(mapped && mapped->worldMaps.size() == 1);
    if (mapped && mapped->worldMaps.size() == 1) {
        const auto& map = mapped->worldMaps[0];
        CHECK(map.label == "Far Lands" && map.area == 0x3C && map.x == 8000 && map.z == 7000 && map.scale == 0.25 &&
              map.index == "/menu/t.tpfbhd" && map.data == "/menu/t.tpfbdt" && map.masks == "/menu/t.mtmskbnd.dcx" &&
              map.masksFile == 0 && map.levels == std::vector<xm::memory::Manifest::WorldMap::Level>({{1, 0, 0}, {0.75, 0, 0}, {0.2, 0.5, -218.7}}) && map.table == "PieceTable" &&
              map.pieces == std::vector<std::uint32_t>({0, 1, 2, 70}) && map.flag == 4);
        CHECK(xm::memory::mapTileName(map.name, 2, 5, 10, 0xC9800) == "MENU_AtlasPart_M00_L2_05_10_000c9800.tpf.dcx");
    }
    CHECK(!memoryLines(treasuresHead + "mark Items icon=bag +treasure *\n" + mapLine) && error.contains("worldmap needs")); // no archives
    // +addon: a paid add-on's land, shown with the add-on's archive alone.
    std::string addOnLine = mapLine, addOnHead = mapHead;
    addOnLine.replace(addOnLine.find("flag=4 "), 7, "flag=4 +addon ");
    CHECK(!memoryLines(mapHead + addOnLine) && error.contains("+addon needs the archives line"));
    addOnHead.replace(addOnHead.find("Data0 Data1"), 11, "Data0 Data1 addon=Extra");
    CHECK(!memoryLines(addOnHead + addOnLine) && error.contains("the first one is the game's own"));
    const auto addOn = memoryLines(addOnHead + mapLine + addOnLine);
    CHECK(addOn && addOn->worldMaps.size() == 2 && addOn->worldMaps[1].addOn && addOn->addOnArchive == "Extra" && addOn->archives.size() == 2 && mapped && !mapped->worldMaps[0].addOn);
    CHECK(!memoryLines("archives addon=Extra\n") && error.contains("[addon=<name>]"));
    std::string noMask = mapLine;
    noMask.replace(noMask.find("_{mask}"), 7, "");
    CHECK(!memoryLines(mapHead + noMask) && error.contains("worldmap <label>"));
    std::string badLevel = mapLine;
    badLevel.replace(badLevel.find("levels=1,0.75"), 13, "levels=1,0");
    CHECK(!memoryLines(mapHead + badLevel) && error.contains("worldmap <label>"));
    const auto layered = memoryLines(mapHead + mapLine + "worldmap Under area=3C world=1,2,1 tiles=a,b masks=c:1 levels=1 pieces=T:100-105 flag=4 "
                                                          "only=0C,0D M01_{level}_{x}_{y}_{mask}\nmap frames FrameTable from=4:8 to=14:18\n");
    // An underground listed by only= is drawn; a dungeon's map is not: no move there.
    CHECK(layered && layered->drawsMap(layered->worldMaps[0].area) && layered->drawsMap(0x0D) && !layered->drawsMap(0x1F));
    CHECK(layered && layered->worldMaps.size() == 2 && layered->worldMaps[1].only == std::vector<std::uint32_t>({0x0C, 0x0D}) &&
          layered->worldMaps[0].only.empty() && layered->mapFrames && layered->mapFrames->table == "FrameTable" &&
          layered->mapFrames->from == 4 && layered->mapFrames->fromPosition == 8 && layered->mapFrames->to == 0x14 &&
          layered->mapFrames->toPosition == 0x18);
    const auto beacons = memoryLines(mapHead + mapLine + "map marker Flags at=68,118 count=10 layer=100 world=7040,16512.5\n");
    CHECK(beacons && beacons->mapMarker && beacons->mapMarker->list.base == "Flags" && beacons->mapMarker->list.hops == std::vector<std::uint32_t>({0x68, 0x118}) &&
          beacons->mapMarker->count == 10 && beacons->mapMarker->layer == 0x100 && beacons->mapMarker->x == 7040 && beacons->mapMarker->z == 16512.5);
    for (const char* wrong : {"Flags at=68 count=0 layer=100 world=1,2", "Flags at=68 count=10 layer=100 world=1", "Flags at=68 count=10 world=1,2",
                              "at=68 count=10 layer=100 world=1,2", "Flags 68 count=10 layer=100 world=1,2", "Flags at=68 count=10 layer=100 world=1,2 size=4"})
        CHECK(!memoryLines(mapHead + mapLine + "map marker " + wrong + "\n") && error.contains("map marker <base>"));
    CHECK(!memoryLines(mapHead + "map marker Flags at=68 count=10 layer=100 world=1,2\n") && error.contains("map marker goes with worldmap"));
    CHECK(!memoryLines(mapHead + mapLine + "map frames T from=4 to=14:18\n") && error.contains("map frames <Table>"));
    CHECK(!memoryLines(mapHead + "map frames T from=4:8 to=14:18\n") && error.contains("map frames goes with worldmap"));
    CHECK(!memoryLines(mapHead + mapLine + "mapframes T from=4:8 to=14:18\n") && error.contains("unknown line kind")); // the older kind: gone
    std::string badOnly = mapLine;
    badOnly.replace(badOnly.find(" flag=4"), 7, " flag=4 only=1FF");
    CHECK(!memoryLines(mapHead + badOnly) && error.contains("worldmap <label>"));
    std::string emptyOnlyPart = mapLine;
    emptyOnlyPart.replace(emptyOnlyPart.find(" flag=4"), 7, " flag=4 only=0C,");
    CHECK(!memoryLines(mapHead + emptyOnlyPart) && error.contains("worldmap <label>"));
    std::string halfOffset = mapLine;
    halfOffset.replace(halfOffset.find("0.2:0.5:-218.7"), 14, "0.2:0.5");
    CHECK(!memoryLines(mapHead + halfOffset) && error.contains("worldmap <label>"));
    const auto treasures = memoryLines(treasuresHead + "mark Chests icon=chest +treasure OBJ012_630\nmark Items icon=bag +treasure *\n");
    CHECK(treasures && treasures->eventFlags && treasures->eventFlags->divisor == 0x1C && treasures->eventFlags->tree == 0x38 &&
          treasures->eventFlags->place.hops.size() == 1 && treasures->treasures && treasures->treasures->magic == "MSB" &&
          treasures->treasures->lists == 0x10 && treasures->treasures->events == 1 && treasures->treasures->parts == 5 &&
          treasures->treasures->kindAt == 0xC && treasures->treasures->kind == 4 && treasures->treasures->data == 0x20 &&
          treasures->treasures->part == 8 && treasures->treasures->lot == 0x10 && treasures->treasures->table == "LotTable_map" &&
          treasures->treasures->flag == 0x80);
    CHECK(treasures && treasures->marks[0].treasure && treasures->marks[0].assets == std::vector<std::string>({"OBJ012_630"}) &&
          treasures->marks[1].treasure && treasures->marks[1].assets.empty() && treasures->marks[1].objects());
    CHECK(!memoryLines(assetsHead + "mark Items icon=bag +treasure *\n") && error.contains("treasures and the eventflags lines go together"));
    CHECK(!memoryLines(treasuresHead + "mark Items icon=bag +treasure +hostile *\n") && error.contains("+treasure <prefix>"));
    CHECK(!memoryLines(treasuresHead + "mark Items icon=bag +treasure A *\n") && error.contains("+treasure <prefix>"));
    const auto equipment = memoryLines(treasuresHead + "mark Equipment icon=gem +treasure byte@20=2,3,4\nmark Items icon=bag +treasure *\n");
    CHECK(equipment && equipment->marks.at(0).treasure && equipment->marks[0].assets.empty() && equipment->marks[0].filters.size() == 1 &&
          equipment->marks[0].filters[0].at == 0x20 && equipment->marks[0].filters[0].values == std::vector<std::int64_t>({2, 3, 4}));
    CHECK(!memoryLines(treasuresHead + "mark Equipment icon=gem +treasure byte@20\n") && error.contains("+treasure <prefix>"));
    CHECK(!memoryLines(assetsHead + "eventflags Flags 0 divisor=1C size=20 blocks=28\n") && error.contains("eventflags <base>"));
    CHECK(!memoryLines(assetsHead + "treasures magic=MSB lists=10 events=1 parts=5 kind=4 data=20 part=8 lot=10 LotTable_map@80\n") &&
          error.contains("treasures magic="));
    CHECK(!memoryLines(assetsHead + "treasures magic=MSB lists=10 events=1 parts=5 kind=C:4 data=20 part=8 lot=10 LotTable_map\n") &&
          error.contains("treasures magic="));
    // holdsAll with a negated filter: kept when the byte is none of the values.
    {
        xm::memory::ItemFilter notHostile{xm::memory::ItemFilter::Field::Byte, 0x6C, {6, 7}, true};
        const auto byteIs = [](std::uint8_t value) { return [value](std::uint32_t) { return std::optional<std::uint8_t>(value); }; };
        const auto noU16 = [](std::uint32_t) { return std::optional<std::uint16_t>(); };
        CHECK(xm::memory::holdsAll({notHostile}, 0, byteIs(0), noU16) && !xm::memory::holdsAll({notHostile}, 0, byteIs(6), noU16));
    }
    const auto named = memoryLines(overlayHead + "base Texts 48 8B 3D ?? ?? ?? ??\nmessages Texts 8 0\nparams World+18\n"
                                                 "camera World 1B2A0 0 matrix=10 fov=50\n"
                                                 "characters World 1B7D8 entry=10 position=120,48,50 name=60:FoeTable@C:18\n"
                                                 "mark Enemies icon=swords +hostile byte@6C=6,7\n");
    CHECK(named && named->characters && named->characters->name && named->characters->name->at == 0x60 &&
          named->characters->name->table == "FoeTable" && named->characters->name->rowAt == 0xC && named->characters->name->category == 18);
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50\ncharacters World 1B7D8 entry=10 position=0 name=60:FoeTable@C:18\n"
                                     "mark Enemies icon=swords byte@6C=6\n") && error.contains("needs messages and params"));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=10 position=0 name=60:FoeTable:18\n") && error.contains("name=<hex>"));
    const std::string killHead = overlayHead + "position World 1A4C0 120 48 50\narea World 1A4C0 5B0\ncamera World 1B2A0 0 matrix=10 fov=50\n"
                                               "characters World 1B7D8 entry=10 position=120,48,50 health=120,0,A8 most=120,0,AC\n"
                                               "mark \"Foes near\" icon=swords +hostile byte@6C=6,7\nmark People icon=ring byte@6C=0\n";
    const auto killing = memoryLines(killHead + "kill \"Foes near\"\n");
    CHECK(killing && killing->kill == "Foes near");
    CHECK(!memoryLines(killHead + "kill People\n") && error.contains("no +hostile mark line People"));
    CHECK(!memoryLines(killHead + "kill Foes near\n") && error.contains("kill <mark label>"));
    const auto hidden = memoryLines(killHead + "base Menus 48 8B 05 ?? ?? ?? ??\noverlayhide Menus CD bit:1\noverlayhide Menus AC bit:1\n");
    CHECK(hidden && hidden->overlayHides.size() == 2 && hidden->overlayHides[0].place.hops.back() == 0xCD && hidden->overlayHides[0].bit == 1);
    CHECK(!memoryLines(killHead + "base Menus 48 8B 05 ?? ?? ?? ??\noverlayhide Menus CD bit:8\n") && error.contains("overlayhide"));
    CHECK(!memoryLines(killHead + "base Menus 48 8B 05 ?? ?? ?? ??\noverlayhide Menus CD\n") && error.contains("overlayhide"));
    CHECK(!memoryLines("base Menus 48 8B 05 ?? ?? ?? ??\noverlayhide Menus CD bit:1\n") && error.contains("overlayhide lines need"));
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50\n") && error.contains("go together"));
    // The view from the character's eyes: on the menu's own page, its functions +code bases.
    const std::string eyesHead = killHead + "base Settle +code 48 8B C4\nbase PointOf +code 48 8B C5\nbase Targets +code 48 8B C6\n"
                                            "base FaceIt +code 48 8B C7\nbase Follow +code 48 8B C8\nbase SeeThrough +code 48 8B C9\n";
    const std::string eyesLine = "hold pausewand View shown=Settle,8 eyes=PointOf,12,10,-8", hero = " World 1A4C0 0\n";
    const auto eyes = memoryLines(eyesHead + eyesLine + " hide=300,20,18,24:0,2,14 masks=310,41:3,48:5 turn=Targets,1230,FaceIt,C0 "
                                                        "free=120,70,18:FF/120,B0:0 follow=Follow,40,210,220,224 fades=SeeThrough" + hero);
    using Hexes = std::vector<std::uint32_t>;
    const std::vector<std::pair<std::uint32_t, std::uint8_t>> masked{{0x41, std::uint8_t{8}}, {0x48, std::uint8_t{32}}};
    CHECK(eyes && eyes->holds.empty() && eyes->eyes && eyes->eyes->label == "View" && eyes->eyes->character.hops == Hexes({0x1A4C0, 0}));
    CHECK(eyes && eyes->eyes && eyes->eyes->shown == "Settle" && eyes->eyes->shownAt == 8 && eyes->eyes->point == "PointOf" && eyes->eyes->pointId == 12 &&
          eyes->eyes->ahead == 10 && eyes->eyes->up == -8);
    CHECK(eyes && eyes->eyes && eyes->eyes->model == 0x300 && eyes->eyes->parts == 0x20 && eyes->eyes->drawn == 0x18 && eyes->eyes->flags == 0x24 &&
          eyes->eyes->hidden == Hexes({0, 2, 14}) && eyes->eyes->masksAt == 0x310 &&
          eyes->eyes->masks == masked);
    CHECK(eyes && eyes->eyes && eyes->eyes->turn && eyes->eyes->turn->targets == "Targets" && eyes->eyes->turn->locked == 0x1230 &&
          eyes->eyes->turn->face == "FaceIt" && eyes->eyes->turn->at == 0xC0 && eyes->eyes->turn->free.size() == 2 &&
          eyes->eyes->turn->free[0].first == Hexes({0x120, 0x70, 0x18}) && eyes->eyes->turn->free[0].second == 0xFF && eyes->eyes->turn->free[1].second == 0);
    CHECK(eyes && eyes->eyes && eyes->eyes->follow && eyes->eyes->follow->function == "Follow" && eyes->eyes->follow->at == 0x40 &&
          eyes->eyes->follow->trails == 0x210 && eyes->eyes->follow->highest == 0x224 && eyes->eyes->fades == "SeeThrough");
    CHECK(memoryLines(eyesHead + eyesLine + hero));
    for (const char* wrong : {" hide=300,20,18:0", " hide=300,20,18,24", " hide=300,20,18,24:99", " masks=310", " masks=310,41:8", " turn=Targets,1230,FaceIt",
                              " free=120:0", " turn=Targets,1230,FaceIt,C0 free=120", " turn=Targets,1230,FaceIt,C0 free=120:0/", " follow=Follow,40,210,220", " lag=1"})
        CHECK(!memoryLines(eyesHead + eyesLine + wrong + hero) && error.contains("hold pausewand <label> shown="));
    CHECK(!memoryLines(eyesHead + "hold pausewand View shown=Settle,8 eyes=PointOf,12,90,8" + hero) && error.contains("hold pausewand <label>"));
    CHECK(!memoryLines(eyesHead + eyesLine + hero + eyesLine + hero) && error.contains("once"));
    CHECK(!memoryLines(eyesHead + "hold pausewand View shown=World,8 eyes=PointOf,12,10,8" + hero) && error.contains("base World is no function"));
    CHECK(!memoryLines(eyesHead + "hold pausewand View shown=Nowhere,8 eyes=PointOf,12,10,8" + hero) && error.contains("Nowhere"));
    CHECK(!memoryLines(overlayHead + "base Settle +code 48 8B C4\nbase PointOf +code 48 8B C5\n" + eyesLine + hero) && error.contains("needs the camera and position lines"));
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10\n") && error.contains("camera <place>"));
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 +zup\n") && error.contains("camera <place>"));
    CHECK(!memoryLines(overlayHead + "camera World 1B2A0 0 matrix=10 fov=50 near=1\n") && error.contains("camera <place>"));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=10 position=120 speed=4\n") && error.contains("characters <place>"));
    // friends=: the +friend marks' own list, from the same base.
    const std::string friendMark = "camera World 1B2A0 0 matrix=10 fov=50\nmark Allies icon=ring +friend byte@6C=9\n";
    const auto allied = memoryLines(overlayHead + friendMark + "characters World 1B7D8 entry=10 position=120 friends=1B7B0,8:18\n");
    CHECK(allied && allied->characters && allied->characters->friends && allied->characters->friends->place.base == "World" &&
          allied->characters->friends->place.hops == std::vector<std::uint32_t>({0x1B7B0, 8}) && allied->characters->friends->entry == 0x18);
    for (const std::string_view right : {"1B7B0:8", "1B7B0:1000"})
        CHECK(memoryLines(overlayHead + friendMark + "characters World 1B7D8 entry=10 position=120 friends=" + std::string(right) + "\n"));
    CHECK(!memoryLines(overlayHead + friendMark + "characters World 1B7D8 entry=4 position=120,48,50\n") && error.contains("characters <place>"));
    for (const std::string_view wrong : {"1B7B0", "1B7B0:4", "1B7B0:1001", ":8", "19x:8"})
        CHECK(!memoryLines(overlayHead + friendMark + "characters World 1B7D8 entry=10 position=120 friends=" + std::string(wrong) + "\n") && error.contains("friends="));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=4 position=120\n") && error.contains("characters <place>"));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=10 position=120 health=120,0,A8\n") && error.contains("health with most"));
    CHECK(!memoryLines(overlayHead + "characters World 1B7D8 entry=10 position=19x\n") && error.contains("characters <place>"));
    CHECK(!memoryLines(overlayHead + "mark Enemies +hostile byte@6C=6\n") && error.contains("an icon"));
    CHECK(!memoryLines(overlayHead + "mark Enemies icon=swords id%2=1\n") && error.contains("mark <label>"));
    CHECK(!memoryLines(overlayHead + "mark Enemies icon=swords\n") && error.contains("mark <label>"));
    CHECK(!memoryLines("camera Missing 0 matrix=10 fov=50\ncharacters Missing 0 entry=10 position=0\nmark A icon=ring byte@6C=6\n") &&
          error.contains("no base line names Missing"));

    // amount ... with: the same amount added to a second int (a level).
    const auto leveled = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\namount \"Vigor to add\" default=1 Data 8 3C with Data 8 68\n");
    CHECK(leveled && leveled->amounts.size() == 1 && leveled->amounts[0].with && leveled->amounts[0].with->hops.back() == 0x68 &&
          leveled->amounts[0].place.hops.back() == 0x3C);
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\namount V default=1 Data 8 3C with\n") && error.contains("[with"));

    // flags: a button setting event flags through the game's function.
    const std::string flagsHead = "base Flags 48 8B 3D ?? ?? ?? ??\nbase SetFlag +code 48 89 5C 24 08\nbase Tick +code 40 53\ntick Tick\n";
    const auto flagged = memoryLines(flagsHead + "flags world \"Reveal the map\" SetFlag Flags 62004-62006,82001\n");
    CHECK(flagged && flagged->flagButtons.size() == 1);
    if (flagged && flagged->flagButtons.size() == 1)
        CHECK(flagged->flagButtons[0].world && flagged->flagButtons[0].label == "Reveal the map" && flagged->flagButtons[0].function == "SetFlag" &&
              flagged->flagButtons[0].manager.base == "Flags" && flagged->flagButtons[0].flags == std::vector<std::uint32_t>({62004, 62005, 62006, 82001}));
    CHECK(!memoryLines(flagsHead + "flags B SetFlag Flags 5-3\n") && error.contains("a number or a range"));
    CHECK(!memoryLines("base Flags 48 8B 3D ?? ?? ?? ??\nbase SetFlag +code 48 89 5C 24 08\nflags B SetFlag Flags 5\n") &&
          error.contains("flags and talk lines need a tick line"));
    const auto highest = memoryLines(flagsHead + "flags B SetFlag Flags 4294967294-4294967295\n");
    CHECK(highest && highest->flagButtons.size() == 1 && highest->flagButtons[0].flags.size() == 2);
    CHECK(!memoryLines(flagsHead + "flags B SetFlag 5\n") && error.contains("flags [world]"));
    CHECK(!memoryLines(flagsHead + "flags B Flags Flags 5\n") && error.contains("no function"));
    CHECK(!memoryLines(flagsHead + "flags B Missing Flags 5\n") && error.contains("no base line names Missing"));
    // The free camera: the camera driven, the game's movement input, what is held while on; with the camera line.
    const std::string cameraHead = "base World 48 8B 05 ?? ?? ?? ??\nbase Field 48 8B 0D ?? ?? ?? ??\ncamera World 1B2A0 0 matrix=10 fov=50 +yup\n";
    const auto freeCam = memoryLines(cameraHead + "freecamera Field 20 D0\nfreecamera move World 1A4C0 588 C0\n"
                                                   "freecamera hold Field 20 C8 int:3\nfreecamera hold World 1A4C0 120 28 15A4 float:0\n");
    CHECK(freeCam && freeCam->freeCamera && freeCam->freeCamera->view.base == "Field" && freeCam->freeCamera->move.hops.size() == 3 &&
          freeCam->freeCamera->holds.size() == 2 && freeCam->freeCamera->holds[0].kind == xm::memory::Kind::Int &&
          freeCam->freeCamera->holds[0].value == 3 && freeCam->freeCamera->holds[1].kind == xm::memory::Kind::Float);
    CHECK(!memoryLines(cameraHead + "freecamera Field 20 D0\n") && error.contains("need a freecamera line"));
    const auto actioned = memoryLines(cameraHead + "freecamera Field 20 D0\nfreecamera move World 8\nfreecamera actions World 1A4C0 120 80 10 up:6 down:13 fast:5\n");
    CHECK(actioned && actioned->freeCamera->actions && actioned->freeCamera->up == 6 && actioned->freeCamera->down == 13 &&
          actioned->freeCamera->fast == 5 && actioned->freeCamera->actions->hops.size() == 4);
    CHECK(!memoryLines(cameraHead + "freecamera Field 20 D0\nfreecamera move World 8\nfreecamera actions World 10 up:64\n") && error.contains("0 to 63"));
    CHECK(!memoryLines(cameraHead + "freecamera Field 20 D0\nfreecameramove Field 8\n") && error.contains("unknown line kind")); // the older kinds: gone
    CHECK(!memoryLines("base Field 48 8B 0D ?? ?? ?? ??\nfreecamera Field 20 D0\nfreecamera move Field 8\n") && error.contains("camera line"));
    CHECK(!memoryLines(cameraHead + "freecamera Field 20 D0\nfreecamera move Field 8\nfreecamera hold Field 20 C8\n") && error.contains("freecamera hold"));
    CHECK(!memoryLines(cameraHead + "freecamera Missing 20\nfreecamera move Field 8\n") && error.contains("no base line names Missing"));
    CHECK(!memoryLines(cameraHead + "freecamera Field 20 D0\nfreecamera move Field 8\noverlayhide Field CD bit:1\n") &&
          error.contains("overlayhide lines need"));
    // talk: a button sending a talk event (open the chest) through the game's dispatcher.
    const auto talked = memoryLines(flagsHead + "talk \"Open the chest\" SetFlag 30\ntalk world Shop SetFlag 22 100 0.5\n");
    CHECK(talked && talked->talkButtons.size() == 2 && talked->talkButtons[0].event == 30 && talked->talkButtons[0].args.empty() &&
          !talked->talkButtons[0].world && talked->talkButtons[1].world && talked->talkButtons[1].args.size() == 2 &&
          !talked->talkButtons[1].args[0].real && talked->talkButtons[1].args[0].bits == 100 && talked->talkButtons[1].args[1].real);
    CHECK(!memoryLines(flagsHead + "talk A SetFlag\n") && error.contains("talk [world]"));
    CHECK(!memoryLines(flagsHead + "talk A SetFlag 30 x\n") && error.contains("no number"));
    CHECK(!memoryLines(flagsHead + "talk A Flags 30\n") && error.contains("no function"));
    const auto selling = memoryLines(flagsHead + "talkhandle Flags 1A4C0 8\ntalk Sell +player SetFlag 46 0 0\n");
    CHECK(selling && selling->talkButtons.at(0).player && selling->talkHandle && selling->talkHandle->base == "Flags");
    CHECK(!memoryLines(flagsHead + "talk Sell +player SetFlag 46\n") && error.contains("need a talkhandle line"));
    CHECK(!memoryLines(flagsHead + "talkhandle Missing 8\ntalk Sell +player SetFlag 46\n") && error.contains("no base line names Missing"));
    CHECK(!memoryLines("base SetFlag +code 48 89 5C 24 08\ntalk A SetFlag 30\n") && error.contains("need a tick line"));

    // The Summon page: the fields written in order, a keep after the game's function, Remove's fields.
    const std::string summonHead = catalogHead + "base World 48 8B 05 ?? ?? ?? ??\nbase Range +code 40 55 56\ntick Spawn\n"
                                                 "items Spirits names=10 kind=40000000 Goods byte@3E=7\n";
    CHECK(!memoryLines(catalogHead + "base World 48 8B 05 ?? ?? ?? ??\nitems Spirits names=10 kind=40000000 Goods byte@3E=7\n"
                                     "summoner Spirits World 1A4F0 0 20=int:1\n") &&
          error.contains("need a tick line"));
    const auto summoned = memoryLines(summonHead + "position World 1A4C0 120 48 50\narea World 1A4C0 5B0\n"
                                                   "summoner Spirits World 1A4F0 0 A0=position+1.5,0,1.5 3C=int:0 E0=int:{id} 20=int:{row@4}\n"
                                                   "summoner keep Range B5=byte:1 B7=byte:0 if 3C=int:0 E4=int:{id}\n"
                                                   "summoner remove World 1A4F0 0 28=byte:1\n");
    CHECK(summoned && summoned->summons.size() == 1 && summoned->summonKeep && summoned->unsummon);
    if (summoned && summoned->summons.size() == 1 && summoned->summonKeep && summoned->unsummon) {
        using Source = xm::memory::SummonField::Source;
        const xm::memory::Summon& summon = summoned->summons[0];
        CHECK(summon.group == "Spirits" && summon.place.hops == std::vector<std::uint32_t>({0x1A4F0, 0}) && summon.fields.size() == 4);
        CHECK(summon.fields.size() == 4 && summon.fields[0].source == Source::Position && summon.fields[0].at == 0xA0 &&
              summon.fields[0].moved[0] == 1.5f && summon.fields[0].moved[2] == 1.5f && summon.fields[1].source == Source::Number &&
              summon.fields[1].number == 0 && summon.fields[2].source == Source::Id && summon.fields[3].source == Source::RowInt &&
              summon.fields[3].rowAt == 4);
        CHECK(summoned->summonKeep->function == "Range" && summoned->summonKeep->fields.size() == 2 &&
              summoned->summonKeep->fields[0].kind == xm::memory::Kind::Byte && summoned->summonKeep->conditions.size() == 2 &&
              summoned->summonKeep->conditions[1].source == Source::Id);
        CHECK(summoned->unsummon->fields.size() == 1 && summoned->unsummon->fields[0].at == 0x28 && summoned->unsummon->fields[0].number == 1);
    }
    CHECK(!memoryLines(summonHead + "summoner Other World 1A4F0 0 20=int:1\n") && error.contains("no items line of that group"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 A0=position\n") && error.contains("needs a position line"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0\n") && error.contains("summoner <Group>"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=float:{id}\n") && error.contains("not a field"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=int:{row@x}\n") && error.contains("not a field"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 A0=position+1,2\n") && error.contains("not a field"));
    CHECK(!memoryLines(summonHead + "summoner remove World 1A4F0 0 28=byte:1\n") && error.contains("need a summoner line"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=int:{id}\nsummoner remove World 1A4F0 0 A0=position\n") &&
          error.contains("summoner remove: position needs a position line"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=int:{id}\nsummoner keep Range B5=byte:1\n") &&
          error.contains("summoner keep <function>"));
    // Foes: the characters of the map files, summoned through a spirit's summon.
    const std::string foesLines = "treasurefiles /map/m{a}_{b}_{c}_{d}.msb.dcx 60 42 36 0\nfoes magic=MSB lists=10 parts=5 kind=C:2 data=68 think=8 npc=C\n";
    const std::string spiritLine = "summoner Spirits World 1A4F0 0 20=int:{id}\n";
    const auto foes = memoryLines(summonHead + spiritLine + foesLines +
                                  "foes summon bosses=Bosses enemies=Enemies ash=200000 buddy=AllyTable:20000000:8:C npc=FoeTable team=133:47 "
                                  "life=24:1000 names=18:900000000:10000:1000\n");
    CHECK(foes && foes->foes && foes->foeSummon);
    CHECK(!memoryLines(summonHead + spiritLine + foesLines + "foesummon bosses=B\n") && !memoryLines(summonHead + "unsummon World 1A4F0 0 28=byte:1\n")); // the older kinds: gone
    if (foes && foes->foes && foes->foeSummon) {
        CHECK(foes->foes->parts == 5 && foes->foes->kindAt == 0xC && foes->foes->kind == 2 && foes->foes->data == 0x68 && foes->foes->think == 8 &&
              foes->foes->npc == 0xC);
        const xm::memory::FoeSummon& summon = *foes->foeSummon;
        CHECK(summon.bosses == "Bosses" && summon.ashes == std::vector<std::uint32_t>{200000} && summon.buddy == 20000000 && summon.scaleLife == 0 && summon.buddyTable == "AllyTable" &&
              summon.buddyNpc == 8 && summon.buddyThink == 0xC && summon.npcTable == "FoeTable" && summon.teamAt == 0x133 && summon.ally == 47 &&
              summon.lifeAt == 0x24 && summon.boss == 1000 && summon.nameCategory == 18 && summon.nameBase == 900000000 &&
              summon.modelDivisor == 10000 && summon.modelStep == 1000);
    }
    // An ash a mod put in another's place, and a health scaled by a row's.
    const auto modded = memoryLines(summonHead + spiritLine + foesLines +
                                    "foes summon bosses=B enemies=E ash=3,1 buddy=B:30:8:C npc=N team=133:47 life=24:1000:213:2500 names=18:9:10000:1000\n");
    CHECK(modded && modded->foeSummon->ashes == (std::vector<std::uint32_t>{3, 1}) &&
          modded->foeSummon->scaleRow == 213 && modded->foeSummon->scaleLife == 2500);
    for (const char* wrong : {"ash=3, buddy=B:30:8:C npc=N team=133:47 life=24:1000", "ash=3 buddy=B:30:8:C npc=N team=133:47 life=24:1000:213",
                              "ash=3 buddy=B:30:8:C npc=N team=133:47 life=24:1000:213:0"})
        CHECK(!memoryLines(summonHead + spiritLine + foesLines + "foes summon bosses=B enemies=E " + wrong + " names=18:9:10000:1000\n") &&
              error.contains("foes summon bosses="));
    CHECK(!memoryLines(summonHead + "foes magic=MSB lists=10 parts=5 kind=C:2 data=68 think=8 npc=C\n") && error.contains("foes: needs treasurefiles"));
    const auto foesPictured = memoryLines(summonHead + spiritLine + foesLines +
                                      "foes summon bosses=B enemies=E ash=1 buddy=B:2:8:C npc=N team=133:47 life=24:1000 names=18:9:10000:1000\n"
                                      "foes pictures 2100=200000 4750=2950\n");
    CHECK(foesPictured && foesPictured->foePictures.size() == 2 && (foesPictured->foePictures[1] == std::pair<std::uint32_t, std::uint32_t>(4750, 2950)));
    CHECK(!memoryLines(summonHead + "foes pictures 2100=200000\n") && error.contains("foes pictures: needs a foes summon"));
    CHECK(!memoryLines(summonHead + "foes pictures 2100\n") && error.contains("foes pictures <model>=<row>"));
    CHECK(!memoryLines(summonHead + foesLines + "foes summon bosses=B enemies=E ash=1 buddy=B:2:8:C npc=N team=133:47 life=24:1000 names=18:9:10000:1000\n") &&
          error.contains("foes summon: needs"));
    CHECK(!memoryLines(summonHead + "foes magic=MSB lists=10 parts=5 kind=C:2 data=68 think=8\n") && error.contains("foes magic="));
    CHECK(!memoryLines(summonHead + spiritLine + foesLines +
                       "foes summon bosses=B enemies=E ash=1 buddy=B:2:8 npc=N team=133:47 life=24:1000 names=18:9:10000:1000\n") &&
          error.contains("foes summon bosses="));
    CHECK(!memoryLines(summonHead + spiritLine + foesLines +
                       "foes summon bosses=B enemies=E ash=1 buddy=B:2:8:C npc=N team=133:300 life=24:1000 names=18:9:10000:1000\n") &&
          error.contains("foes summon bosses=")); // a team is a byte
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=int:{id}\nsummoner keep World B5=byte:1 if 3C=int:0\n") &&
          error.contains("no function"));
    CHECK(!memoryLines(summonHead + "summoner Spirits World 1A4F0 0 20=int:{id}\nsummoner keep Missing B5=byte:1 if 3C=int:0\n") &&
          error.contains("no base line names Missing"));
    // The Inventory page: the entries' place and form, and how many are used.
    const auto carried = memoryLines(catalogHead + "items X names=10 kind=0 Goods\n"
                                                   "inventory size=24 item=4 quantity=8 levels=100 Texts 8 418\ninventorycount Texts 8 420\n");
    CHECK(carried && carried->inventory && carried->inventory->size == 24 && carried->inventory->item == 4 &&
          carried->inventory->quantity == 8 && carried->inventory->levels == 100 && carried->inventory->entries.hops.back() == 0x418 &&
          carried->inventoryCount && carried->inventoryCount->hops.back() == 0x420);
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ninventory size=24 item=4 quantity=8 Texts 8 418\n") &&
          error.contains("go together"));
    const auto stored = memoryLines(catalogHead + "items X names=10 kind=0 Goods\ninventory size=24 item=4 quantity=8 Texts 8 418\n"
                                                  "inventorycount Texts 8 420\nstorage Texts 8 8D0 10\nstoragecount Texts 8 8D0 18\n");
    CHECK(stored && stored->storage && stored->storage->hops.back() == 0x10 && stored->storageCount &&
          stored->storageCount->hops.back() == 0x18);
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ninventory size=8 item=4 quantity=8 Texts 8\ninventorycount Texts 8\n") &&
          error.contains("lie in the entry"));
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ninventory size=24 item=FFFFFFFE quantity=8 Texts 8\ninventorycount Texts 8\n") &&
          error.contains("lie in the entry")); // no wrap past 32 bits
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ninventory size=99999 item=4 quantity=8 Texts 8\ninventorycount Texts 8\n") &&
          error.contains("lie in the entry"));
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods digit20=0\n") && error.contains("filter"));
    const auto ticked = memoryLines(catalogHead + "items X names=10 kind=0 Goods\ntick Spawn\n");
    CHECK(ticked && ticked->tick == "Spawn");
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ntick Texts\n") && error.contains("tick: base Texts is no function"));
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\ntick Nowhere\n") && error.contains("no base line names Nowhere"));
    // The items' pictures: the archives, the container and each picture's name; a group's icon field.
    const auto pictured = memoryLines(catalogHead + "items X names=10 kind=0 icon=2C Goods\narchives Data0 Data1\n"
                                                    "pictures /menu/a.tpfbhd /menu/a.tpfbdt Icon_{icon:5}.tpf.dcx\n");
    CHECK(pictured && pictured->items.at(0).icon == 0x2Cu && pictured->archives == std::vector<std::string>({"Data0", "Data1"}) &&
          pictured->pictures && pictured->pictures->data == "/menu/a.tpfbdt");
    CHECK(xm::memory::pictureName("Icon_{icon:5}.tpf.dcx", 42) == "Icon_00042.tpf.dcx" &&
          xm::memory::pictureName("{icon}.dds", 123456) == "123456.dds");
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\npictures a b c\n") && error.contains("pictures"));
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods\npictures a b Icon_{icon}.dds\n") && error.contains("archives line"));
    CHECK(xm::memory::unnamed(u"") && xm::memory::unnamed(u"[ERROR]") && xm::memory::unnamed(u" \n") && !xm::memory::unnamed(u"Dague"));
    CHECK(xm::memory::leveled(u"Tyché +10") && !xm::memory::leveled(u"Pierre de forge (1)") && !xm::memory::leveled(u"+3"));
    CHECK(!memoryLines(catalogHead + "items X names=10 kind=0 Goods byte@3E\n") && error.contains("filter"));
    CHECK(!memoryLines("base Texts 48 8B 3D ?? ?? ?? ??\nmessages Texts 8 0\nitems X names=10 kind=0 Goods\n") &&
          error.contains("need messages, params and give"));
    CHECK(!memoryLines("base Items 48 8B 0D ?? ?? ?? ??\nbase Texts 48 8B 3D ?? ?? ?? ??\nmessages Texts 8\nparams Texts\n"
                       "give Items Items\nitems X names=10 kind=0 Goods\n") && error.contains("no function"));
}

// A map file's treasures (an MSB as the archives hold it: offsets where memory has pointers) and the files a
// treasurefiles line names.
static void memoryMapFiles()
{
    std::vector<std::uint8_t> file(0x400, 0);
    const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(file.data() + at, &v, 4); };
    const auto put64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(file.data() + at, &v, 8); };
    std::memcpy(file.data(), "MSB ", 4);
    // Six lists from 0x10: models (none), events (one), three more (none), parts (one); each count plus one, then the next.
    constexpr std::size_t kEvent = 0x200, kPart = 0x300;
    std::size_t list = 0x10;
    for (int k = 0; k < 6; ++k) {
        const bool one = k == 1 || k == 5;
        put32(list + 4, one ? 2 : 1);
        if (one)
            put64(list + 0x10, k == 1 ? kEvent : kPart);
        const std::size_t next = list + 0x10 + (one ? 8 : 0);
        put64(next, k == 5 ? 0 : next + 8);
        list = next + 8;
    }
    put32(kEvent + 0xC, 4);      // a treasure
    put64(kEvent + 0x20, 0x40);  // its data, from the event
    put32(kEvent + 0x40 + 8, 0); // the first part
    put32(kEvent + 0x40 + 0x10, 1042360010);
    put64(kPart, 0x60); // its name, from the part
    const char16_t name[] = u"OBJ012_630_9000";
    std::memcpy(file.data() + kPart + 0x60, name, sizeof name);
    const float position[] = {1.5f, -2, 3};
    std::memcpy(file.data() + kPart + 0x20, position, sizeof position);
    xm::memory::Treasures line{"MSB ", 0x10, 1, 5, 0xC, 4, 0x20, 8, 0x10, "LotTable_map", 0x80, 0x20};
    const auto found = xm::memory::fileTreasures(file, line);
    CHECK(found.size() == 1);
    if (found.size() == 1)
        CHECK(found[0].part == "OBJ012_630_9000" && found[0].lot == 1042360010 && found[0].position[0] == 1.5f && found[0].position[2] == 3);
    // A part the scripts give a lot at, by its entity number: beside the event's own.
    put64(kPart + 0x60, 0xC0); // the offset of its data... over its name's first letters: moved
    put64(kPart, 0x80);
    std::memcpy(file.data() + kPart + 0x80, name, sizeof name);
    put32(kPart + 0xC0, 7300);
    line.entity = 0x60;
    line.given = {{7299, 1}, {7300, 900}};
    const auto withGiven = xm::memory::fileTreasures(file, line);
    CHECK(withGiven.size() == 2 && withGiven[1].lot == 900 && withGiven[1].part == "OBJ012_630_9000" && withGiven[1].position[1] == -2);
    line.given = {{7299, 1}};
    CHECK(xm::memory::fileTreasures(file, line).size() == 1);
    put64(kPart + 0x60, 0); // a part without entity data: given nothing, whatever its start reads as
    line.given = {{0x80, 900}, {1, 900}};
    CHECK(xm::memory::fileTreasures(file, line).size() == 1);
    line.position = 0; // no position: not read from files
    CHECK(xm::memory::fileTreasures(file, line).empty());
    // The same part a character: its data from the part, there its AI and its character.
    put32(kPart + 0xC, 2);
    put64(kPart + 0x68, 0xA0);
    put32(kPart + 0xA0 + 8, 32510900);
    put32(kPart + 0xA0 + 0xC, 32510010);
    const xm::memory::Foes foesLine{"MSB ", 0x10, 5, 0xC, 2, 0x68, 8, 0xC};
    const auto foes = xm::memory::fileFoes(file, foesLine);
    CHECK(foes.size() == 1 && foes[0].think == 32510900 && foes[0].npc == 32510010);
    CHECK(xm::memory::fileFoes(file, {"MSB ", 0x10, 5, 0xC, 13, 0x68, 8, 0xC}).empty()); // another kind of part
    line.position = 0x20;
    file[0] = 'X'; // another kind of file
    CHECK(xm::memory::fileTreasures(file, line).empty() && xm::memory::fileFoes(file, foesLine).empty());

    const xm::memory::TreasureFiles files{"/map/m{a}_{b}_{c}_{d}.msb.dcx", {{{{60, 60}}, {{42, 43}}, {{36, 36}}, {{0, 0}}}}};
    const auto names = xm::memory::treasureFileNames(files);
    CHECK(names.size() == 2 && names[0].first == "/map/m60_42_36_00.msb.dcx" && names[0].second == 0x3C2A2400u &&
          names[1].first == "/map/m60_43_36_00.msb.dcx");
    std::string error;
    const auto parsed = xm::memory::parseManifest("game G\nexe G.exe\nengine memory\ntreasurefiles /map/m{a}_{b}_{c}_{d}.msb.dcx 10-45 0-30 0,2,5-7 0\n", error);
    CHECK(parsed && parsed->treasureFiles.size() == 1 && parsed->treasureFiles[0].ranges[2].size() == 3 &&
          (parsed->treasureFiles[0].ranges[2][2] == std::pair<std::uint32_t, std::uint32_t>(5, 7)));
    CHECK(!xm::memory::parseManifest("game G\nexe G.exe\nengine memory\ntreasurefiles /map/m{a}_{b}.msb.dcx 10 0 0 0\n", error));
    CHECK(!xm::memory::parseManifest("game G\nexe G.exe\nengine memory\ntreasurefiles /map/m{a}_{b}_{c}_{d}.msb.dcx 10 0 0 100\n", error));
}

static void memoryManifest()
{
    std::string error;
    const auto memoryLines = [&](const std::string& lines) {
        return xm::memory::parseManifest("game G\nexe G.exe\nengine memory\n" + lines, error);
    };
    const auto parsed = memoryLines("base Data 48 8B 05 ?? ?? ?? ?? 48 85 C0\nbase Flags disp=2 next=6 80 3D ?? ?? ?? ?? 00\n"
                                    "hold \"No death\" Flags+1 byte:1\nhold Fast Data 8 F0 float:2.5\n"
                                    "show Runes int Data 8 6C\namount Runes default=1000 Data 8 6C\n");
    CHECK(parsed);
    if (parsed) {
        CHECK(parsed->bases.size() == 2 && parsed->bases[0].displacement == 3 && parsed->bases[0].next == 7 &&
              parsed->bases[1].displacement == 2 && parsed->bases[1].next == 6);
        const auto& death = parsed->holds.at(0);
        CHECK(death.label == "No death" && death.place.base == "Flags" && death.place.offset == 1 && death.place.hops.empty() &&
              death.kind == xm::memory::Kind::Byte && death.value == 1);
        const auto& fast = parsed->holds.at(1);
        CHECK(fast.kind == xm::memory::Kind::Float && fast.value == std::bit_cast<std::uint32_t>(2.5f) &&
              fast.place.hops == std::vector<std::uint32_t>({0x8, 0xF0}));
        CHECK(parsed->shows.at(0).kind == xm::memory::Kind::Int && parsed->amounts.at(0).amount == "1000" &&
              parsed->amounts.at(0).place.hops.back() == 0x6C);
        // Data at 0x1000 points at 0x2000, whose 8th byte points at 0x3000: the runes at 0x306C.
        const std::map<std::uintptr_t, std::uintptr_t> memory{{0x1000, 0x2000}, {0x2008, 0x3000}};
        const auto readPointer = [&](std::uintptr_t at) -> std::optional<std::uintptr_t> {
            const auto found = memory.find(at);
            return found == memory.end() ? std::nullopt : std::optional(found->second);
        };
        CHECK(xm::memory::follow(0x1000, parsed->shows[0].place, readPointer) == 0x306C);
        CHECK(xm::memory::follow(0x5000, parsed->holds[0].place, readPointer) == 0x5001); // no hop: the global itself
        CHECK(!xm::memory::follow(0x1100, parsed->shows[0].place, readPointer));          // nothing there yet
        CHECK(xm::memory::baseAddress(0x400, parsed->bases[0], -0x10) == 0x400 + 7 - 0x10);
    }
    // storage: with storagecount and the inventory lines.
    CHECK(!memoryLines("base D 48 8B 05 ?? ?? ?? ??\nstorage D 8 8D0 10\n") && error.contains("storage and storagecount go together"));
    CHECK(!memoryLines("base D 48 8B 05 ?? ?? ?? ??\nstorage D 8 8D0 10\nstoragecount D 8 8D0 18\n") &&
          error.contains("with the inventory lines"));
    CHECK(!memoryLines("storagecount\n") && error.contains("storagecount <base>"));

    // fov: degrees added to a float of every row of a table.
    const auto viewed = memoryLines("base Params 48 8B 0D ?? ?? ?? ??\nparams Params 18\nfov CameraTable 14\n");
    CHECK(viewed && viewed->fov && viewed->fov->table == "CameraTable" && viewed->fov->at == 0x14);
    CHECK(!memoryLines("fov CameraTable 14\n") && error.contains("fov needs a params line"));
    CHECK(!memoryLines("base Params 48 8B 0D ?? ?? ?? ??\nparams Params 18\nfov CameraTable\n") && error.contains("fov <Table> <hex>"));

    // patch: bytes written into the game's code at a +code base, while on.
    const std::string patchHead = "base Loss +code B0 01 ?? 8B ?? E8 ?? ?? ?? ??\nbase Data 48 8B 05 ?? ?? ?? ??\n";
    const auto patched = memoryLines(patchHead + "patch \"Keep runes on death\" Loss+5 90 90 90 90 90\n");
    CHECK(patched && patched->patches.size() == 1);
    if (patched && patched->patches.size() == 1)
        CHECK(patched->patches[0].label == "Keep runes on death" && patched->patches[0].place.base == "Loss" &&
              patched->patches[0].place.offset == 5 && patched->patches[0].bytes == std::vector<std::uint8_t>(5, 0x90));
    CHECK(!memoryLines(patchHead + "patch P Data+5 90\n") && error.contains("is no code"));
    CHECK(!memoryLines(patchHead + "patch P Loss+5 9\n") && error.contains("is no byte"));
    CHECK(!memoryLines(patchHead + "patch P Loss+5\n") && error.contains("patch <label>"));
    CHECK(!memoryLines(patchHead + "patch P Missing+5 90\n") && error.contains("no base line names Missing"));

    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice Brews factors=1,2 rows=30:Brew_ World float@18\n") && error.contains("rows="));
    // patch pausewand: the switch on the menu's own page.
    const auto logos = memoryLines("base Logos +code 48 85 D2 74 07\npatch pausewand \"Skip intro logos\" Logos+3 90 90\npatch Other Logos 90\n");
    CHECK(logos && logos->patches.size() == 2 && logos->patches[0].pausewand && logos->patches[0].label == "Skip intro logos" &&
          !logos->patches[1].pausewand);
    // A signature that stops before the bytes replaced: refused, for this kit's patches as for the others'.
    CHECK(!memoryLines("base Logos +code 48 85 D2\npatch Skip Logos+2 90 90\n") && error.contains("past the signature of base Logos"));
    // patch world +menuopen: on the World page, written while the menu is open.
    const auto paused = memoryLines("base Pause +code 0F 84\npatch world \"Pause with the menu\" +menuopen Pause 0F 85\n");
    CHECK(paused && paused->patches.size() == 1 && paused->patches[0].world && paused->patches[0].menuOpen && !paused->patches[0].pausewand);
    const auto wide = memoryLines("base Bars +code 74 4F\npatch pausewand \"Remove black bars\" +fullwidth Bars EB\n");
    CHECK(wide && wide->patches.size() == 1 && wide->patches[0].fullWidth && wide->patches[0].pausewand && !wide->patches[0].menuOpen);
    const auto menuSlowed = memoryLines("base Speed 48 8B 05 ?? ?? ?? ??\nhold world Pause +menuopen Speed 2CC float:0.001\n");
    CHECK(menuSlowed && menuSlowed->holds.size() == 1 && menuSlowed->holds[0].menuOpen && menuSlowed->holds[0].world);
    // raise bit:<n>: one bit of a byte.
    const auto oneBit = memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise Parry +lower FoeBlows bit:1@15A=0\n");
    CHECK(oneBit && oneBit->raises.size() == 1 && oneBit->raises[0].fields[0].mask == 2 && oneBit->raises[0].fields[0].at == 0x15A && oneBit->raises[0].fields[0].value == 0);
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise Parry +lower FoeBlows bit:8@15A=0\n"));
    // choice events=: how long animation events last; lines of one label share their factors.
    const std::string windowHead = "base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice Window factors=1,2 events=1000:1:64 P 10 8\n";
    const auto window = memoryLines(windowHead + "choice Window factors=1,2 Weapons u16@C6\n");
    CHECK(window && window->multipliers.size() == 2 && window->multipliers[0].events && window->multipliers[0].events->files == 1000 &&
          window->multipliers[0].events->type == 1 && window->multipliers[0].events->first == 64 && !window->multipliers[1].events);
    CHECK(!memoryLines(windowHead + "choice Window factors=1,3 Weapons u16@C6\n") && error.contains("different factors"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nchoice Window factors=1,2 events=1000:1 P 10 8\n") && error.contains("events="));
    {
        // An animation events file: one animation, two events, the second of the type and first int looked for.
        std::vector<std::uint8_t> file(0x100);
        constexpr std::uint64_t kAt = 0x10000;
        const auto put = [&](std::size_t at, auto value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
        put(0, 0x20454154u), put(8, 0x1000Du), put(0x54, 1u), put(0x58, kAt + 0x60);
        put(0x60, std::uint64_t{40000}), put(0x68, kAt + 0x70);                       // the animation
        put(0x70, kAt + 0xA0), put(0x90, 2u);                                         // its events, their count
        put(0xA0, 0.5f), put(0xA8, 0.75f), put(0xB0, kAt + 0xE0);                      // the first
        put(0xB8, 0.25f), put(0xC0, 0.5f), put(0xC8, kAt + 0xF0);                      // the second
        put(0xE0, 0u), put(0xE8, kAt + 0xDC), put(0xF0, 1u), put(0xF8, kAt + 0xDC), put(0xDC, 64);
        const auto events = xm::memory::timedEvents(file, kAt, 1, 64);
        CHECK(events.size() == 1 && events[0].endAt == kAt + 0xC0 && events[0].from == 0.25f && events[0].to == 0.5f);
        CHECK(xm::memory::timedEvents(file, kAt, 1, 65).empty());
        put(0x54, 0xFFFFFFFFu), put(0x90, 0xFFFFFFFFu); // counts past the file: stops at its end
        CHECK(xm::memory::timedEvents(file, kAt, 1, 64).size() >= 1);
        CHECK(xm::memory::timedEvents(std::span(file).first(0x20), kAt, 1, 64).empty());
    }
    // raise +all: the fields at 0 raised too.
    const auto everyRow = memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise \"No stagger\" +all FoeBlows byte@15B=13\n");
    CHECK(everyRow && everyRow->raises.at(0).all && !everyRow->raises[0].lower);
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X +all above=1 FoeBlows byte@15B=13\n") && error.contains("+all"));
    // raise: a table's fields raised, with params; above= keeps unique rows unique.
    const auto raised = memoryLines("base Params 48 8B 0D ?? ?? ?? ??\nparams Params 18\n"
                                    "raise \"Unlimited inventory\" above=1 GoodsTable u16@3A=999 byte@4=7\n");
    CHECK(raised && raised->raises.size() == 1);
    if (raised && raised->raises.size() == 1) {
        const xm::memory::Raise& raise = raised->raises[0];
        CHECK(raise.label == "Unlimited inventory" && raise.table == "GoodsTable" && raise.above == 1 && raise.fields.size() == 2);
        using Width = xm::memory::TableField::Width;
        CHECK(raise.fields.size() == 2 && raise.fields[0].width == Width::U16 && raise.fields[0].at == 0x3A && raise.fields[0].value == 999 &&
              raise.fields[1].width == Width::Byte && raise.fields[1].at == 4 && raise.fields[1].value == 7 && !raise.lower);
    }
    // +lower, int and float fields: free prices, weightless items.
    const auto lowered = memoryLines("base Params 48 8B 0D ?? ?? ?? ??\nparams Params 18\n"
                                     "raise Free +lower ShopTable int@4=0 float@10=0.5 int@8=-1\n");
    CHECK(lowered && lowered->raises.size() == 1);
    if (lowered && lowered->raises.size() == 1) {
        using Width = xm::memory::TableField::Width;
        const xm::memory::Raise& raise = lowered->raises[0];
        CHECK(raise.lower && raise.fields.size() == 3 && raise.fields[0].width == Width::Int && raise.fields[0].value == 0 &&
              raise.fields[1].width == Width::Float && std::bit_cast<float>(raise.fields[1].value) == 0.5f && raise.fields[1].size() == 4 &&
              std::bit_cast<std::int32_t>(raise.fields[2].value) == -1);
        // below: signed ints, floats, unsigned bytes.
        CHECK(xm::memory::below(raise.fields[0], std::bit_cast<std::uint32_t>(-1), 0) && !xm::memory::below(raise.fields[0], 0, std::bit_cast<std::uint32_t>(-1)));
        CHECK(xm::memory::below(raise.fields[1], std::bit_cast<std::uint32_t>(0.25f), std::bit_cast<std::uint32_t>(0.5f)));
        const xm::memory::TableField byte{Width::Byte, 0, 0};
        CHECK(xm::memory::below(byte, 0, 255) && !xm::memory::below(byte, 255, 0));
        // scaled: rounded, kept within the width.
        CHECK(xm::memory::scaled(raise.fields[0], 7, 1.5f) == 11 && std::bit_cast<std::int32_t>(xm::memory::scaled(raise.fields[0], std::bit_cast<std::uint32_t>(-4), 2.0f)) == -8);
        CHECK(xm::memory::scaled(raise.fields[0], 2000000000, 2.0f) == static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()));
        CHECK(xm::memory::scaled(byte, 200, 2.0f) == 255 && std::bit_cast<float>(xm::memory::scaled(raise.fields[1], std::bit_cast<std::uint32_t>(1.5f), 2.0f)) == 3.0f);
    }
    CHECK(!memoryLines("raise X GoodsTable u16@3A=999\n") && error.contains("need a params line"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X above=1 +lower T int@4=0\n") && error.contains("no above="));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X T int@4=x\n") && error.contains("int@<hex>"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X T long@4=1\n"));
    // write: a button writing numbers (the hour the game goes to); hold on the World page.
    const auto timed = memoryLines("base Time 48 8B 05 ?? ?? ?? ??\nwrite world Morning Time 0 28=int:6 2C=int:0\nhold world \"Freeze time\" Time 0 38 float:0\n");
    CHECK(timed && timed->writes.size() == 1 && timed->holds.size() == 1);
    if (timed && timed->writes.size() == 1 && timed->holds.size() == 1) {
        const xm::memory::Write& write = timed->writes[0];
        CHECK(write.world && write.label == "Morning" && write.fields.size() == 2 && write.fields[0].at == 0x28 && write.fields[0].number == 6 &&
              write.fields[1].at == 0x2C && timed->holds[0].world);
    }
    CHECK(!memoryLines("base Time 48 8B 05 ?? ?? ?? ??\nwrite Morning Time 0 28=int:{id}\n") && error.contains("numbers only"));
    CHECK(!memoryLines("base Time 48 8B 05 ?? ?? ?? ??\nwrite Morning Time 0\n") && error.contains("write [world]"));
    // A choice of factors over a table's field: the runes each foe gives.
    const auto runes = memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice Runes factors=1,2,5 FoeTable int@2C\n");
    CHECK(runes && runes->multipliers.size() == 1 && runes->multipliers[0].table == "FoeTable" &&
          runes->multipliers[0].fields.size() == 1 && runes->multipliers[0].fields[0].width == xm::memory::TableField::Width::Int &&
          runes->multipliers[0].fields[0].at == 0x2C);
    const auto damage = memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice Damage factors=1,2 HeroBlows u16@3E u16@40 u16@156\n");
    CHECK(damage && damage->multipliers.at(0).fields.size() == 3 && damage->multipliers[0].fields[2].at == 0x156 &&
          damage->multipliers[0].fields[2].width == xm::memory::TableField::Width::U16);
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice Damage factors=1,2 HeroBlows u16@3E P\n") && error.contains("choice"));
    CHECK(!memoryLines("choice Runes factors=1,2,5 FoeTable int@2C\n") && error.contains("needs a params line"));
    // from=: only the rows another table's kept rows name (the effects consumables give).
    const auto lasting = memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\n"
                                     "choice Lasting factors=1,2 from=GoodsTable:int@4 EffectTable float@8 byte@3E=0 byte@3F=2\n");
    CHECK(lasting && lasting->multipliers.at(0).from && lasting->multipliers[0].from->table == "GoodsTable" &&
          lasting->multipliers[0].from->field.at == 4 && lasting->multipliers[0].from->filters.size() == 2 &&
          lasting->multipliers[0].fields.size() == 1 && lasting->multipliers[0].fields[0].at == 8);
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice L factors=1,2 EffectTable float@8 byte@3E=0\n") && error.contains("from="));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice L factors=1,2 from=Goods:float@4 EffectTable float@8\n") && error.contains("from="));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nchoice L factors=1,2 from=Goods:int@4 EffectTable float@8 x=1\n") && error.contains("not a filter"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable\n") && error.contains("raise <label>"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable byte@4=300\n") && error.contains("0 to 255"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable u16@3A=1,2\n") && error.contains("u16@"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable id%2=1\n"));
    // A field raised twice (one line or two, bytes overlapping): refused, its own could not be given back.
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable byte@4=7 byte@4=9\n") &&
          error.contains("another raise already changes"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable u16@3A=9\nraise Y GoodsTable byte@3B=7\n") &&
          error.contains("another raise already changes"));
    CHECK(memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X GoodsTable u16@3A=9\nraise Y OtherParam u16@3A=7 byte@3C=1\n"));
    CHECK(!memoryLines("base P 48 8B 0D ?? ?? ?? ??\nparams P\nraise X above=x GoodsTable u16@3A=9\n") &&
          error.contains("above is a whole number"));

    const auto placed = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 1A4C0 120 48 50\narea World 1A4C0 5B0\n");
    CHECK(placed && placed->position && placed->area && placed->position->hops == std::vector<std::uint32_t>({0x1A4C0, 0x120, 0x48, 0x50}) &&
          placed->area->hops.back() == 0x5B0);
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 1A4C0 70\n") && error.contains("go together"));
    const auto located = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 1A4C0 120 48 50\narea World 1A4C0 5B0\n"
                                     "located World 1A4C0 5A0\n");
    CHECK(located && located->located && located->located->hops.back() == 0x5A0 && located->tile == 0);
    const auto multiplied = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice Speed factors=1,1.5,2 World 1A4C0 120 28 15A4\n");
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nmultiplier Speed 1,1.5,2 World 70\n")); // the older form: gone
    CHECK(multiplied && multiplied->multipliers.size() == 1 && multiplied->multipliers[0].factors == std::vector<float>({1.0f, 1.5f, 2.0f}) &&
          multiplied->multipliers[0].place.hops.back() == 0x15A4);
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice Speed factors=2,3 World 70\n") && error.contains("choice"));
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice Speed factors=1,2\n") && error.contains("choice"));
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice Speed factors=0,1,2 World 70\n") && error.contains("choice"));
    const auto slowed = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nchoice world \"Game speed\" factors=0.25,0.5,1,2,4 World 2CC\n");
    CHECK(slowed && slowed->multipliers.at(0).world && slowed->multipliers[0].label == "Game speed" &&
          slowed->multipliers[0].factors.front() == 0.25f && multiplied && !multiplied->multipliers[0].world);
    const auto tiled = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 70\narea tile=256 World 1A4C0 5B0\n");
    CHECK(tiled && tiled->tile == 256 && tiled->area->hops.back() == 0x5B0);
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 70\narea tile=0 World 5B0\n") && error.contains("above 0"));
    const auto opened = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 70\narea tile=256 open=1D,1E World 1A4C0 5B0\n");
    CHECK(opened && opened->movesIn(0x1E) && !opened->movesIn(0x1F) && opened->area->hops.size() == 2 && tiled && !tiled->movesIn(0x1D));
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 70\narea tile=256 open=1D, World 5B0\n") && error.contains("open="));
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\nlocated World 1A4C0 5A0\n") && error.contains("needs a position"));
    const auto titled = memoryLines("base World 48 8B 05 ?? ?? ?? ??\nposition World 1A4C0 120 48 50\narea World 1A4C0 5B0\ntitle World A0\n");
    CHECK(titled && titled->title && titled->title->hops.back() == 0xA0 && !titled->located);
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\ntitle World A0\n") && error.contains("needs a position"));
    CHECK(!memoryLines("base World 48 8B 05 ?? ?? ?? ??\narea Nowhere 5B0\nposition World 70\n") && error.contains("no base line names Nowhere"));
    CHECK(!memoryLines("show Runes int Nowhere 8\n") && error.contains("no base line names Nowhere"));
    CHECK(!memoryLines("base Data 48 8B\n") && error.contains("beyond the signature"));
    CHECK(!memoryLines("base Data 48 ZZ 05 ?? ?? ?? ??\n") && error.contains("hexadecimal"));
    CHECK(!memoryLines("base Data next=16 48 8B 05 ?? ?? ?? ??\n") && !memoryLines("base Data next=6 48 8B 05 ?? ?? ?? ??\n") && error.contains("4 to 8 bytes past disp"));
    CHECK(memoryLines("base Data disp=20 next=24 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 48 8B 05 ?? ?? ?? ??\n"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nbase Data 48 8B 0D ?? ?? ?? ??\n") && error.contains("given twice"));
    const auto bits = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Fly Data 120 48 1B3 bit:0\nhold Ghost Data 58 F0 bit:3\nhold Both Data 19B bit:0,1\n");
    CHECK(bits && bits->holds.at(0).bits == 0x01 && bits->holds[1].bits == 0x08 && bits->holds[2].bits == 0x03 &&
          bits->holds[0].kind == xm::memory::Kind::Byte && bits->holds[0].value == 1 && bits->holds[0].place.hops.back() == 0x1B3);
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold X Data bit:8\n") && error.contains("a bit is 0 to 7"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold X Data bit:1,1\n") && error.contains("each once"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold X Data bit:0,\n") && error.contains("a bit is 0 to 7"));
    const auto offs = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold world Hud off=1 Data 8 9 byte:0\nhold Plain Data 8 byte:0\n");
    CHECK(offs && offs->holds.at(0).off == 1u && offs->holds[0].value == 0 && !offs->holds.at(1).off);
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Hud off=300 Data 8 byte:0\n") && error.contains("off="));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Hud off=1 Data 8 bit:0\n") && error.contains("off="));
    const auto regen = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Health regen=0.5,1,2 max=4 Data 1A4C0 120 0 A8\n");
    CHECK(regen && regen->regens.size() == 1 && regen->regens[0].max == 4 && regen->regens[0].percents == std::vector<float>({0.5f, 1, 2}) &&
          regen->regens[0].place.hops.back() == 0xA8);
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Health regen=0,1 max=4 Data 138\n") && error.contains("regen"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Health regen=1,2 Data 138\n") && error.contains("regen"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nholdmax Resist max=1C count=7 Data 10\n") &&
          !memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nregen Health max=4 1,2 Data 138\n")); // the older kinds: gone
    const auto gauges = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Resist max=1C count=7 Data 1A4C0 120 20 10\n");
    CHECK(gauges && gauges->holdMaxes.size() == 1 && gauges->holdMaxes[0].max == 0x1C && gauges->holdMaxes[0].count == 7 &&
          gauges->holdMaxes[0].place.hops.back() == 0x10 && gauges->holdMaxes[0].label == "Resist");
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Resist max=1C count=0 Data 10\n") && error.contains("max="));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Resist count=7 Data 10\n") && error.contains("max="));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Resist max=1C count=33 Data 10\n") && error.contains("max="));
    const auto whole = memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold Y Data 8 int:1\n");
    CHECK(whole && whole->holds.at(0).bits == 0);
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold X Data byte:256\n") && error.contains("hold"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nhold X Data G float:1\n") && error.contains("hold"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\nshow X long Data\n") && error.contains("show"));
    CHECK(!memoryLines("base Data 48 8B 05 ?? ?? ?? ??\namount X default=many Data\n") && error.contains("amount"));
    CHECK(!xm::memory::parseManifest("game G\nexe G.exe\nengine redengine3\n", error) && error.contains("memory"));
    CHECK(!xm::memory::parseManifest("game G\nengine memory\n", error) && error.contains("exe"));
    CHECK(!xm::memory::parseManifest("exe G.exe\nengine memory\n", error) && error.contains("game"));
}

// The Chrome kit's manifest: what each line gives, and each mistake refused where it is read.
static void multipliedValue()
{
    std::optional<std::uint32_t> game = std::bit_cast<std::uint32_t>(2.0f);
    const auto now = [&] { return std::bit_cast<float>(*game); };
    const auto pass = [&](xm::modules::MultipliedValue& value, float factor, bool bonus = false) {
        value.pass(factor, bonus, [&] { return game; }, [&](std::uint32_t bits) { game = bits; return true; });
    };
    xm::modules::MultipliedValue value;
    pass(value, 1);
    CHECK(now() == 2.0f);
    pass(value, 3);
    pass(value, 3); // its own write is not a new value of the game's
    CHECK(now() == 6.0f);
    pass(value, 2);
    CHECK(now() == 4.0f);
    game = std::bit_cast<std::uint32_t>(5.0f); // the game's own, changed meanwhile
    pass(value, 2);
    CHECK(now() == 10.0f);
    game.reset(); // a load: nothing there
    pass(value, 2);
    game = std::bit_cast<std::uint32_t>(5.0f);
    pass(value, 2);
    CHECK(now() == 10.0f);
    pass(value, 1);
    CHECK(now() == 5.0f);
    xm::modules::MultipliedValue bonus;
    game = std::bit_cast<std::uint32_t>(0.0f); // a number the game adds to 1
    pass(bonus, 3, true);
    CHECK(now() == 2.0f);
    pass(bonus, 1, true);
    CHECK(now() == 0.0f);
    game = std::bit_cast<std::uint32_t>(-0.5f); // half already: a quarter of it is an eighth, never below none
    pass(bonus, 0.25f, true);
    CHECK(now() == -0.875f);
    pass(bonus, 1, true);
    CHECK(now() == -0.5f);
}

// The values read out of a file's bytes, and a line's "<file>:<inside>".
static void fileBytes()
{
    const std::string data("\x01\x02\x03\x04\x05", 5);
    CHECK(xm::bytes::at<std::uint16_t>(data, 0) == 0x0201 && xm::bytes::at<std::uint32_t>(data, 1) == 0x05040302u);
    CHECK(!xm::bytes::at<std::uint32_t>(data, 2) && !xm::bytes::at<std::uint8_t>(data, 5) && !xm::bytes::at<std::uint16_t>(data, ~std::uint64_t{0}));
    std::string file = "kept", inside = "too";
    CHECK(!xm::syntax::halves("a", file, inside) && !xm::syntax::halves(":b", file, inside) && !xm::syntax::halves("a:", file, inside) && file == "kept" && inside == "too");
    CHECK(xm::syntax::halves("a:b:c", file, inside) && file == "a" && inside == "b:c");
}

// A Chrome game's map: its resource pack's squares put together as tiles, its list of places, the manifest's lines.
static void chromeMap()
{
    std::string error;
    const std::string start = "game G\nexe G.exe\nengine chrome\nbase Hero 48 8B 05 ?? ?? ?? ??\nbase Move +code 48 89\n"
                              "position Hero 0\nteleport Move\n";
    const auto town = [](const std::string& area, const std::string& more = "detail=1 water=3 levels=2", const std::string& texture = "h_{x}_{y}.png") {
        return "worldmap Town level=Town tiles=a.rpack:" + texture + " grid=2x1 area=" + area + " " + more + " tile=64\n";
    };
    const std::string map = town("100,-50,228,14");
    const auto read = [&](const std::string& lines) { return xm::chrome::parseManifest(start + lines, error); };
    // The game's own auto loot: its settings under the Auto loot page.
    const std::string takes = "hold \"Auto loot\" loot=on Hero 10 byte:1\nhold \"Auto loot\" loot=bodies Hero 20 byte:1\n"
                              "hold \"Auto loot\" type=Raw_food Hero 30 byte:1\nhold \"Auto loot\" loot=distance Hero 40 float:5\n";
    const auto looting = read(takes);
    CHECK(looting && looting->holds.size() == 4 && looting->holds[0].loot == "on" && looting->holds[2].type == "Raw food" && looting->holds[3].autoLoot());
    CHECK(!read("hold \"Auto loot\" loot=bodies Hero 20 byte:1\n") && error.contains("loot=on"));
    CHECK(!read(takes + "hold \"Auto loot\" Hero 50 byte:1\n") && error.contains("without loot="));
    for (const char* wrong : {"loot=pockets Hero 20 byte:1", "loot=distance Hero 20 byte:1", "loot=on Hero 20 float:1", "loot=on type=Food Hero 20 byte:1", "loot=on Hero 20 bit:1"})
        CHECK(!read(std::string("hold A ") + wrong + "\n") && error.contains("loot="));
    const auto manifest = read(map + "map pins b.pak:town/places.bin\nmap pin Mill types=7,9 icon=leaf\nmap pin Cart types=8 icon=chest up=2.5\n");
    CHECK(manifest && manifest->worldMap->pack == "a.rpack" && manifest->worldMap->tiles == "h_{x}_{y}.png" && manifest->worldMap->bottom == 14 &&
          manifest->worldMap->water == 3 && !manifest->worldMap->turned());
    CHECK(manifest && manifest->mapPins->file == "town/places.bin" && manifest->mapPins->types[0] == std::vector<int>({7, 9}) && manifest->mapPins->up == std::vector<double>({0, 2.5}));
    const std::string pinned = map + "map pins b.pak:x\nmap pin Mill types=7 icon=leaf\n";
    const std::string marked = "mark Foes icon=swords class=Creature Danger\n";
    const auto placed = read(marked + pinned + "overlayhide Hero 40 8\noverlayhide Hero 1E8 +byte\nmap marker Hero at=10,30,5C0 shown=1C\n");
    CHECK(placed && placed->mapMarker && placed->mapMarker->shown == 0x1C && placed->mapMarker->at.base == "Hero" &&
          placed->mapMarker->at.hops == std::vector<std::uint32_t>({0x10, 0x30, 0x5C0}) && placed->overlayHides.size() == 2 &&
          placed->overlayHides[0].place.hops == std::vector<std::uint32_t>({0x40, 8}) && !placed->overlayHides[0].byte &&
          placed->overlayHides[1].place.hops == std::vector<std::uint32_t>({0x1E8}) && placed->overlayHides[1].byte);
    for (const std::string& wrong : {marked + map + "map marker Hero at=8 shown=C\n", pinned + "map marker Hero at=8 shown=C\n", marked + pinned + "map marker Hero at=8\n",
                                     marked + pinned + "map marker Hero shown=C\n",
                                     marked + pinned + "map marker Hero at=8 shown=q\n", marked + pinned + "map marker Hero at=x shown=C\n",
                                     marked + pinned + "map marker Hero 4 at=8 shown=C\n", marked + pinned + "map marker Hero at=8 shown=C +more\n",
                                     marked + pinned + "map marker Hero at=, shown=C\n", marked + map + "map pins b.pak:x icon=leaf\n", marked + map + "map pins b.pak:x +more\n", marked + pinned + "map marker Gone at=8 shown=C\n",
                                     marked + pinned + "map marker Hero at=8 shown=C\nmap marker Hero at=8 shown=C\n", marked + "overlayhide Gone 4\n",
                                     marked + "overlayhide\n", marked + "overlayhide +byte\n", marked + "overlayhide Hero 4 +bit\n", std::string("title Hero 4 +byte\n"), std::string("overlayhide Hero 4\n")})
        CHECK(!read(wrong) && !error.empty());
    CHECK(!xm::chrome::parseManifest("game G\nexe G.exe\nengine chrome\nbase Hero 48 8B 05 ?? ?? ?? ??\nposition Hero 0\n" + marked + pinned + "map marker Hero at=8 shown=C\n", error)); // no teleport
    for (const std::string wrong : {map + map, map + "map pin Mill types=7 icon=leaf\n", map + "map pins b.pak:x\nmap pin Mill types=7 icon=leaf up=high\n", map + "map pins b.pak:x\nmap pin Mill types=seven icon=leaf\n",
                                    map + "map pins b.pak\n", map + "map roads b.pak:x\n", std::string("map pins b.pak:x\n"),
                                    town("100,-50,228,14", "detail=1 water=3 levels=2", "h_{x}.png"), town("100,-50,228,14", "detail=1 water=3 levels=2", "h_{y}.png"),
                                    town("228,-50,100,14"), town("100,14,228,-50"), town("100,-50,100,14"), town("100,-50,228,-50"), // seen from below, or nothing
                                    town("100,-50,228,14", "detail=1 levels=2"), town("100,-50,228,14", "detail=1 water=-1 levels=2"), town("100,-50,228,14", "detail=1 water=255 levels=2"),
                                    town("100,-50,228,14", "detail=0 water=3 levels=2"),
                                    town("0,0,8193,64"), town("0,0,64,8193"), town("0,0,1,64"), // too large, or less than a pixel a square
                                    town("0,0,65,64")}) // half a pixel left to each square
        CHECK(!read(wrong) && !error.empty());

    CHECK(read(town("0,0,8192,8192")) && read(town("0,0,2,1", "detail=1 water=0 levels=2")) && read(town("0,0,2,1", "detail=1 water=254 levels=2")));

    // A pack of a picture of one block, red, and of two squares of a relief, each with the first row and column of the next
    // one: a tower on the west one's flat ground, the east one under water.
    constexpr int kSquare = 65;
    std::string west(kSquare * kSquare, 10);
    for (int y = 20; y < 30; ++y)
        west.replace(static_cast<std::size_t>(y) * kSquare + 40, 10, 10, 60);
    struct Texture {
        std::string name;
        int side, format;
        std::string pixels;
    };
    const Texture textures[] = {{"sky.dds", 4, 0x3B, std::string("\x00\xF8\0\0\0\0\0\0", 8)}, {"h_0_0.png", kSquare, 0, west}, {"h_1_0.png", kSquare, 0, std::string(kSquare * kSquare, 2)}};
    std::string pack = "RP6L", names, starts, headers, pixels, parts, resources;
    const auto put = [](std::string& to, auto v) { to.append(reinterpret_cast<const char*>(&v), sizeof v); };
    const auto padded = [](std::string& to) { to.resize((to.size() + 15) / 16 * 16); };
    for (std::uint32_t i = 0; const Texture& texture : textures) {
        for (const bool second : {false, true}) { // its header, then its pixels
            put(parts, static_cast<std::uint16_t>(second)), put(parts, static_cast<std::uint16_t>(i));
            put(parts, static_cast<std::uint32_t>((second ? pixels : headers).size() / 16));
            put(parts, second ? static_cast<std::uint32_t>(texture.pixels.size()) : 80u), put(parts, 0u);
        }
        put(resources, 0x01200002u), put(resources, i), put(resources, i * 2);
        put(starts, static_cast<std::uint32_t>(names.size()));
        names += texture.name + '\0';
        headers.resize(headers.size() + 0x40);
        put(headers, static_cast<std::uint16_t>(texture.side)), put(headers, static_cast<std::uint16_t>(texture.side)), put(headers, std::uint16_t{1});
        put(headers, static_cast<std::uint16_t>(0x0400 | texture.format)), padded(headers);
        pixels += texture.pixels, padded(pixels);
        ++i;
    }
    // version, flags, parts, sections, resources, names' bytes, names, unit; then the two sections, in units of 16 bytes
    for (const std::uint32_t v : {4u, 0u, 6u, 2u, 3u, static_cast<std::uint32_t>(names.size()), 3u, 1u})
        put(pack, v);
    const std::uint32_t from = 32;
    for (const std::uint32_t v : {0x20u, from, 0u, 0u, 3u, 0x20u, from + static_cast<std::uint32_t>(headers.size() / 16), 0u, 0u, 3u})
        put(pack, v);
    pack += parts + resources + starts + names;
    CHECK(pack.size() <= from * 16);
    pack.resize(from * 16);
    pack += headers + pixels;
    const auto file = std::filesystem::temp_directory_path() / "pausewand_test.rpack";
    std::ofstream(file, std::ios::binary).write(pack.data(), static_cast<std::streamsize>(pack.size()));
    xm::chrome::ResourcePack opened;
    CHECK(opened.open(file, error));
    // How light a tile is at a pixel; the tower's roof, its shadow to the right and down, the ground, the water.
    const auto light = [](const std::vector<std::uint8_t>& tile, int x, int y) { return tile.size() == 64 * 64 * 4 ? tile[(y * 64 + x) * 4] : -1; };
    const auto alpha = [](const std::vector<std::uint8_t>& tile, int x, int y) { return tile.size() == 64 * 64 * 4 ? tile[(y * 64 + x) * 4 + 3] : -1; };
    if (manifest) {
        xm::chrome::CityPicture picture(opened, *manifest->worldMap);
        error.clear();
        const auto left = picture.tile(0, 0, 0, error), right = picture.tile(0, 1, 0, error);
        const int ground = light(left, 10, 50), roof = light(left, 45, 25), shadow = light(left, 55, 35), water = light(right, 30, 30);
        CHECK(error.empty() && roof > 2 * ground && shadow > 0 && shadow < ground * 2 / 3 && water > 0 && water < ground && light(left, 35, 15) == ground);
        CHECK(light(left, 40, 25) > roof && light(left, 49, 26) < roof); // the edges to the light and away from it
        CHECK(alpha(left, 32, 32) == 255 && alpha(left, 63, 32) == 255 && alpha(right, 0, 32) == 255 && alpha(left, 0, 32) == 0 && alpha(right, 63, 32) == 0); // its own edges only
        CHECK(alpha(left, 32, 0) == 0 && alpha(left, 32, 63) == 0 && alpha(left, 8, 32) == 127 && alpha(left, 16, 32) == 255);
        CHECK(picture.tile(0, 2, 0, error).empty() && picture.tile(0, 0, 1, error).empty() && picture.tile(2, 0, 0, error).empty() && picture.tile(-1, 0, 0, error).empty());
        const auto far = picture.tile(1, 0, 0, error); // half as large: the lower half of the tile, the rest clear
        CHECK(light(far, 22, 32 + 12) == roof && light(far, 5, 32 + 25) == ground && alpha(far, 32, 16) == 0 && alpha(far, 32, 32 + 16) == 255);
    }
    if (const auto turned = read(town("228,14,100,-50"))) { // half a turn: the west square to the right, upside down
        xm::chrome::CityPicture picture(opened, *turned->worldMap);
        const auto left = picture.tile(0, 0, 0, error), right = picture.tile(0, 1, 0, error);
        CHECK(turned->worldMap->turned() && light(right, 63 - 45, 63 - 25) > 2 * light(right, 50, 10) && light(left, 30, 30) < light(right, 50, 10));
    } else
        CHECK(false);
    if (const auto holed = read(town("100,-50,228,14", "detail=1 water=3 levels=2", "h_{x}_0.png{y}"))) { // no such squares
        xm::chrome::CityPicture picture(opened, *holed->worldMap);
        CHECK(picture.tile(0, 0, 0, error).empty() && error.contains("not in the pack"));
    } else
        CHECK(false);
    if (const auto coarse = read(town("100,-50,228,14", "detail=2 water=3 levels=2"))) { // more pixels than the squares hold
        xm::chrome::CityPicture picture(opened, *coarse->worldMap);
        CHECK(picture.tile(0, 0, 0, error).empty() && error.contains("65 x 65 pixels"));
    } else
        CHECK(false);
    if (const auto fine = read(town("100,-50,228,14", "detail=0.5 water=3 levels=2"))) { // fewer: only their corners would show
        xm::chrome::CityPicture picture(opened, *fine->worldMap);
        CHECK(picture.tile(0, 0, 0, error).empty() && error.contains("65 x 65 pixels"));
    } else
        CHECK(false);
    for (const bool turned : {false, true}) { // a third square, not in the pack: clear, the others as they are
        std::string line = town(turned ? "292,14,100,-50" : "100,-50,292,14");
        const auto gap = read(line.replace(line.find("2x1"), 3, "3x1"));
        CHECK(gap);
        if (!gap)
            continue;
        xm::chrome::CityPicture picture(opened, *gap->worldMap);
        error.clear();
        const auto missing = picture.tile(0, turned ? 0 : 2, 0, error), middle = picture.tile(0, 1, 0, error);
        CHECK(error.contains("h_2_0.png") && missing.size() == 64 * 64 * 4 && std::ranges::all_of(missing, [](std::uint8_t v) { return !v; }));
        CHECK(alpha(middle, 32, 32) == 255 && alpha(middle, 0, 32) == 255 && alpha(middle, 63, 32) == 255);
    }
    // Hills are no roofs: a slope, however high, stays the ground's colour.
    std::vector<std::uint8_t> hill(256 * 64);
    for (std::size_t i = 0; i < hill.size(); ++i)
        hill[i] = static_cast<std::uint8_t>(20 + i % 256 / 4);
    const auto drawn = xm::chrome::drawRelief(hill, 256, 64, 3);
    CHECK(drawn.size() == hill.size() * 4 && drawn[(32 * 256 + 128) * 4] < drawn[(32 * 256 + 128) * 4 + 2]); // bluish
    CHECK(xm::chrome::drawRelief(hill, 255, 64, 3).empty() && xm::chrome::drawRelief({}, 0, 0, 3).empty());
    int width = 0, height = 0;
    const auto sky = opened.picture("sky.dds", 0, width, height, error);
    CHECK(sky.size() == 4 * 4 * 4 && width == 4 && height == 4 && sky[0] == 255 && sky[2] == 0 && sky[3] == 255);
    CHECK(opened.picture("sky_2.dds", 0, width, height, error).empty() && opened.picture("sky.dds", 1, width, height, error).empty());
    CHECK(opened.picture("h_0_0.png", 0, width, height, error).empty() && opened.heights("sky.dds", width, height, error).empty());
    std::ofstream(file, std::ios::binary).write(pack.data(), 60);
    CHECK(!xm::chrome::ResourcePack().open(file, error) && error.contains("cut short"));
    std::filesystem::remove(file);

    // Small pictures in a larger one: their texture's line, then theirs, the clear edges cut off taken from their size.
    const auto cuts = xm::chrome::readAtlas("{\"All_0_PC.dds\":{\"w\":3,\"h\":2,\"rectangles\":{\n"
                                            "\"Bolt\":{\"x\":1,\"y\":0,\"w\":4,\"h\":5,\"tco\":2,\"bco\":1,\"lco\":1,\"rco\":1,\"glyph\":{\"adv\":9}},\n"
                                            "\"flat\":{\"x\":0,\"y\":0,\"w\":2,\"h\":2,\"lco\":2},\n"
                                            "\"left\":{\"x\":-1,\"y\":0,\"w\":2,\"h\":2},\n\"above\":{\"x\":0,\"y\":-1,\"w\":2,\"h\":2},\n"
                                            "\"low\":{\"x\":0,\"y\":0,\"w\":2},\n\"cut sho");
    CHECK(cuts.size() == 1 && cuts.contains("bolt"));
    if (const auto bolt = cuts.find("bolt"); bolt != cuts.end()) {
        CHECK(bolt->second.texture == "all_0_pc.dds" && bolt->second.x == 1 && bolt->second.y == 0 && bolt->second.width == 2 && bolt->second.height == 2);
        std::vector<std::uint8_t> whole(3 * 2 * 4);
        for (std::size_t i = 0; i < whole.size(); ++i)
            whole[i] = static_cast<std::uint8_t>(i / 4); // each pixel its number
        const auto part = xm::chrome::cutOut(whole, 3, 2, bolt->second);
        CHECK(part.size() == 2 * 2 * 4 && part[0] == 1 && part[4] == 2 && part[8] == 4 && part[12] == 5);
        CHECK(xm::chrome::cutOut(whole, 2, 3, bolt->second).empty() && xm::chrome::cutOut(whole, 3, 1, bolt->second).empty() &&
              xm::chrome::cutOut({}, 3, 2, bolt->second).empty());
    }
    CHECK(xm::chrome::readAtlas("").empty() && xm::chrome::readAtlas("\"lone\":{\"x\":0,\"y\":0,\"w\":2,\"h\":2}").empty());

    // One place, its list right after the file's start.
    std::string places(0x20 + 0x108, '\0');
    const auto set = [&](std::size_t at, auto value) { std::memcpy(places.data() + at, &value, sizeof(value)); };
    set(0, std::uint64_t{0x0039000000000011}), set(8, std::uint32_t{1}), set(0x10, std::uint64_t{0x21});
    set(0x20 + 0x5C, 150.0f), set(0x20 + 0x6C, 3.0f), set(0x20 + 0x7C, -20.0f), set(0x20 + 0xD4, std::uint16_t{9}), set(0x20 + 0xF8, std::uint64_t{0x121});
    places.replace(0x120, 8, std::string("Leaf_01\0", 8)); // its item's id, after it
    const auto found = xm::chrome::readLocations(places, error);
    CHECK(found.size() == 1 && found[0].type == 9 && found[0].x == 150 && found[0].y == 3 && found[0].z == -20 && found[0].item == "Leaf_01");
    set(0x20 + 0xF8, std::uint64_t{0});
    CHECK(xm::chrome::readLocations(places, error)[0].item.empty()); // none said
    CHECK(xm::chrome::readLocations(std::string_view(places).substr(0, 0x80), error).empty() && xm::chrome::readLocations("", error).empty());
}

static void chromeManifest()
{
    std::string error;
    const std::string bases = "base Hero 48 8B 05 ?? ?? ?? ??\nbase World 48 8B 0D ?? ?? ?? ??\nbase Move +code 48 89\n";
    const auto chromeLines = [&](const std::string& lines) {
        return xm::chrome::parseManifest("game G\nexe G.exe\nengine chrome\n" + bases + lines, error);
    };
    // A button calling the game's own function on an object.
    const auto called = chromeLines("position Hero 0\nteleport Move\nbutton \"Open the chest\" call=50 World 40 8\nbutton world Portrait call=60 World\n");
    CHECK(called && called->buttons[0].call == 0x50 && called->buttons[0].label == "Open the chest" && !called->buttons[0].world);
    CHECK(called && called->buttons[0].place.hops == std::vector<std::uint32_t>({0x40, 8}) && called->buttons[1].world && called->buttons[1].place.base == "World");
    const auto withHero = [&](const std::string& lines) { return chromeLines("position Hero 0\nteleport Move\n" + lines); };
    const auto every = withHero("button world Know call=Move all=Place done=2A open=3C World 0 8\nbutton world Ask call=Move all=Place World 0\n");
    CHECK(every && every->buttons[0].each && !every->buttons[0].order && !every->buttons[0].call);
    CHECK(every && every->buttons[0].each->function == "Move" && every->buttons[0].each->type == "Place");
    CHECK(every && every->buttons[0].each->done == 0x2A && every->buttons[0].each->open == 0x3C);
    CHECK(every && every->buttons[0].place.hops == std::vector<std::uint32_t>({0, 8}));
    CHECK(every && every->buttons[1].each->done == 0 && every->buttons[1].each->open == 0);
    // hold pausewand: the game's own third person, its values kept while it is chosen, one of them with what changes the view.
    const auto outside = withHero("hold pausewand View call=Move shown=5D World 30 B8 byte:1\nhold pausewand View World 30 C8 float:2.5\nhold Free World 8 byte:1\n");
    CHECK(outside && outside->view && outside->view->label == "View" && outside->view->function == "Move" && outside->view->asked == 0x5D);
    CHECK(outside && outside->view->values.size() == 2 && outside->view->values[0].value == 1 && outside->view->values[1].kind == xm::memory::Kind::Float &&
          outside->view->values[1].place.hops == std::vector<std::uint32_t>({0x30, 0xC8}) && outside->holds.size() == 1);
    for (const char* wrong : {"call=Move World 8 byte:1", "shown=5D World 8 byte:1", "call=Move shown=x World 8 byte:1", "call=Move shown=5D World 8", "call=Move shown=5D off=1 World 8 byte:1",
                              "call=Move shown=5D loot=on World 8 byte:1", "+menuopen World 8 byte:1", "call=Move shown=5D World 8 byte:1\nhold pausewand View call=Move shown=5D World 9 byte:1",
                              "call=Move shown=5D World 8 byte:1\nhold pausewand Other World 9 byte:1"})
        CHECK(!withHero("hold pausewand View " + std::string(wrong) + "\n") && error.contains("hold pausewand <label>"));
    CHECK(!withHero("hold pausewand View World 8 byte:1\n") && error.contains("call= on one of its lines"));
    CHECK(!chromeLines("hold pausewand View call=Move shown=5D World 8 byte:1\n") && error.contains("needs a position line"));
    CHECK(!withHero("hold pausewand View call=Missing shown=5D World 8 byte:1\n") && error.contains("no base line named Missing"));
    const std::string code = "base Cost +code 48 8B C4 48 89\n";
    const auto free = withHero(code + "patch Free Cost+2 B0 01 C3\npatch world Free Cost 90\npatch pausewand Bars Cost 90\n");
    CHECK(free && free->patches.size() == 3 && free->patches[2].pausewand && !free->patches[2].world && !free->patches[0].pausewand);
    CHECK(free && free->patches[0].label == "Free" && free->patches[0].place.offset == 2 && !free->patches[0].world);
    CHECK(free && free->patches[0].bytes == std::vector<std::uint8_t>({0xB0, 0x01, 0xC3}) && free->patches[1].world);
    CHECK(!withHero("patch Free World 90\n") && error.contains("is no code"));
    CHECK(!withHero(code + "patch Free Cost+3 B0 01 C3\n") && error.contains("past the signature of base Cost"));
    CHECK(!withHero(code + "hold Free World 8 byte:1\npatch Free Cost 90\n") && error.contains("a hold line has the same label"));
    CHECK(!withHero("patch Free Missing 90\n") && error.contains("no base line named Missing"));
    for (const char* wrong : {"patch Free Cost\n", "patch Free Cost 9\n", "patch world Free +menuopen Cost 90\n", "patch Free +fullwidth Cost 90\n", "patch pausewand world Free Cost 90\n"})
        CHECK(!withHero(code + wrong) && error.contains("patch <label>"));
    // rows=: floats of an engine's list's rows, kept by their names.
    const auto brewed = withHero("choice \"Brews last\" factors=1,2 rows=30:Brew_,Snack_ World+10 float@18 float@1C float@2C\n");
    CHECK(brewed && brewed->choices.size() == 1 && brewed->choices[0].rows && brewed->choices[0].rows->size == 0x30 && brewed->choices[0].place.offset == 0x10);
    CHECK(brewed && brewed->choices[0].rows->names == std::vector<std::string>({"Brew_", "Snack_"}) && brewed->choices[0].fields.size() == 3 && brewed->choices[0].fields[2].at == 0x2C);
    for (const char* wrong : {"rows=30 World float@18", "rows=0:Brew_ World float@18", "rows=x:Brew_ World float@18", "rows=30:Brew_, World float@18", "rows=30:Brew_ World", "rows=30:Brew_ World int@18",
                              "rows=30:Brew_ World float@2D", "rows=30:Brew_ World float@18 float@18", "rows=30:Brew_ World float@18 float@1A", "rows=30:Brew_ float@18", "rows=30:Brew_ +bonus World float@18",
                              "from=Table:int@4 rows=30:Brew_ World float@18", "events=9:1:64 rows=30:Brew_ World float@18"})
        CHECK(!withHero("choice Brews factors=1,2 " + std::string(wrong) + "\n") && error.contains("rows=<hex>:<name>"));
    CHECK(!chromeLines("choice Brews factors=1,2 rows=30:Brew_ World float@18\n") && error.contains("rows= needs a position line"));
    const std::string reset = "button Reset forget=48 learnt=10,20 skills=30,40 node=18,4 bought=5 kind=C kinds=1,2 World 0\n";
    const auto forgets = withHero(reset);
    CHECK(forgets && forgets->buttons[0].forget && !forgets->buttons[0].call && !forgets->buttons[0].each && !forgets->buttons[0].order);
    if (forgets && forgets->buttons[0].forget) {
        const auto& forget = *forgets->buttons[0].forget;
        CHECK(forget.call == 0x48 && forget.learnt.holder == 0x10 && forget.learnt.in == 0x20 && forget.skills.holder == 0x30 && forget.skills.in == 0x40);
        CHECK(forget.number == 0x18 && forget.how == 4 && forget.bought == 5 && forget.kind == 0xC && forget.kinds == std::vector<int>({1, 2}));
    }
    for (const auto& [from, to] : {std::pair{"forget=48", "forget=4"}, {"forget=48", "forget=0"}, {"learnt=10,20", "learnt=10"}, {"skills=30,40", "skills=30,x"}, {"node=18,4", "node=18,4,2"},
                                   {"bought=5 ", ""}, {"kind=C", "kind=G"}, {"kinds=1,2", "kinds=1,x"}, {"kinds=1,2", "call=50"}}) {
        std::string wrong = reset;
        CHECK(!withHero(wrong.replace(wrong.find(from), std::strlen(from), to)) && !error.empty());
    }
    const auto kept = withHero("button world Keep call=Move with=7 ask=Hero World 0 8\nbutton Go call=Move with=0 World 0\n");
    CHECK(kept && kept->buttons[0].order && !kept->buttons[0].each && !kept->buttons[0].call);
    CHECK(kept && kept->buttons[0].order->function == "Move" && kept->buttons[0].order->ask == "Hero" && kept->buttons[0].order->with == 7);
    CHECK(kept && kept->buttons[1].order->ask.empty() && kept->buttons[1].order->with == 0);
    for (const char* wrong : {"Keep call=Move with=x World 0", "Keep call=Move with=7 ask=Gone World 0", "Keep call=Gone with=7 World 0", "Keep with=7 World 0",
                              "Keep call=Move ask=Hero World 0", "Keep call=Move with=7 done=2A World 0", "Keep call=Move with=7 open=3C World 0",
                              "Keep call=Move with=7 all=Place World 0", "Know call=Move all=Place ask=Hero World 0", "Know call=Gone all=Place World 0",
                              "Know all=Place World 0", "Know call=Move all= World 0", "Know call= all=Place World 0", "Know call=Move all=Place done=x World 0", "Know call=Move all=Place open=x World 0",
                              "Know call=Move all=Place", "Know call=Move all=Place hour=3 World 0", "Know call=50 done=2A World 0",
                              "Know call=Move all=Place Gone 0", "Know call=Move World 0"})
        CHECK(!withHero(std::string("button ") + wrong + "\n") && !error.empty());
    for (const char* wrong : {"button Open call=50\n", "button Open call=50 Nowhere 0\n", "button Open call=51 World 0\n", "button Open call=0 World 0\n",
                              "button Open call=50 hour=3 World 0\n", "button Open hour=3 World 0\n", "button world\n"})
        CHECK(!chromeLines(std::string("position Hero 0\nteleport Move\n") + wrong) && !error.empty());

    const auto parsed = chromeLines("position Hero 0\nteleport Move\nsummoner Move\nposition hour=Move day=10/1C World 0\n"
                                    "hold Safe World 40 10 byte:1\nhold world Still World 0C bit:6\n"
                                    "summon Beasts \"Big wolf\" Wolf_Big;Tier;Two\nsummon Beasts Bear Bear\n"
                                    "button world Noon pick=time hour=12\nbutton world Fog pick=weather weather=foggy\n"
                                    "button Calm weather=natural\n"
                                    "mark Foes icon=swords class=Creature health=10.20.28/2C +hostile Danger,Angry\n"
                                    "mark Chests icon=chest class=Box,Crate +treasure Loot Type unless opened=5\n");
    CHECK(parsed);
    if (parsed) {
        CHECK(parsed->holds.size() == 2 && !parsed->holds[0].world && parsed->holds[1].world);
        CHECK(parsed->position && parsed->teleport == "Move" && parsed->summoner == "Move" && parsed->clock->setHour == "Move" && parsed->clock->place.base == "World" &&
              parsed->clock->day == 0x10 && parsed->clock->changedDay == 0x1C);
        CHECK(parsed->summons.size() == 2 && parsed->summons[0].group == "Beasts" && parsed->summons[0].label == "Big wolf" &&
              parsed->summons[0].character == "Wolf_Big;Tier;Two");
        CHECK(parsed->buttons.size() == 3 && parsed->buttons[0].world && parsed->buttons[0].pick == "time" && parsed->buttons[0].hour == 12.0f);
        CHECK(!parsed->buttons[1].hour && parsed->buttons[1].weather == 0);
        CHECK(!parsed->buttons[2].world && parsed->buttons[2].weather == xm::chrome::kNaturalWeather);
        const auto& foes = parsed->marks.at(0);
        CHECK(foes.hostile && !foes.treasure && foes.presets.size() == 2 && foes.presets[0] == "Danger" && foes.presets[1] == "Angry" && (foes.classes == std::vector<xm::chrome::MarkClass>{{"Creature"}}));
        CHECK(foes.health && foes.health->hops == std::vector<std::size_t>({0x10, 0x20}) && foes.health->health == 0x28 && foes.health->most == 0x2C);
        const auto& chests = parsed->marks.at(1);
        CHECK(chests.treasure && !chests.hostile && !chests.health && chests.classes == std::vector<xm::chrome::MarkClass>({{"Box"}, {"Crate"}}));
        CHECK(chests.presets == std::vector<std::string>{"Loot Type"} && chests.unlessField == "opened" && chests.unlessValue == 5);
    }
    CHECK(chromeLines("hold Safe World 40 10 byte:1\n"));
    CHECK(chromeLines("hold Safe World 40 10 byte:1\nhold Safe World 40 18 byte:1\n"));
    CHECK(!chromeLines("hold Safe World 40 10 byte:1\nhold world Safe World 40 18 byte:1\n")); // one switch on two pages
    const auto lying = chromeLines("position Hero 0\nmark Lying icon=bag class=Drop +shown *\nmark Chests icon=chest class=Box Loot\n");
    CHECK(lying && lying->marks[0].names("") && lying->marks[0].names("Any") && !lying->marks[1].names("") && !lying->marks[1].names("Any") && lying->marks[0].shown && !lying->marks[1].shown);
    // What says that nothing is left in one of a class: the engine's list of what it holds, or a byte.
    const auto emptied = chromeLines("position Hero 0\nmark Chests icon=chest class=Box/1C0,Crate Loot unless opened=5\nmark Bodies icon=bag class=Body/2D8:byte *\n");
    CHECK(emptied && emptied->marks[0].classes == std::vector<xm::chrome::MarkClass>({{"Box", 0x1C0}, {"Crate"}}) && emptied->marks[0].unlessValue == 5 &&
          (emptied->marks[1].classes == std::vector<xm::chrome::MarkClass>{{"Body", 0x2D8, true}}));
    for (const char* wrong : {"Box/", "Box/0", "Box/x", "/1C0", "Box/1C0:word", "Box/:byte", "Box/1C0/8", "Box/1C0,"})
        CHECK(!chromeLines(std::string("position Hero 0\nmark Chests icon=chest class=") + wrong + " Loot\n") && !error.empty());
    const std::string foes = "position Hero 0\nmark Foes icon=swords class=Creature health=10/14 +hostile Danger\n"
                             "mark Calm icon=pin class=Creature health=10/14 Calm\nmark Bare icon=pin class=Creature +hostile Calm\n";
    const auto kill = chromeLines(foes + "kill Foes call=1A8\n");
    CHECK(kill && kill->kill && kill->kill->mark == "Foes" && kill->kill->call == 0x1A8);
    for (const char* wrong : {"kill Calm call=1A8\n", "kill Bare call=1A8\n", "kill Gone call=1A8\n", "kill Foes now call=1A8\n", "kill Foes\n",
                              "kill call=1A8\n", "kill Foes call=1A9\n", "kill Foes call=0\n", "kill Foes call=x\n", "kill Foes call=1A8 +all\n", "kill Foes call=1A8 at=1\n"})
        CHECK(!chromeLines(foes + wrong));
    const std::string items = "position Hero 0\ncatalog World 90 0 list=1C id=4 title=C detail=14 rank=2A\n"
                              "group Tools ThingTool,ThingKey\nexclude Test_,_old\ngive Move holder=88\n";
    const auto stock = chromeLines(items + "amount Coins default=50 call=18 with=2 at=2C World 40 8 0\n");
    CHECK(stock && stock->catalog && stock->catalog->list == 0x1C && stock->catalog->rank == 0x2A && stock->catalog->place.base == "World" &&
          stock->groups.size() == 1 && stock->groups[0].classes.size() == 2 && stock->excluded.size() == 2 && stock->give && stock->give->holder == 0x88);
    CHECK(stock && stock->amounts.size() == 1 && stock->amounts[0].call == 0x18 && stock->amounts[0].at == 0x2C && stock->amounts[0].with == 2 &&
          stock->amounts[0].amount == "50" && stock->amounts[0].label == "Coins");
    const auto looks = chromeLines(items + "group \"Fine looks\" ThingBook ids=Look_Red,Look_Blue\n");
    CHECK(looks && looks->groups[1].label == "Fine looks" && looks->groups[1].takes("ThingBook", "Look_Blue") && !looks->groups[1].takes("ThingBook", "Look_Green") &&
          !looks->groups[1].takes("ThingKey", "Look_Red") && looks->groups[0].takes("ThingKey", "Any") && !looks->groups[0].takes("ThingBook", "Any"));
    for (const char* wrong : {"group Looks ThingBook ids=a,,b\n", "group Looks ThingBook id=a\n", "group Looks ThingBook +all\n", "group Looks ids=a\n"})
        CHECK(!chromeLines(items + wrong));
    const std::string stocked = "position Hero 0\ngroup Tools ThingTool\ncatalog World 90 0 list=1C id=4 title=C detail=14 rank=2A icon=30 icons=a.rpack:ui_{name}.dds\n";
    const std::string bag = "carried Hero 40 0 sections=8,10>18 list=20 item=28 count=30\n", swap = "give Move holder=88 remove=Move\n";
    const auto held = chromeLines(stocked + bag + swap);
    CHECK(held && held->catalog->iconOf("Any")->at == 0x30 && held->catalog->pack == "a.rpack" && held->catalog->textures == "ui_{name}.dds" && held->give->remove == "Move");
    CHECK(held && held->carried->sections == std::vector<std::vector<std::size_t>>({{0x8}, {0x10, 0x18}}) && held->carried->list == 0x20 &&
          held->carried->item == 0x28 && held->carried->count == 0x30 && held->carried->place.base == "Hero");
    // The items' numbers and colours, and which were ever collected: the map's +done, a mark's rare=.
    const std::string numbered = "position Hero 0\nteleport Move\ngroup Tools ThingTool\ncatalog World 90 0 list=1C id=4 title=C detail=14 rank=2A";
    const std::string keeping = "\ncarried Hero 40 0 sections=8 list=20 item=28 count=30 taken=18>2C\n" + swap;
    const std::string town = "worldmap Town level=Town tiles=a.rpack:h_{x}_{y}.png grid=2x1 area=100,-50,228,14 detail=1 water=3 levels=1 tile=64\nmap pins b.pak:x\n"
                             "map pin Mill types=7 icon=leaf +done\n";
    const std::string rare = "mark Fine icon=sword class=Drop rare=1C4:3 *\n";
    const auto known = chromeLines(numbered + " number=34 colour=3C bundle=ThingBox:1D0" + keeping + town + rare);
    CHECK(known && known->catalog->number == 0x34 && known->catalog->colour == 0x3C && known->catalog->bundleClass == "ThingBox" && known->catalog->bundle == 0x1D0 &&
          !known->catalog->iconOf("Any") && known->carried->taken == std::vector<std::size_t>({0x18, 0x2C}) && known->mapPins->kinds[0].ends);
    CHECK(known && known->marks[0].item == 0x1C4 && known->marks[0].leastColour == 3 && held && held->carried->taken.empty());
    const auto rareIs = [&](const std::string& catalog, const std::string& given) {
        return chromeLines(numbered + catalog + keeping + "mark Fine icon=sword class=Drop rare=" + given + " *\n").has_value();
    };
    CHECK(rareIs(" number=34 colour=3C", "1C4:1") && !rareIs(" number=34", "1C4:1"));
    for (const char* wrong : {"1C4", "1C4:0", "0:1", "x:1"})
        CHECK(!rareIs(" number=34 colour=3C", wrong) && !error.empty());
    for (const std::string& wrong : {numbered + keeping + town, numbered + " number=34 colour=3C\n" + bag + swap + town, numbered + " colour=3C" + keeping,
                                     numbered + " bundle=ThingBox:1D0" + keeping, numbered + " number=34 bundle=1D0" + keeping, numbered + " number=0" + keeping,
                                     numbered + " number=34\ncarried Hero 40 0 sections=8 list=20 item=28 count=30 taken=18>x\n" + swap})
        CHECK(!chromeLines(wrong) && !error.empty());
    for (const std::string& wrong : {bag + "give Move holder=88\n", swap, bag + bag + swap, bag + "give Move holder=88 remove=Gone\n",
                                     "carried Hero 40 0 sections=8>x list=20 item=28 count=30\n" + swap, "carried Hero 40 0 list=20 item=28 count=30\n" + swap,
                                     "carried Gone 40 0 sections=8 list=20 item=28 count=30\n" + swap})
        CHECK(!chromeLines(stocked + wrong));
    const auto byAtlas = [&](const std::string& catalog) { return chromeLines(numbered + catalog + keeping).has_value(); };
    CHECK(byAtlas(" icon=30 icons=a.rpack:ui_{name}.dds atlas=b.pak:ui/all.atlas") && !byAtlas(" atlas=b.pak:ui/all.atlas") &&
          !byAtlas(" icon=30 icons=a.rpack:ui_{name}.dds atlas=b.pak"));
    // A summon's picture, one of the catalog's.
    const std::string bear = "position Hero 0\nsummoner Move\nsummon Beasts \"Big bear\" picture=bear_face Bear;Tier;Two\n";
    const auto pictured = chromeLines(numbered + " icon=30 icons=a.rpack:ui_{name}.dds" + keeping + bear);
    CHECK(pictured && pictured->summons.size() == 1 && pictured->summons[0].picture == "bear_face" && pictured->summons[0].label == "Big bear" &&
          pictured->summons[0].character == "Bear;Tier;Two");
    CHECK(!chromeLines(numbered + keeping + bear) && error.contains("picture="));
    // Pictures' names kept elsewhere by some classes, and another item's shown.
    const std::string pictures = " icons=a.rpack:ui_{name}.dds" + keeping;
    const auto byClass = chromeLines(numbered + " number=34 icon=30,ThingBook:A8,ThingPlan:>F8" + pictures);
    CHECK(byClass && byClass->catalog->iconOf("ThingBook")->at == 0xA8 && !byClass->catalog->iconOf("ThingBook")->ofItem &&
          byClass->catalog->iconOf("ThingPlan")->at == 0xF8 && byClass->catalog->iconOf("ThingPlan")->ofItem && byClass->catalog->iconOf("Any")->at == 0x30);
    for (const char* wrong : {" number=34 icon=30,A8", " number=34 icon=30,ThingBook:x", " number=34 icon=30,ThingBook:>", " number=34 icon=ThingBook:A8",
                              " number=34 icon=>30", " number=34 icon=30,", " icon=30,ThingPlan:>F8"})
        CHECK(!chromeLines(numbered + wrong + pictures) && !error.empty());
    for (const char* wrong : {"icon=30", "icons=a.rpack:ui_{name}.dds", "icon=30 icons=a.rpack", "icon=30 icons=a.rpack:ui.dds", "icon=x icons=a.rpack:ui_{name}.dds"})
        CHECK(!chromeLines("position Hero 0\ngroup Tools ThingTool\ngive Move holder=88\ncatalog World 90 0 list=1C id=4 title=C detail=14 rank=2A " + std::string(wrong) + "\n"));
    const auto level = chromeLines("show Level int World 40 C\n");
    CHECK(level && level->shows.size() == 1 && level->shows[0].label == "Level" && level->shows[0].kind == xm::memory::Kind::Int);
    CHECK(!chromeLines("show Level int Gone 40\n") && !chromeLines("show Level World 40\n") && !chromeLines("show Level int\n"));
    CHECK(xm::memory::valueText(xm::memory::Kind::Byte, 0x1FF) == "255" && xm::memory::valueText(xm::memory::Kind::Int, 0xFFFFFFFF) == "-1" &&
          xm::memory::valueText(xm::memory::Kind::Float, 0x3FC00000) == "1.5");
    const auto screen = chromeLines("title World 40\n");
    CHECK(screen && screen->title->base == "World" && !chromeLines("title Gone 40\n") && !chromeLines("title\n"));
    const auto gain = chromeLines("position Hero 0\namount Coins default=5 call=18 at=2C World 40 8 0 +gain\n");
    CHECK(gain && gain->amounts[0].gain && stock && !stock->amounts[0].gain && !chromeLines("position Hero 0\namount Coins default=5 call=18 at=2C World 40 8 0 +more\n"));
    for (const char* wrong : {"catalog World 90 0 list=1C id=4 title=C rank=2A\n", "catalog World 90 0 list=1C id=4 title=C detail=14 rank=2A size=4\n",
                              "catalog Gone 90 0 list=1C id=4 title=C detail=14 rank=2A\n", "group Tools\n", "group Tools A, B\n", "exclude a,,b\n",
                              "give Move\n", "give Gone holder=88\n", "amount Coins default=0 call=18 at=2C World 40 8 0\n",
                              "amount Coins default=5 call=1A at=2C World 40 8 0\n", "amount Coins default=5 call=18 World 40 8 0\n",
                              "amount Coins default=5 call=18 at=2C with=x World 40 8 0\n", "amount Coins default=5 call=18 at=2C Gone 40 8 0\n"})
        CHECK(!chromeLines(items + wrong));
    CHECK(!chromeLines("position Hero 0\ngroup Tools ThingTool\n") && !chromeLines("position Hero 0\nexclude Test_\n"));
    CHECK(!chromeLines("amount Coins default=5 call=18 at=2C World 40 8 0\n")); // no position
    CHECK(xm::wholeOf(2.5) == 3 && xm::wholeOf(-2.5) == -3 && xm::wholeOf(1e10) == INT32_MAX && xm::wholeOf(-1e10) == INT32_MIN); // never wrapped
    CHECK(xm::amountAdded(5, -9) == 0 && xm::amountAdded(5, 4) == 9 && xm::amountAdded(INT32_MAX - 1, 9) == INT32_MAX);

    const std::string moves = "forward=5:11 back=6:1F left=7:1E right=8:20 up=9:39 down=10:2E";
    const auto camera = chromeLines("position Hero 0\nfreecamera World 20 8 " + moves + "\n");
    CHECK(camera && camera->freeCamera && camera->freeCamera->list.base == "World" && camera->freeCamera->keys[0].at == 5 &&
          camera->freeCamera->keys[3].scan == 0x20 && camera->freeCamera->keys[5].at == 10 && camera->freeCamera->keys[6].scan == 0);
    const auto faster = chromeLines("position Hero 0\nfreecamera World 20 8 " + moves + " fast=11:2A\n");
    CHECK(faster && faster->freeCamera->keys[6].at == 11 && faster->freeCamera->keys[6].scan == 0x2A);
    const auto factors = chromeLines("choice Blows factors=1,2 +bonus World 40 10\nchoice Blows factors=1,2 World 40 18\n"
                                     "choice world Prices factors=0.5,1 World 40 20\n");
    CHECK(factors && factors->choices.size() == 3 && factors->choices[0].bonus && !factors->choices[1].bonus && factors->choices[2].world);
    for (const std::string& wrong : {
             "freecamera World 20 8 " + moves + "\n",                                    // no position
             std::string("position Hero 0\nfreecamera World 20 8 forward=5:11\n"),       // keys missing
             "position Hero 0\nfreecamera Gone 20 8 " + moves + "\n",
             "position Hero 0\nfreecamera World 20 8 " + moves + " roll=1:10\n",
             "position Hero 0\nfreecamera World 20 8 " + moves + " fast=11\n",
             "position Hero 0\nfreecamera World 20 8 " + moves + " fast=11:0\n",         // no such code
             std::string("choice Blows factors=1,2 World 40 10\nchoice Blows factors=1,3 World 40 18\n"), // two choices of one label
             std::string("choice Blows factors=2,3 World 40 10\n"),                      // without the game's own
             std::string("choice Blows factors=1,2 Gone 40 10\n"),
             std::string("choice Blows factors=1,2 +bonus Table float@10\n"),            // a table's fields: the memory kit's
             std::string("choice Blows factors=1,2 Table float@10\n"),
         })
        CHECK(!chromeLines(wrong));
    const auto midnight = chromeLines("position Hero 0\nposition hour=Move day=10/1C World 0\nbutton Midnight hour=0\n");
    CHECK(midnight && midnight->buttons.at(0).hour == 0.0f && !midnight->buttons[0].world);
    for (const char* wrong : {
             "teleport Move\n",                                             // no position
             "position Hero 0\nteleport Gone\n",                            // a base no line gives
             "position Hero 0\nsummoner Move\n",                            // nothing to ask it for
             "position Hero 0\nsummon Beasts Bear Bear\n",                  // nothing to ask
             "position Hero 0\nsummoner Move\nsummon Beasts Bear Bear;Tier\n", // a preset without its value
             "position Hero 0\nbutton Noon hour=12\n",                      // no clock
             "position Hero 0\nposition hour=Move day=10/1C World 0\nbutton Late hour=24\n", // past the day
             "position Hero 0\nposition hour=Move day=10/1C World 0\nbutton Odd hour=nan\n",
             "position Hero 0\nposition hour= day=10/1C World 0\n",
             "position Hero 0\nposition hour=Move day=10/1C\n",
             "position Hero 0\nposition hour=Move World 0\n",
             "position Hero 0\nposition hour=Move day=10 World 0\n",
             "position Hero 0\nposition hour=Move day=10/x World 0\n",
             "position Hero 0\nmark Foes icon=swords Danger\n",
             "position Hero 0\nbutton Snow weather=snowy\n",
             "position Hero 0\nbutton Both\n",
             "position Hero 0\nbutton Two words weather=clear\n",             // a label unquoted
             "position Hero 0\nbutton Calm +soft weather=clear\n",
             "position Hero 0\nbutton Calm pick=never weather=clear\n",
             "button Calm weather=clear\n", // no position, for each line that needs one
             "mark Foes icon=swords class=Creature Danger\n",
             "summoner Move\nsummon Beasts Bear Bear\n",
             "position Hero 0\nsummoner Move\nsummon Beasts Bear\n",
             "position Hero 0\nsummoner Move\nsummon Beasts Bear Big Bear\n",
             "position Hero 0\nteleport\n",
             "position Hero 0\nteleport Move Move\n",
             "position Hero 0\nmark Foes icon=nothing class=Creature Danger\n",
             "position Hero 0\nmark Foes icon=swords class=Creature\n",
             "position Hero 0\nmark Foes icon=swords class=Creature health=10.28 Danger\n", // no most
             "position Hero 0\nmark Foes icon=swords class=Creature health=1x/2C Danger\n",
             "position Hero 0\nmark Foes icon=swords class=Box, Danger\n",
             "position Hero 0\nmark Foes icon=swords class=Creature Danger unless opened\n",
             "position Hero 0\nmark Foes icon=swords class=Creature Danger unless =5\n",
             "nothing known\n",
         })
        CHECK(!chromeLines(wrong) && !error.empty());
    for (const char* wrong : {"game G\nexe G.exe\nengine memory\n", "game G\nengine chrome\n", "exe G.exe\nengine chrome\n"})
        CHECK(!xm::chrome::parseManifest(wrong, error) && error.contains("chrome"));

    const auto ranked = chromeLines("position Hero 0\nmark Kings icon=sword class=Creature health=10/14 +hostile _King\n"
                                    "mark Foes icon=swords class=Creature health=10/14 +hostile Danger\nmark All icon=pin class=Creature Danger\n");
    CHECK(ranked && ranked->marks[0].names("Wolf_King;Danger") && !ranked->marks[0].names("Wolf;Danger") &&
          ranked->marks[1].names("Wolf_King;Danger")); // left to the enemies' line once the kings' is off
    CHECK(xm::chrome::withoutMarks("For %STYLE(BOLD)%COLOR(key)HEALERS%COLOR_END%STYLE_END%IMG(role), +5% HP, 10%") == "For HEALERS, +5% HP, 10%");
    CHECK(xm::chrome::withoutMarks("%COLOR(red)A%COLOR_END(+5)") == "A(+5)");
    CHECK(xm::chrome::withoutMarks("%COLOR(red)A%COLOR_ENDB") == "AB" && xm::chrome::withoutMarks("%DAMAGE and %(x) %A(b") == "%DAMAGE and %(x) %A(b");
    CHECK(xm::chrome::characterName("Character;Bear") == "Bear" && xm::chrome::characterName("Bear").empty());
    CHECK(xm::chrome::characterName("!Danger;Two;Character;Wolf;Tier;Two") == "Wolf" && xm::chrome::characterName("Tier;Two;Kind;Man").empty());
}

// A chest emptied that its game closes again once the player is far: remembered until seen filled from near.
static void emptiedSeen()
{
    xm::chrome::EmptiedSeen seen;
    const xm::chrome::Vec3 place{1.0f, 2.0f, 3.0f}, near{1.0f, 2.0f, 8.0f}, far{1.0f, 2.0f, 43.0f};
    CHECK(!seen.emptied(8, place, far, false)); // never seen emptied
    CHECK(seen.emptied(8, place, near, true) && seen.emptied(8, place, far, false));
    CHECK(!seen.emptied(9, place, far, false));
    CHECK(!seen.emptied(8, place, near, false) && !seen.emptied(8, place, far, false)); // filled again
    CHECK(seen.emptied(8, place, far, true) && !seen.emptied(8, {30.0f, 2.0f, 3.0f}, far, false)); // another object there since
}

// Work given to a game's thread: refused until it ticks, done at a tick, the caller told.
static void tickQueue()
{
    using namespace std::chrono_literals;
    xm::TickQueue queue;
    std::string error;
    int done = 0;
    CHECK(!queue.ticking() && !queue.run([&] { ++done; }, 1ms, error) && !error.empty() && done == 0);
    queue.ticked();
    CHECK(queue.ticking() && done == 0); // the one given up on is not done later
    std::atomic<bool> stop{false};
    std::thread game([&] {
        while (!stop)
            queue.ticked(), std::this_thread::sleep_for(1ms);
    });
    CHECK(queue.run([&] { ++done; }, 5s, error) && done == 1);
    CHECK(queue.run([&] { std::this_thread::sleep_for(100ms), ++done; }, 20ms, error) && done == 2); // started: waited out
    bool within = false; // a job given from a job: done at once, in the same tick
    CHECK(queue.run([&] { within = queue.run([&] { ++done; }, 0ms, error) && done == 3; --done; }, 5s, error) && within);
    stop = true;
    game.join();
    CHECK(!queue.run([&] { ++done; }, 1ms, error) && done == 2);
}

class FirstPart {
public:
    virtual ~FirstPart() = default;
    int first = 1;
};
class SecondPart {
public:
    virtual ~SecondPart() = default;
    int second = 2;
};
class WholeObject : public FirstPart, public SecondPart {};

// One part of an object found from another by its class's name, through what the compiler wrote.
static void classLayout()
{
    WholeObject whole;
    const auto first = reinterpret_cast<std::uintptr_t>(static_cast<FirstPart*>(&whole));
    const auto second = reinterpret_cast<std::uintptr_t>(static_cast<SecondPart*>(&whole));
    CHECK(xm::class_layout::baseOf(second, "FirstPart") == first && xm::class_layout::baseOf(first, "SecondPart") == second);
    CHECK(xm::class_layout::classOf(first) == "WholeObject" && xm::class_layout::classOf(second) == "WholeObject" && xm::class_layout::classOf(0).empty());
    CHECK(xm::class_layout::startsObject(first) && !xm::class_layout::startsObject(second) && !xm::class_layout::startsObject(0));
    CHECK(xm::class_layout::baseOf(second, "Unknown") == 0 && xm::class_layout::baseOf(0, "FirstPart") == 0);
}

static void treeOfNodes()
{
    xm::TreeSides leaf, low{.right = reinterpret_cast<std::uintptr_t>(&leaf)}, high;
    const xm::TreeSides top{.left = reinterpret_cast<std::uintptr_t>(&low), .right = reinterpret_cast<std::uintptr_t>(&high)};
    const auto root = reinterpret_cast<std::uintptr_t>(&top);
    const auto nodes = xm::treeNodes(root, 10);
    CHECK(nodes.size() == 4 && std::set(nodes.begin(), nodes.end()).size() == 4 && nodes.front() == root);
    CHECK(xm::treeNodes(root, 2).size() == 2 && xm::treeNodes(0, 10).empty());
    leaf.left = root; // a tree going round, changed while it was read
    CHECK(xm::treeNodes(root, 10).size() == 10);
}

static void lootRules()
{
    using namespace xm::loot;
    CHECK(sourceNamed("chests") == 3 && !sourceNamed("chest"));
    Rules rules{.refused = {"Junk"}};
    CHECK(!rules.takes({.type = "Junk", .value = 1000.0f}) && rules.takes({.type = "Food"}) && rules.takes({.type = "A type the page lacks"}));
    rules.leastValue = 10, rules.mostWeight = 5, rules.leastGrade = 3;
    CHECK(!rules.takes({.type = "Food", .value = 9.0f}) && rules.takes({.type = "Food", .value = 10.0f}));
    CHECK(!rules.takes({.type = "Weapons", .weight = 5.5f}) && rules.takes({.type = "Weapons", .weight = 5.0f}));
    CHECK(!rules.takes({.type = "Weapons", .grade = 2}) && rules.takes({.type = "Weapons", .grade = 3}));
    CHECK(rules.takes({.type = "Food"})); // what the game does not tell refuses nothing
    CHECK(rules.takes({.type = kMoney, .value = 1.0f}));
    rules.refused.emplace(kMoney);
    CHECK(!rules.takes({.type = kMoney, .value = 1.0f}));
    CHECK(!rules.takes({.type = "Food", .quest = true})); // left until asked for, then taken whatever the choices
    rules.quest = true;
    CHECK(rules.takes({.type = "Junk", .value = 0.0f, .weight = 50.0f, .grade = 1, .quest = true}) && !rules.takes({.type = "Junk"}));
    rules.always = {"Parts"}; // no limit for that type, nor from that quality; a type refused stays so
    CHECK(rules.takes({.type = "Parts", .value = 1.0f, .weight = 50.0f, .grade = 1}));
    rules.alwaysGrade = 4;
    CHECK(rules.takes({.type = "Weapons", .value = 1.0f, .weight = 50.0f, .grade = 4}) && !rules.takes({.type = "Weapons", .value = 1.0f, .grade = 3}) &&
          !rules.takes({.type = "Junk", .grade = 5}));
    Rules worth{.leastPerWeight = 10}; // worth its weight: 10 for each unit
    CHECK(!worth.takes({.type = "Food", .value = 19.0f, .weight = 2.0f}) && worth.takes({.type = "Food", .value = 20.0f, .weight = 2.0f}) &&
          worth.takes({.type = "Food", .value = 1.0f, .weight = 0.0f}) && worth.takes({.type = "Food", .value = 1.0f}));
    // How many of one are carried, and the weight still to spare: what is taken counts for the next ones.
    Rules few{.quest = true, .always = {"Parts"}, .mostEach = 3};
    xm::loot::Bag<std::string> bag{.counts = {{"apple", 1}, {"arrow", 3}, {"coin", 9}}, .room = 5.0f};
    const xm::loot::Item apples{.type = "Food", .weight = 1.0f, .count = 2};
    CHECK(!bag.lets(few, {.type = "Ammo"}, "arrow") && bag.lets(few, {.type = "Parts"}, "arrow") && bag.lets(few, {.type = kMoney}, "coin") &&
          bag.lets(few, {.type = "Food"}, "pear"));
    CHECK(bag.lets(few, apples, "apple"));
    bag.took(apples, "apple");
    CHECK(!bag.lets(few, apples, "apple") && bag.room == 3.0f);
    CHECK(bag.lets(few, {.type = "Armor", .weight = 3.0f}, "helmet") && !bag.lets(few, {.type = "Parts", .weight = 2.0f, .count = 2}, "plate") &&
          !bag.lets(few, {.weight = 3.5f, .quest = true}, "idol") && bag.lets(few, {.type = "Armor"}, "mask"));
    bag.room = -0.5f; // a little over the limit, not overloaded yet
    CHECK(bag.lets(few, {.type = "Herbs", .weight = 0.0f, .count = 4}, "mint") && !bag.lets(few, {.type = "Armor", .weight = 0.1f}, "ring"));
    const Rules around = few.around(); // the button's: the player's choices, whatever the moment
    CHECK(!few.on && around.on && around.inCombat && around.whenFull && around.quest && around.mostEach == 3 && !around.theft);
    bag.room.reset(); // they may be overloaded
    CHECK(bag.lets(few, {.type = "Armor", .weight = 50.0f}, "helmet"));
}

static void red3Manifest()
{
    std::string error;
    // A manifest of these lines after a REDengine 3 header.
    const auto red3Lines = [&](const std::string& lines) {
        return xm::red3::parseManifest("game G\nexe G.exe\nengine redengine3\n" + lines, error);
    };
    // hold pausewand: the view at the character's eyes, on the menu's own page.
    const std::string body = "root CR4Game\nposition player.transform\nworld activeWorld\nteleport go({x},{y},{z})\n";
    const auto seen = red3Lines(body + "hold pausewand \"Eyes\" eyes=skull,12,-8 still=player.rests turn=\"Face(Mine, {yaw}, 0.5)\" unless=IsPosing(),inScene\n");
    CHECK(seen && seen->eyes && seen->heldFlags.empty());
    if (seen && seen->eyes) {
        const auto& eyes = *seen->eyes;
        CHECK(eyes.label == "Eyes" && eyes.bone == "skull" && eyes.ahead == 12 && eyes.up == -8 && eyes.hidden.empty() && eyes.still == "player.rests" &&
              eyes.turn && eyes.turn->method == "Face" && eyes.turn->arguments == (std::vector<std::string>{"Mine", "{yaw}", "0.5"}) &&
              eyes.filmed == (std::vector<std::string>{"IsPosing()", "inScene"}));
    }
    for (const char* wrong : {"", "eyes=skull", "eyes=skull,60,0", "eyes=skull,nan,0", "eyes=skull,1,1 hide=a,,b", "eyes=skull,1,1 still=player.rests",
                              "eyes=skull,1,1 turn=Face({yaw})", "eyes=skull,1,1 still=player.rests turn=Face(1)", "eyes=skull,1,1 +loud",
                              "eyes=skull,1,1 view=3", "eyes=skull,1,1 player.rests"})
        CHECK(!red3Lines(body + "hold pausewand Eyes " + wrong + "\n") && error.contains("hold pausewand <label>"));
    CHECK(!red3Lines(body + "hold pausewand A eyes=b,1,1\nhold pausewand B eyes=b,1,1\n") && error.contains("once"));
    CHECK(!red3Lines("root CR4Game\nhold pausewand Eyes eyes=skull,1,1\n") && error.contains("position"));
    CHECK(!red3Lines(body + "hold pausewand Eyes eyes=skull,1,1 hide=mask\n") && error.contains("hide="));
    // holdeach: in each object of an array, a float property kept at another, maybe only where a bool property is true.
    const auto eachesParsed = red3Lines("root CR4Game\nholdeach Potions player.effectManager.effects if isPotionEffect timeLeft=duration\n"
                                        "holdeach All player.effectManager.effects timeLeft=duration\n");
    CHECK(eachesParsed);
    if (eachesParsed) {
        const auto& first = eachesParsed->heldEaches.at(0);
        CHECK(first.label == "Potions" && first.array == "player.effectManager.effects" && first.when == "isPotionEffect" &&
              first.field == "timeLeft" && first.from == "duration" && eachesParsed->heldEaches.at(1).when.empty());
    }
    CHECK(!red3Lines("root CR4Game\nholdeach Potions player.effectManager.effects timeLeft\n") && error.contains("holdeach"));
    // The enemies' bars: their health, and another stat of theirs under it.
    const auto bars = red3Lines("health manager stats healthKind 0c 0 4 8 posture=7@isPerson\n");
    CHECK(bars && bars->health.size == 0x0c && bars->health.kindAt == 8 && bars->health.posture == 7 && bars->health.postureIf == "isPerson");
    CHECK(red3Lines("health manager stats healthKind 0c 0 4 8\n")->health.posture == -1);
    for (const char* wrong : {"0c 0 4 8 posture=", "0c 0 4 8 posture=7", "0c 0 4 8 posture=7@", "0c 0 4 8 posture=-1@a", "0c 0 4 8 posture=7@a b", "0c 0 4 8 posture=x@a",
                              "0c 0 4 posture=7@a", "0c 0 4 8 stance=7@a"})
        CHECK(!red3Lines(std::format("health manager stats healthKind {}\n", wrong)) && error.contains("health"));
    // With methods: called on each thing of an array, or of classes near the character.
    const std::string around = "root CR4Game\nstorage 40 18 14 20\nposition player.transform\nworld activeWorld\nteleport tptopos({x},{y},{z})\n";
    const auto called = red3Lines(around + "holdeach Plants near=5 MyPlant,MyBush unless isEmpty Gather(); OnGathered( 2, MyKind )\n"
                                           "holdeach Calm player.enemies Forgive()\n");
    CHECK(called && called->callEaches.size() == 2 && called->heldEaches.empty());
    if (called && called->callEaches.size() == 2) {
        const auto& plants = called->callEaches[0];
        CHECK(plants.things.label == "Plants" && plants.within == 5 && plants.things.unless && plants.things.condition == "isEmpty" &&
              (plants.things.classes == std::vector<std::string>{"MyPlant", "MyBush"}) && plants.calls.size() == 2 &&
              plants.calls[0].method == "Gather" && plants.calls[0].arguments.empty() &&
              (plants.calls[1].arguments == std::vector<std::string>{"2", "MyKind"}));
        CHECK(called->callEaches[1].things.array == "player.enemies" && called->callEaches[1].within == 0);
    }
    for (const char* wrong : {"MyPlant Gather()", "near=0 MyPlant Gather()", "near=5 Gather()", "near=5 MyPlant Gather(", "near=5 MyPlant Gather(1,)x",
                              "near=5 MyPlant if Gather()", "near=5 player.effects timeLeft=duration"})
        CHECK(!red3Lines(around + "holdeach Plants " + wrong + "\n") && error.contains("holdeach"));
    CHECK(!red3Lines("root CR4Game\nstorage 40 18 14 20\nholdeach Plants near=5 MyPlant Gather()\n") && error.contains("position"));
    // Auto loot's: where the things lie, whose they are, and how the scripts take one item.
    const std::string bag = around + "texts t\nitembundle b\nitemfiles f\ngive add('{key}',{count})\nitems 140 98 58 54 id=60 category=5c tags=24\n"
                                     "inventory player.bag take=\"Give({to}, {item}, {count}, true)\" weight=Weigh quality=Rate grades=Plain,\"Very fine\" "
                                     "graded=Weapons leaves=Hidden quest=Quest,Errand combat=player.fights full=player.Has(TooMuch) load=player.Load() limit=player.Limit()\n";
    const auto looting = red3Lines(bag + "holdeach \"Auto loot\" near=5 loot=chests from=bag owned=!free skip=locked,!enabled,fact# MyChest OnClosed()\n");
    CHECK(looting && looting->loot && looting->callEaches.size() == 1);
    if (looting && looting->loot && looting->callEaches.size() == 1) {
        const auto& chests = looting->callEaches[0];
        CHECK(chests.source == 3 && chests.from == "bag" && chests.owned.size() == 1 && chests.owned[0].negate && chests.owned[0].property == "free" &&
              chests.skipped.size() == 3 && !chests.skipped[0].negate && chests.skipped[1].property == "enabled" && chests.skipped[2].counted &&
              chests.skipped[2].property == "fact" && chests.calls.size() == 1);
        const auto& take = *looting->loot;
        CHECK(looting->inventory == "player.bag" && take.take.method == "Give" && take.take.arguments.size() == 4 && take.weight == "Weigh" &&
              take.quality == "Rate" && take.grades.back() == "Very fine" && take.left.size() == 1 && take.quest.size() == 2 && take.combat == "player.fights" &&
              take.full.of == "player" && take.full.call.method == "Has" && take.load.call.method == "Load" && take.limit.of == "player" && looting->items.id == 0x60 && looting->items.tags == 0x24);
    }
    CHECK(!red3Lines(bag + "holdeach \"Auto loot\" near=5 loot=chests from=bag MyChest OnClosed()\nholdeach \"Auto loot\" near=5 MyPlant Gather()\n") &&
          error.contains("without loot="));
    for (const char* wrong : {"loot=roof from=bag", "loot=chests", "from=bag", "skip=locked", "loot=chests from=bag skip=a,,b", "loot=chests from=bag owned=!"})
        CHECK(!red3Lines(bag + "holdeach \"Auto loot\" near=5 " + wrong + " MyChest OnClosed()\n") && error.contains("holdeach"));
    CHECK(!red3Lines(around + "holdeach \"Auto loot\" near=5 loot=chests from=bag MyChest OnClosed()\n") && error.contains("take="));
    for (const char* wrong : {"weight=Weigh", "take=Give({to})", "take=Give({item}) full=Has(TooMuch)", "take=Give({item}) quality=Rate",
                              "take=Give({item}) leaves=a,,b", "take=Give({item}) quest=a,,b", "take=Give({item}) heavy=1", "bag"})
        CHECK(!red3Lines(std::string("root CR4Game\ninventory player.bag ") + wrong + "\n") && error.contains("inventory"));
    CHECK(!red3Lines("items 140 98 58 54 id=60 category=5c\n") && error.contains("items"));
    const auto mapped = red3Lines("worldmap Vale world=northland size=8625 levels=2-4 tile=1024 ../../content/content0/texture.cache gui_new\\maps\\northland\\\n");
    CHECK(mapped && mapped->worldMaps.size() == 1 && mapped->worldMaps[0].world == "northland" && mapped->worldMaps[0].size == 8625 &&
          mapped->worldMaps[0].lowest == 2 && mapped->worldMaps[0].highest == 4 && mapped->worldMaps[0].tile == 1024 &&
          mapped->worldMaps[0].prefix == "gui_new\\maps\\northland\\");
    CHECK(!red3Lines("worldmap Vale world=northland size=8625 levels=4-2 tile=1024 c p\n") && error.contains("worldmap"));
    const auto quoted = red3Lines("worldmap \"White Field\" world=first_village size=2000 levels=1-3 tile=1024 c p\n");
    CHECK(quoted && quoted->worldMaps.size() == 1 && quoted->worldMaps[0].label == "White Field");
    const auto pinned = red3Lines("worldmap V world=n size=10 levels=1-2 tile=8 c p pins=b.bundle:game\\pins.w2em travel=RoadSign,Harbor names=map_spot_\n");
    CHECK(pinned && pinned->worldMaps[0].pinsBundle == "b.bundle" && pinned->worldMaps[0].pinsFile == "game\\pins.w2em" &&
          (pinned->worldMaps[0].travel == std::vector<std::string>{"RoadSign", "Harbor"}) && pinned->worldMaps[0].names == "map_spot_");
    CHECK(!red3Lines("worldmap V world=n size=10 levels=1-2 tile=8 c p pins=b.bundle:f\n") && error.contains("travel"));
    for (const char* alone : {"travel=Road", "names=map_spot_", "pins=b.bundle: travel=Road", "pins=:f travel=Road"})
        CHECK(!red3Lines(std::format("worldmap V world=n size=10 levels=1-2 tile=8 c p {}\n", alone)));
    CHECK(!red3Lines("worldmap V world=n size=10 levels=1-2 tile=8 c p colour=red\n") && error.contains("options"));
    CHECK(!red3Lines("worldmap V world=n size=10 levels=1-2 tile=2048 c p\n") && error.contains("tile="));
    CHECK(!red3Lines("worldmap V world=n size=10 levels=1-2 tile=8 c p\nworldmap W world=m size=10 levels=1-2 tile=16 c p\n") &&
          error.contains("tile="));
    // map pins and map pin: the pins' state and the kinds shown, after the worldmap lines.
    const std::string mapHead = "worldmap V world=n size=10 levels=1-2 tile=8 c p\n";
    const std::string pinsLine = "map pins system=GetMap known=IsKnown,IsFound done=IsDone\n";
    const auto kinds = red3Lines(mapHead + pinsLine + "map pin \"Hidden treasure\" types=Hunt,Chest icon=chest +done\nmap pin Boards types=Board icon=scroll\n");
    CHECK(kinds && kinds->mapPins && kinds->mapPins->system == "GetMap" &&
          (kinds->mapPins->known == std::vector<std::string>{"IsKnown", "IsFound"}) && (kinds->mapPins->done == std::vector<std::string>{"IsDone"}) &&
          kinds->mapPins->kinds.size() == 2 && kinds->mapPins->kinds[0].label == "Hidden treasure" && kinds->mapPins->kinds[0].ends &&
          (kinds->mapPins->kinds[0].types == std::vector<std::string>{"Hunt", "Chest"}) && !kinds->mapPins->kinds[1].ends &&
          kinds->mapPins->kinds[1].icon == "scroll");
    const auto again = red3Lines("switch Mending +again give('Mend') / take('Mend')\n");
    CHECK(again && again->toggles[0].again && again->toggles[0].command == "give('Mend') / take('Mend')");
    CHECK(!red3Lines("switch Mending +again shield()\n") && error.contains("+again"));
    const auto stated = red3Lines("switch Untouchable state=player.guard&800000 shield()\n");
    CHECK(stated && stated->toggles[0].state == "player.guard" && stated->toggles[0].mask == 0x800000 && stated->toggles[0].command == "shield()");
    for (const char* wrong : {"state=player.guard shield()", "state=player.guard&0 shield()", "state=player.guard&zz shield()", "state=&80 shield()", "state=player.guard&80 a() / b()"})
        CHECK(!red3Lines(std::string("switch Untouchable ") + wrong + "\n") && error.contains("state="));
    CHECK(!red3Lines(pinsLine) && error.contains("map pins"));                     // no worldmap before
    const auto placed = red3Lines(mapHead + "map pins system=G known=A done=B placed=CountPins,HereNow\n");
    CHECK(kinds->mapPins->placed.empty() && placed && (placed->mapPins->placed == std::vector<std::string>{"CountPins", "HereNow"}));
    CHECK(!red3Lines(mapHead + "map pins system=G known=A done=B placed=CountPins\n") && error.contains("placed="));
    CHECK(!red3Lines(mapHead + "map pins system=G known=A done=B paced=A,B\n") && error.contains("placed="));
    CHECK(!red3Lines(mapHead + pinsLine + pinsLine) && error.contains("once"));
    CHECK(!red3Lines(mapHead + "map pins system=G known=A\n") && error.contains("done="));
    CHECK(!red3Lines(mapHead + "map pin A types=B icon=chest\n") && error.contains("after the map pins"));
    CHECK(!red3Lines(mapHead + pinsLine + "map pin A types=B icon=castle\n") && error.contains("map pin"));
    CHECK(!red3Lines(mapHead + pinsLine + "map pin A types=B, icon=chest\n") && error.contains("map pin"));
    CHECK(!red3Lines(mapHead + pinsLine + "map pin A types=B icon=chest +loud\n") && error.contains("map pin"));
    CHECK(!red3Lines(mapHead + "map place A B\n") && error.contains("map <pins|pin>"));
    {
        // A map pins resource made by hand: names, one export holding the array of one pin.
        const std::vector<std::string> names = {"", "mappinsInfo", "array:2,0,SEntityMapPinInfo", "entityName", "CName", "sign_a",
                                                "entityType", "RoadSign", "entityPosition", "Vector", "X", "Float", "Y", "Z", "W"};
        std::string strings, nameTable, data;
        const auto put16 = [](std::string& s, std::uint16_t v) { s.append(reinterpret_cast<const char*>(&v), 2); };
        const auto put32 = [](std::string& s, std::uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); };
        for (const auto& name : names) {
            put32(nameTable, static_cast<std::uint32_t>(strings.size()));
            put32(nameTable, 0);
            strings += name + '\0';
        }
        const auto property = [&](std::string& s, std::uint16_t name, std::uint16_t type, const std::string& value) {
            put16(s, name), put16(s, type), put32(s, static_cast<std::uint32_t>(value.size() + 4)), s += value;
        };
        std::string vec(1, '\0');
        const std::uint16_t axes[] = {10, 12, 13, 14}; // X, Y, Z, W in the names
        const float values[] = {1.5f, -2.0f, 3.0f, 1.0f};
        for (std::size_t i = 0; i < 4; ++i)
            property(vec, axes[i], 11, std::string(reinterpret_cast<const char*>(&values[i]), 4));
        put16(vec, 0);
        std::string pin(1, '\0'), cname5, cname7;
        put16(cname5, 5), put16(cname7, 7);
        property(pin, 3, 4, cname5), property(pin, 6, 4, cname7), property(pin, 8, 9, vec);
        put16(pin, 0);
        std::string array;
        put32(array, 1), array += pin;
        data = std::string(1, '\0');
        property(data, 1, 2, array);
        put16(data, 0);
        const std::uint32_t head = 0x28 + 12 * 10;
        std::string file;
        put32(file, 0x57325243);
        file.resize(0x28, '\0');
        const std::uint32_t stringsAt = head, namesAt = stringsAt + static_cast<std::uint32_t>(strings.size());
        const std::uint32_t exportsAt = namesAt + static_cast<std::uint32_t>(nameTable.size()), dataAt = exportsAt + 24;
        for (int i = 0; i < 10; ++i) {
            const std::uint32_t at = i == 0 ? stringsAt : i == 1 ? namesAt : i == 4 ? exportsAt : 0;
            const std::uint32_t count = i == 0 ? static_cast<std::uint32_t>(strings.size()) : i == 1 ? static_cast<std::uint32_t>(names.size()) : i == 4 ? 1 : 0;
            put32(file, at), put32(file, count), put32(file, 0);
        }
        file += strings + nameTable;
        std::string exported;
        put16(exported, 0), put16(exported, 0), put32(exported, 0), put32(exported, static_cast<std::uint32_t>(data.size()));
        put32(exported, dataAt), put32(exported, 0), put32(exported, 0);
        file += exported + data;
        const auto pins = xm::red3::mapPins(file);
        CHECK(pins.size() == 1 && pins[0].name == "sign_a" && pins[0].type == "RoadSign" && pins[0].x == 1.5 && pins[0].y == -2.0 && pins[0].z == 3.0);
        CHECK(xm::red3::mapPins(file.substr(0, file.size() - 6)).empty()); // cut short: nothing, no read past the end
    }
    CHECK(!red3Lines("worldmap Vale world=northland size=8625 levels=2-4 c p\n") && error.contains("worldmap"));
    CHECK(!red3Lines("holdeach Potions player.effects timeLeft=duration\n") && error.contains("root line"));
    const auto manifest = xm::red3::parseManifest(
        "# a comment\ngame Some Game\nexe Game.exe\nengine redengine3\nversion 1.0.0\n"
        "button \"Restore vitality\" healme()\ndescribe \"Restore vitality\" Vitality back to its maximum.\n"
        "gold addmoney({count})\namount \"Experience to add\" default=1000 addexp({count})\n"
        "switch Invincible god()\nbutton world Fog changeweather('WT_Fog')\nswitch world \"Fast travel\" AllowFT({on})\n"
        "speed slow({speed})\nsummoner spawn('{alias}',{count})\nsummon \"Cursed ones\" werewolf werewolf_lvl2\n"
        "itembundle content/items.bundle\nitemfiles def_item\ntexts {language}.w3strings\ngive additem('{key}',{count})\n"
        "root CR4Game\nshow Level player.levelManager.level\nshow Crowns player.inv#Crowns\nitems 140 68 58 54\n"
        "position player.transform\nworld activeWorld\nteleport tptopos({x},{y},{z})\ninventory player.inv\n",
        error);
    CHECK(manifest);
    if (!manifest)
        return;
    CHECK(manifest->game == "Some Game" && manifest->exe == "Game.exe" && manifest->supportVersion == "1.0.0");
    CHECK(manifest->calls.size() == 1 && manifest->calls[0].label == "Restore vitality" && manifest->calls[0].command == "healme()");
    CHECK(manifest->descriptions.at("Restore vitality") == "Vitality back to its maximum.");
    CHECK(manifest->gold == "addmoney({count})" && manifest->speed == "slow({speed})" && manifest->speedOwn.method.empty());
    const auto unscaled = red3Lines("speed slow({speed}) / DropScale(Slowed)\n");
    CHECK(unscaled && unscaled->speed == "slow({speed})" && unscaled->speedOwn.method == "DropScale" && unscaled->speedOwn.name == "Slowed");
    for (const char* wrong : {"slow({speed}) / DropScale", "slow({speed}) / DropScale()", "slow({speed}) / (Slowed)"})
        CHECK(!red3Lines(std::string("speed ") + wrong + "\n") && error.contains("speed <command"));
    CHECK(manifest->summon == "spawn('{alias}',{count})" && manifest->creatures.size() == 1 &&
          manifest->creatures[0].group == "Cursed ones" && manifest->creatures[0].nameKey == "werewolf" &&
          manifest->creatures[0].alias == "werewolf_lvl2");
    // Values read from the game's objects: where they start, each path, an inventory's items layout in hexadecimal.
    CHECK(manifest->root == "CR4Game" && manifest->shows.size() == 2 && manifest->shows[1].label == "Crowns" &&
          manifest->shows[1].command == "player.inv#Crowns");
    CHECK(manifest->items.array == 0x140 && manifest->items.size == 0x68 && manifest->items.name == 0x58 &&
          manifest->items.quantity == 0x54);
    // An items line short of a number, with one not hexadecimal, or an item size of 0; show lines without root: refused.
    for (const char* line : {"items 140 68 58\n", "items 140 68 58 5g\n", "items 140 0 58 54\n"})
        CHECK(!red3Lines(line) &&
              error.find("items <array offset>") != std::string::npos);
    CHECK(!red3Lines("show Level player.level\n") &&
          error.find("root line") != std::string::npos);
    // Saved positions: where the character stands, its world, and the command that moves it, together only.
    CHECK(manifest->position == "player.transform" && manifest->world == "activeWorld" && manifest->teleport == "tptopos({x},{y},{z})");
    CHECK(!red3Lines("root R\nposition player.transform\n") &&
          error.find("position, world and teleport together") != std::string::npos);
    // The free camera: the game's object's method turning it on and off, the getters of its place and state (with root).
    const auto camera = red3Lines("root R\nfreecamera EnableFreeCamera GetFreeCameraPosition IsFreeCameraEnabled\n");
    CHECK(camera && camera->freeCamera == "EnableFreeCamera" && camera->freeCameraGetter == "GetFreeCameraPosition"
          && camera->freeCameraState == "IsFreeCameraEnabled");
    for (const char* lines : {"freecamera EnableFreeCamera GetFreeCameraPosition IsFreeCameraEnabled\n", "root R\nfreecamera EnableFreeCamera GetFreeCameraPosition\n"})
        CHECK(!red3Lines(lines) &&
              error.find("freecamera <method> <place getter> <state getter>") != std::string::npos);
    // The player's keys: forward and back on the vertical axis, right and left on the other, Jump up and Sprint faster;
    // a pad's and the mouse's left out, each key once; only the on-foot section's ([Exploration]): the horse's Up is not.
    const xm::red3::Bindings keys = xm::red3::parseBindings(
        "[Horse]\r\nIK_Up=(Action=GI_AxisLeftY,State=Axis,Value=1)\r\n"
        "[Exploration]\r\nIK_E=(Action=GI_AxisLeftY,State=Axis,Value=1)\r\nIK_F=(Action=GI_AxisLeftX,State=Axis,Value=1)\r\n"
        "IK_S=(Action=GI_AxisLeftX,State=Axis,Value=-1)\r\nIK_Pad_LeftAxisY=(Action=GI_AxisLeftY)\r\n"
        "IK_D=(Action=GI_AxisLeftY,State=Axis,Value=-1)\r\nIK_E=(Action=GI_AxisLeftY,State=Axis,Value=1)\r\n"
        "IK_LShift=(Action=Sprint)\r\nIK_Pad_A_CROSS=(Action=Sprint)\r\nIK_Q=(Action=Jump)\r\nIK_Q=(Action=JumpBack)\r\n"
        "[Boat]\r\nIK_Down=(Action=GI_AxisLeftY,State=Axis,Value=-1)\r\n");
    CHECK(keys.found() && keys.forward == std::vector<int>{'E'} && keys.back == std::vector<int>{'D'} &&
          keys.left == std::vector<int>{'S'} && keys.right == std::vector<int>{'F'} && keys.up == std::vector<int>{'Q'} &&
          keys.fast == std::vector<int>{0xA0}); // VK_LSHIFT
    CHECK(xm::red3::virtualKey("IK_F8") == 0x77 && xm::red3::virtualKey("IK_NumPad4") == 0x64 && // VK_F8, VK_NUMPAD4
          xm::red3::virtualKey("IK_Space") == 0x20 && xm::red3::virtualKey("IK_MouseX") == 0 && xm::red3::virtualKey("E") == 0);
    CHECK(!xm::red3::parseBindings("[Empty]\r\n").found());
    const auto bound = red3Lines("bindings My Game/input.settings\n");
    CHECK(bound && bound->bindings == "My Game/input.settings");
    // The Overlay page: the game's camera through the world's director (offsets in hexadecimal), and an array's things.
    const auto marked = red3Lines("root R\ncamera activeWorld GetCameraDirector 70 80 a0\n"
                                                "mark Enemies icon=swords +hostile player.hostileEnemies\nmark \"Loot bags\" icon=bag world.bags\n");
    CHECK(marked && marked->camera.world == "activeWorld" && marked->camera.getter == "GetCameraDirector" &&
          marked->camera.place == 0x70 && marked->camera.angles == 0x80 && marked->camera.fov == 0xA0);
    CHECK(marked && marked->marks.size() == 2 && marked->marks[0].icon == "swords" && marked->marks[0].hostile && !marked->marks[0].treasure &&
          marked->marks[0].array == "player.hostileEnemies" && marked->marks[1].label == "Loot bags");
    for (const char* lines : {"camera activeWorld GetCameraDirector 70 80\n", "camera activeWorld GetCameraDirector 70 80 zz\n"})
        CHECK(!red3Lines(lines) &&
              error.find("camera <world>") != std::string::npos);
    // Stored entities of classes, maybe with a condition; the storage's layout in hexadecimal.
    const auto stored = red3Lines("root R\ncamera w GetCameraDirector 70 80 a0\n"
                                                "items 1 2 3 4\nstorage 10040 18 14 20\nmark Chests icon=chest +treasure W3AnimatedContainer,W3Container if inv#*\n"
                                                "mark Herbs icon=leaf W3Herb unless isEmpty\n");
    CHECK(stored && stored->storage.member == 0x10040 && stored->storage.elements == 0x18 && stored->storage.count == 0x14 &&
          stored->storage.size == 0x20 && stored->marks.size() == 2);
    CHECK(stored && (stored->marks[0].classes == std::vector<std::string>{"W3AnimatedContainer", "W3Container"}) &&
          stored->marks[0].condition == "inv" && stored->marks[0].holds && stored->marks[0].tag.empty() && !stored->marks[0].unless && stored->marks[0].array.empty() &&
          (stored->marks[1].classes == std::vector<std::string>{"W3Herb"}) && stored->marks[1].unless);
    CHECK(!red3Lines("root R\ncamera w g 70 80 a0\nmark Herbs icon=leaf W3Herb\n") &&
          error.find("need the storage line") != std::string::npos);
    CHECK(!red3Lines("root R\ncamera w g 70 80 a0\nstorage 1 2 3 4\n"
                                   "mark Chests icon=chest +treasure W3Container if inv#*\n") &&
          error.find("need the items line") != std::string::npos);
    // What an inventory holds: anything, or an item having a tag.
    const auto holding = [&](const char* condition) {
        return red3Lines(std::format("root R\ncamera w g 70 80 a0\nitems 1 2 3 4\nstorage 1 2 3 4\nmark X icon=chest W3Container if {}\n"
                                     "itembundle b\nitemfiles f\ntexts t\ngive additem('{{key}}',{{count}})\n", condition));
    };
    const auto relics = holding("inv#tag:relic");
    CHECK(relics && relics->marks[0].condition == "inv" && relics->marks[0].holds && relics->marks[0].tag == "relic");
    CHECK(!red3Lines("root R\ncamera w g 70 80 a0\nitems 1 2 3 4\nstorage 1 2 3 4\nmark X icon=chest W3Container if inv#tag:relic\n") &&
          error.find("need the Add items lines") != std::string::npos);
    // Or an enumeration's property, by the values it may hold.
    const auto guests = holding("groupKind=1,3");
    CHECK(guests && guests->marks[0].condition == "groupKind" && (guests->marks[0].values == std::vector<int>{1, 3}) && !guests->marks[0].holds);
    const auto bounds = holding("groupKind=0,255");
    CHECK(bounds && (bounds->marks[0].values == std::vector<int>{0, 255}));
    CHECK(!red3Lines("mark Guests icon=pin +hostile +neutral W3Guest\n") && error.find("one of them") != std::string::npos);
    for (const char* condition : {"inv#", "inv#relic", "inv#tag:", "#*", "#tag:relic", "groupKind=", "groupKind=1,", "groupKind=256", "groupKind=-1", "groupKind=one", "=1"})
        CHECK(!holding(condition) && error.find("mark <label>") != std::string::npos);
    CHECK(!red3Lines("mark Foes icon=swords +hostile player.hostileEnemies if alive\n") &&
          error.find("mark <label>") != std::string::npos); // an array's path takes no condition
    CHECK(!red3Lines("mark Herbs icon=leaf W3Herb when isEmpty\n") &&
          error.find("mark <label>") != std::string::npos);
    CHECK(!red3Lines("mark Enemies icon=swords +foe player.a\n") &&
          error.find("mark <label>") != std::string::npos);
    CHECK(!red3Lines("root R\nmark Enemies icon=swords +hostile player.a\n") &&
          error.find("root and camera lines") != std::string::npos);
    // The Overlay hidden by native getters or bool properties.
    const auto hidden = red3Lines("root R\n"
                                                "overlayhide GetPhotomodeEnabled()\noverlayhide isDialogOrCutscenePlaying\n");
    CHECK(hidden && hidden->overlayHides.size() == 2 && hidden->overlayHides[0] == "GetPhotomodeEnabled()" &&
          hidden->overlayHides[1] == "isDialogOrCutscenePlaying");
    CHECK(!red3Lines("overlayhide a b\n") &&
          error.find("overlayhide <getter()>") != std::string::npos);
    // A hold line: a switch keeping a bool property at 0 or 1 (with root).
    const auto held = red3Lines("root R\n"
                                              "hold Invisibility player.isGameplayVisible 0\n");
    CHECK(held && held->heldFlags.size() == 1 && held->heldFlags[0].label == "Invisibility" &&
          held->heldFlags[0].path == "player.isGameplayVisible" && held->heldFlags[0].value == 0 &&
          held->heldFlags[0].size == 1);
    // An int or a float property: its four bytes, the value's bits.
    const auto numbers = red3Lines("root R\nhold Wear params.WEAR_SHIELD_LOSS_ODDS int:-2\n"
                                   "hold XP expGlobalMod_tests float:3\n");
    const float three = 3.0f;
    CHECK(numbers && numbers->heldFlags.size() == 2 && numbers->heldFlags[0].size == 4 &&
          numbers->heldFlags[0].value == 0xFFFFFFFEu && numbers->heldFlags[1].size == 4 &&
          numbers->heldFlags[1].value == std::bit_cast<std::uint32_t>(three));
    // A title line: conditions, a getter or a path, "!" to negate one.
    const auto titled = red3Lines("title !IsActive() !IsLoadingScreenVideoPlaying() player.x\n");
    CHECK(titled && (titled->titleConditions == std::vector<std::string>{"!IsActive()", "!IsLoadingScreenVideoPlaying()", "player.x"}));
    const auto byClass = red3Lines("title GetGuiManager().GetRootMenu()=CR4CommonMainMenu*\n");
    CHECK(byClass && byClass->titleConditions.size() == 1 &&
          byClass->titleConditions[0] == "GetGuiManager().GetRootMenu()=CR4CommonMainMenu*");
    for (const char* line : {"title\n", "title !\n", "title !()\n", "title GetRootMenu()=\n", "title =CR4Menu\n",
                             "title GetGuiManager.GetRootMenu()=CR4Menu\n", "title GetGuiManager()..GetRootMenu()=CR4Menu\n"})
        CHECK(!red3Lines(line) && error.find("title <getter()>") != std::string::npos);
    // A choice of factors (factors=, the first 1) over float properties.
    const auto scaled = red3Lines("root R\nchoice \"Experience multiplier\" factors=1,2,3,5,10 expA expB\n");
    CHECK(!red3Lines("root R\nmultiplier X 1,2 a\n") && !red3Lines("root R\nfactor X base=1 1,2 c({value})\n")); // the older forms: gone
    CHECK(scaled && scaled->multipliers.size() == 1 && scaled->multipliers[0].label == "Experience multiplier" &&
          (scaled->multipliers[0].factors == std::vector<float>{1, 2, 3, 5, 10}) &&
          (scaled->multipliers[0].paths == std::vector<std::string>{"expA", "expB"}));
    for (const char* line : {"root R\nchoice X factors=2,3 a\n", "root R\nchoice X factors=1 a\n", "root R\nchoice X factors=1,2,2 a\n",
                             "root R\nchoice X factors=1,0 a\n", "root R\nchoice X factors=1,2, a\n", "root R\nchoice X factors=1,2\n",
                             "root R\nchoice X factors=1,x a\n", "root R\nchoice X factors=1,inf a\n", "root R\nchoice X factors=1,nan a\n",
                             "root R\nchoice X factors=1,2 a a\n", "root R\nchoice X factors=1,2 a\nchoice Y factors=1,3 a\n"})
        CHECK(!red3Lines(line) && error.find("choice <label>") != std::string::npos);
    CHECK(!red3Lines("choice X factors=1,2 a\n") && error.find("need the root line") != std::string::npos);
    // What an ability's definition says is a path like another.
    const auto defined = red3Lines("root R\nchoice X factors=1,2 ability:Base.speed.min ability:Base.speed.max\n");
    CHECK(defined && defined->multipliers.size() == 1 && defined->multipliers[0].paths.size() == 2);
    // The game's own value: the first seen, or the game's since (not the menu's) where no save holds it.
    for (const char* path : {"ability:Base.speed.min", "player.component(CMoving):40"}) {
        CHECK(xm::red3::ownValue(path, {}, {}, 7) == 7 && xm::red3::ownValue(path, 7, 14, 14) == 7);
        CHECK(xm::red3::ownValue(path, 7, 14, 10) == 10);
    }
    CHECK(xm::red3::ownValue("player.expA", 7, 14, 10) == 7 && xm::red3::ownValue("player.expA", {}, {}, 10) == 10);
    // A choice with base=: factors running a command with {value}, the base times the factor (or divided by it).
    const auto flowing = red3Lines("choice world \"Time flow\" factors=1,0.5,0.333 base=0.25 settime({value})\n"
                                   "choice Range factors=1,1.5,2 base=1 +divide setzoom({value}); refresh()\n");
    CHECK(flowing && flowing->factorLines.size() == 2 && flowing->factorLines[0].label == "Time flow" &&
          flowing->factorLines[0].world && !flowing->factorLines[0].divide && flowing->factorLines[0].base == 0.25f &&
          (flowing->factorLines[0].factors == std::vector<float>{1, 0.5f, 0.333f}) &&
          flowing->factorLines[1].divide && !flowing->factorLines[1].world &&
          flowing->factorLines[1].command == "setzoom({value}); refresh()");
    CHECK(flowing && xm::red3::factorCommand(flowing->factorLines[0], 1) == "settime(0.25)" &&
          xm::red3::factorCommand(flowing->factorLines[0], 0.5f) == "settime(0.125)" &&
          xm::red3::factorCommand(flowing->factorLines[1], 2) == "setzoom(0.5); refresh()");
    // Without base=, a choice is the paths' form (above): "choice X factors=1,2 c({value})" multiplies the path c({value}).
    for (const char* line : {"choice X factors=1,2 base=0 c({value})\n", "choice X factors=1,2 base=-1 c({value})\n",
                             "choice X factors=1,2 base=nan c({value})\n", "choice X factors=1,2 base=1x c({value})\n",
                             "choice X factors=2,3 base=1 c({value})\n", "choice X factors=1,0 base=1 c({value})\n",
                             "choice X factors=1,2 base=1 c()\n", "choice X factors=1,2 base=1\n", "choice X factors=1,2 base=1 +times c({value})\n",
                             "choice X factors=1,2 base=1 step=2 c({value})\n"})
        CHECK(!red3Lines(line) && error.find("choice [world] <label>") != std::string::npos);
    CHECK(xm::syntax::factorName(2) == "×2" && xm::syntax::factorName(0.5f) == "×0.5");
    // Several properties on one line: one entry each, the line's label.
    const auto pairs = red3Lines("root R\nhold \"No wear\" params.A int:0 params.B int:0 flag 1\n");
    CHECK(pairs && pairs->heldFlags.size() == 3 && pairs->heldFlags[2].label == "No wear" &&
          pairs->heldFlags[1].path == "params.B" && pairs->heldFlags[2].size == 1 && pairs->heldFlags[2].value == 1 &&
          !pairs->heldFlags[0].sameSwitch && pairs->heldFlags[1].sameSwitch && pairs->heldFlags[2].sameSwitch);
    const auto twice = red3Lines("root R\nhold X a 0\nhold X b 1\n"); // two lines of one label: two switches
    CHECK(twice && twice->heldFlags.size() == 2 && !twice->heldFlags[1].sameSwitch);
    CHECK(!red3Lines("root R\nhold X params.A int:0 params.B\n") && error.find("hold <label>") != std::string::npos);
    for (const char* line : {"root R\nhold Invisibility player.x\n", "root R\nhold Invisibility player.x 2\n",
                             "root R\nhold X player.x int:a\n", "root R\nhold X player.x float:\n",
                             "root R\nhold X player.x int:1.5\n", "root R\nhold X player.x float:nan\n",
                             "root R\nhold X player.x float:inf\n"})
        CHECK(!red3Lines(line) &&
              error.find("hold <label>") != std::string::npos);
    CHECK(!red3Lines("hold Invisibility player.x 0\n") &&
          error.find("need the root line") != std::string::npos);
    // The health line: the manager, its stats and kind properties, then the stats' layout in hexadecimal.
    const auto healthy = red3Lines("health abilityManager statPoints "
                                                 "usedGaugeKind 0c 10 4 8\n");
    CHECK(healthy && healthy->health.manager == "abilityManager" && healthy->health.stats == "statPoints" &&
          healthy->health.kind == "usedGaugeKind" && healthy->health.size == 12 && healthy->health.current == 16 &&
          healthy->health.most == 4 &&
          healthy->health.kindAt == 8);
    CHECK(!red3Lines("health abilityManager statPoints usedGaugeKind 0c\n") && error.find("health <manager>") != std::string::npos);
    // The pictures line: the texture cache and the part of its names the icon paths follow, both needed.
    const auto pictured = red3Lines("pictures ../t.cache gui_new\\\n");
    CHECK(pictured && pictured->iconCache == "../t.cache" && pictured->iconPart == "gui_new\\");
    CHECK(!red3Lines("pictures ../t.cache\n") &&
          error.find("pictures <texture cache>") != std::string::npos);
    // The Inventory page's Remove: its command, on the Inventory page only.
    CHECK(manifest->remove.empty());
    CHECK(!red3Lines("remove removeitem('{key}')\n") &&
          error.find("needs the inventory line") != std::string::npos);
    // The Inventory page: the inventory's path, read with the items layout and named by the catalog (refused without).
    CHECK(manifest->inventory == "player.inv");
    CHECK(!red3Lines("root R\nitems 1 2 3 4\ninventory player.inv\n") &&
          error.find("the Add items lines") != std::string::npos);
    // An items line's numbers may be split by tabs too; an item counted without it, a Summon page short of its lines:
    // refused rather than shown empty.
    const auto tabbed = red3Lines("items 140\t98\t58\t54\n");
    CHECK(tabbed && tabbed->items.size == 0x98 && tabbed->items.quantity == 0x54);
    CHECK(!red3Lines("root R\nshow Crowns player.inv#Crowns\n") &&
          error.find("needs the items line") != std::string::npos);
    for (const char* lines : {"summoner spawn('{alias}')\n", "summon Beasts wolf wolf\n", "summoner spawn('{alias}')\nsummon Beasts wolf wolf\n"})
        CHECK(!red3Lines(lines) &&
              error.find("summoner, summon and texts") != std::string::npos);
    // A creature line without its alias, or an alias a command could not quote: refused.
    for (const char* line : {"summon Beasts wolf\n", "summon Beasts wolf it's\n", "summon Beasts wolf wolf a\n", "summon Beasts wolf size=2 wolf\n"})
        CHECK(!red3Lines(line) &&
              error.find("summon <group>") != std::string::npos);
    // A creature's picture, an option before its alias.
    const auto summoned = red3Lines("texts t\nsummoner spawn('{alias}')\n"
                                                  "summon Beasts wolf picture=textures\\bestiary_toad.png wolf_lvl1\n");
    CHECK(summoned && summoned->creatures.size() == 1 && summoned->creatures[0].alias == "wolf_lvl1" &&
          summoned->creatures[0].picture == "textures\\bestiary_toad.png");
    CHECK(!red3Lines("texts t\nsummoner spawn('{alias}')\ncreature Beasts wolf wolf_lvl1\n")); // the older kind: gone
    CHECK(manifest->amounts.size() == 1 && manifest->amounts[0].label == "Experience to add" && manifest->amounts[0].amount == "1000" &&
          manifest->amounts[0].command == "addexp({count})");
    CHECK(manifest->toggles.size() == 1 && manifest->toggles[0].label == "Invincible" && manifest->toggles[0].command == "god()");
    CHECK(manifest->worldCalls.size() == 1 && manifest->worldCalls[0].command == "changeweather('WT_Fog')");
    CHECK(manifest->worldToggles.size() == 1 && manifest->worldToggles[0].label == "Fast travel");
    CHECK(xm::syntax::fill(manifest->worldToggles[0].command, {{"on", "true"}}) == "AllowFT(true)");
    CHECK(xm::syntax::fill("addmoney({count}) {count}", {{"count", "5"}}) == "addmoney(5) 5");
    // A switch's command for on and for off; one given {on}; a game's own on/off command, run as it is either way.
    CHECK(xm::red3::toggleCommand("addfact('x') / removefact('x')", true) == "addfact('x')");
    CHECK(xm::red3::toggleCommand("addfact('x') / removefact('x')", false) == "removefact('x')");
    CHECK(xm::red3::toggleCommand("AllowFT({on})", false) == "AllowFT(false)" && xm::red3::toggleCommand("god()", false) == "god()");
    CHECK(xm::red3::setsState("a() / b()") && xm::red3::setsState("AllowFT({on})") && !xm::red3::setsState("god()"));
    CHECK(xm::red3::toggleCommand("SetTimeScale({on} / 2)", true) == "SetTimeScale(true / 2)"); // a division, not on / off
    CHECK(xm::red3::toggleCommand("SetTimeScale(1 / 2) / SetTimeScale(1)", true) == "SetTimeScale(1 / 2)"); // split at the last
    CHECK((xm::red3::commands("removefact('x'); addfact('x')") == std::vector<std::string>{"removefact('x')", "addfact('x')"}));
    CHECK((xm::red3::commands("god()") == std::vector<std::string>{"god()"}) && xm::red3::commands("").empty());
    // A continuation line: a command of its own, its indentation and the ";" before it taken off.
    CHECK((xm::red3::commands("addfact('a');\n    addfact('b'); god()") == std::vector<std::string>{"addfact('a')", "addfact('b')", "god()"}));
    // An on / off switch line with one part left out: refused.
    for (const char* line : {"switch X addfact('x') /\n", "switch X / removefact('x')\n", "switch world X a() / \n"})
        CHECK(!red3Lines(line) &&
              error.find("both parts needed") != std::string::npos);

    // Another engine, an unknown line, a label without its command, an amount without its default: refused, said why.
    CHECK(!xm::red3::parseManifest("game G\nexe G.exe\nengine cryengine\n", error) && error.find("redengine3") != std::string::npos);
    CHECK(!red3Lines("holdflag x y 0\n") && error.find("unknown line holdflag") != std::string::npos);
    CHECK(!red3Lines("button Lonely\n") && error.find("line 4") != std::string::npos);
    CHECK(!red3Lines("amount \"XP\" addexp()\n") &&
          error.find("amount") != std::string::npos);
    // A row on a page it has no place on, an option or flag the line does not know: refused, said.
    CHECK(!red3Lines("button pausewand X a()\n") &&
          error.find("Pausewand page") != std::string::npos);
    CHECK(!red3Lines("switch X size=2 a()\n") &&
          error.find("unknown option size") != std::string::npos);
    CHECK(!red3Lines("button X +loud a()\n") &&
          error.find("unknown flag +loud") != std::string::npos);
    // The Add items page's lines, all four together; groups and hidden tags.
    const auto items = red3Lines("itembundle ../a.bundle\nitembundle ../b.bundle\nitemfiles gameplay\\items\n"
                            "texts ../{language}.w3strings\ntextlanguage ja jp\ngroup kitchen_recipe Recipes and diagrams\nexclude Quest\n"
                            "give additem('{key}',{count})\n");
    CHECK(items && items->catalog() && items->itemBundles.size() == 2 &&
          items->itemFiles == std::vector<std::string>{"gameplay\\items"});
    CHECK(items && items->textLanguages.at("ja") == "jp" && items->groups.at("kitchen_recipe") == "Recipes and diagrams");
    CHECK(items && items->hiddenTags == std::vector<std::string>{"Quest"});
    CHECK(!red3Lines("root R\nhide Quest\n")); // the older kind: gone, "exclude" as in the Unreal kit
    CHECK(!red3Lines("itembundle ../a.bundle\n") &&
          error.find("together") != std::string::npos);

    // A support for a newer menu: refused, saying which menu it needs.
    CHECK(!red3Lines("requires 99.0.0\n") &&
          error.find("needs Pausewand 99.0.0") != std::string::npos);
}

// REDengine 3's files: key names hashed as the texts file indexes them, a texts file read, item definitions parsed.
static void red3Files()
{
    // The game's key names hash as its texts file indexes them, in any case; an item definition read from its XML.
    CHECK(xm::red3::keyHash("item_name_light_armor_01") == 4267659026u && xm::red3::keyHash("Item_Name_Light_Armor_01") == 4267659026u);
    const auto definitions = xm::red3::itemDefinitions(
        "<items>\n<item\n\tname=\"Light armor 01\"\n\tcategory=\"armor\"\n\tlocalisation_key_name=\"item_name_light_armor_01\"\n"
        "\ticon_path=\"icons/a.png\"\n>\n<tags>\tAutogen, Armor,LightArmor\n</tags>\n<base_abilities><a>x</a></base_abilities>\n</item>\n"
        "<item name=\"Second\" category=\"potion\"></item>\n</items>");
    CHECK(definitions.size() == 2 && definitions[0].name == "Light armor 01" && definitions[0].category == "armor");
    CHECK(definitions.size() == 2 && definitions[0].titleKey == "item_name_light_armor_01" && definitions[0].icon == "icons/a.png");
    CHECK(definitions.size() == 2 && (definitions[0].tags == std::vector<std::string>{"Autogen", "Armor", "LightArmor"}));
    CHECK(definitions.size() == 2 && definitions[1].name == "Second" && definitions[1].tags.empty());
    CHECK(definitions.size() == 2 && definitions[0].abilities == std::vector<std::string>{"x"} && definitions[0].price.empty());
    // An item's price and base abilities (not its variants'), and each ability's weight: its <weight> only, not a longer
    // name, nor one in a comment.
    const auto priced = xm::red3::itemDefinitions(
        "<item name=\"Sword\" price=\"88\">\n<base_abilities>\t<a>Default _Stats</a>\n\t\t<a>Sword _Stats</a>\n</base_abilities>\n"
        "<variants><variant><base_abilities><a>Other</a></base_abilities></variant></variants></item>");
    CHECK(priced.size() == 1 && priced[0].price == "88" &&
          (priced[0].abilities == std::vector<std::string>{"Default _Stats", "Sword _Stats"}));
    const auto weights = xm::red3::abilityWeights(
        "<abilities>\n<ability name=\"First\"><weight type=\"base\" min=\"4\" /></ability>\n"
        "<ability name=\"Default _Stats\"></ability>\n<ability name=\"Sword _Stats\">\n"
        "\t<weight_bonus type=\"add\" min=\"9\" />\n\t<weight\ttype=\"base\" min=\"2.5\" />\n</ability>\n"
        "<!-- <ability name=\"Old\"><weight min=\"1\" /></ability> -->\n<ability name=\"Empty\" />\n</abilities>");
    CHECK(weights.size() == 2 && weights.count("Sword _Stats") && weights.at("Sword _Stats") == "2.5" &&
          weights.count("First") && weights.at("First") == "4"); // the first one, right after <abilities>, too
    // A texts file of the later languages (not masked), its strings block counted on four bytes, as the game's own are
    // (a count limited to three bytes read the strings from the wrong place).
    {
        const auto file = std::filesystem::temp_directory_path() / "pausewand_test.w3strings";
        std::string bytes = "RTSW";
        const auto put32 = [&](std::uint32_t v) { bytes.append(reinterpret_cast<const char*>(&v), 4); };
        put32(164);
        bytes += std::string("\0\0", 2); // key1
        bytes += '\x01';                  // one string: id 7, at 0, 2 bytes long
        put32(7), put32(0), put32(2);
        bytes += '\x01';                  // one key: its name's hash, id 7
        put32(xm::red3::keyHash("k")), put32(7);
        bytes += std::string("\x42\x80\x80\x00", 4); // 2 units, packed on four bytes
        bytes += "Hi";
        bytes += std::string("\0\0", 2); // key2
        std::ofstream(file, std::ios::binary) << bytes;
        const auto texts = xm::red3::readTexts(file);
        CHECK(texts.size() == 1 && texts.count(xm::red3::keyHash("k")) && texts.at(xm::red3::keyHash("k")) == "Hi");
        // 4,096 strings: a count of two bytes, the second between 64 and 127.
        bytes = "RTSW";
        put32(164);
        bytes += std::string("\0\0\x40\x40", 4);
        for (std::uint32_t id = 0; id < 4096; ++id)
            put32(id), put32(0), put32(2);
        bytes += '\x01';
        put32(xm::red3::keyHash("k")), put32(7);
        bytes += std::string("\x02Hi\0\0", 5);
        std::ofstream(file, std::ios::binary) << bytes;
        CHECK(xm::red3::readTexts(file) == texts);
        std::filesystem::remove(file);
    }

    // A definition left in a comment, a self-closing item, a variant's own tags: none of them read as an item's.
    const auto tricky = xm::red3::itemDefinitions(
        "<!-- <item name=\"Old\" category=\"armor\"></item> -->\n<item name_name=\"loot\" />\n"
        "<item name=\"Real\" category=\"armor\">\n<variants><variant><tags>Quest</tags></variant></variants>\n</item>\n"
        "<item name=\"After\" category=\"potion\"><tags>Potion</tags></item>");
    CHECK(tricky.size() == 2 && tricky[0].name == "Real" && tricky[0].tags.empty());
    CHECK(tricky.size() == 2 && tricky[1].name == "After" && tricky[1].tags == std::vector<std::string>{"Potion"});
}

// A CryEngine manifest: Lua lines, a line continued by an indented one, quoted labels, the inventory's four lines.
static void cryManifest()
{
    std::string error;
    // A manifest of these lines after a CryEngine header.
    const auto cryLines = [&](const std::string& lines) {
        return cry::parseManifest("exe G.exe\nengine cryengine\n" + lines, error);
    };
    const auto manifest = cry::parseManifest("game Some Game\nexe Game.exe\nengine cryengine\nscript Engine.dll\n"
                                             "define helpers = {}\n\tfunction helpers.one() return 1 end\n"
                                             "hold Health player.health = 100\nhold \"Never hungry\" player.hunger = 100\n"
                                             "describe \"Never hungry\" Keeps the character fed.\n"
                                             "gold give_money({count})\ncarried return list()\ncatalog return all()\n"
                                             "give add('{key}', {count})\nremove take('{key}', {count})\n",
                                             error);
    CHECK(manifest);
    if (!manifest)
        return;
    CHECK(manifest->script == "Engine.dll" && manifest->define == "helpers = {}\n\tfunction helpers.one() return 1 end");
    CHECK(manifest->holds.size() == 2 && manifest->holds[0].label == "Health" && !manifest->holds[0].whole);
    CHECK(manifest->holds[1].label == "Never hungry" && manifest->holds[1].whole && manifest->holds[1].lua == "player.hunger = 100");
    CHECK(manifest->descriptions.at("Never hungry") == "Keeps the character fed.");
    CHECK(manifest->inventory());
    // A free camera: its two parts, and the camera line it starts from.
    const auto freeCamera = cryLines("camera return view()\nfreecamera place({x}, {y}, {z}, {dx}, {dy}, {dz}) / back()\n");
    CHECK((freeCamera && freeCamera->freeCamera == "place({x}, {y}, {z}, {dx}, {dy}, {dz}) / back()"));
    CHECK(!cryLines("freecamera place() / back()\n"));          // no camera line to start from
    CHECK(!cryLines("camera return view()\nfreecamera place()\n")); // no way back
    CHECK(!cryLines("camera local v = view()\nfreecamera place() / back()\n\treturn v\n")); // its return taken by the next line
    const auto withKeys = cryLines("camera return view()\nfreecamera keys=Data/G.pak:Libs/k.xml saved=g/attributes.xml place() / back()\n");
    CHECK((withKeys && withKeys->freeCameraKeys == "Data/G.pak:Libs/k.xml" && withKeys->freeCameraSaved == "g/attributes.xml" &&
           withKeys->freeCamera == "place() / back()"));
    CHECK(!cryLines("camera return view()\nfreecamera keys=Data/G.pak:k.xml place() / back()\n")); // keys without saved
    // A button picked into an action choice; another pick refused.
    // The overlay's marks of the map's places not discovered yet: map pin lines named by their labels.
    const std::string markedMap = "camera return view()\nposition return where()\nteleport go({x}, {y}, {z})\n"
                                "worldmap City level=city tiles=a.pak:t_{n}.dds grid=1x1 tile=512 affine=1,0,0,0,1,0\n"
                                "map pins types=t.pak:p.xml names=ui_\n";
    const std::string markedStates = "map states Game.dll+10 list=8,10 item=8 place=8,8 state=8\n";
    const std::string markedKinds = "map pin \"Old site\" types=site icon=stone\nmap pin Grave types=grave icon=spirit\n";
    const auto sites = cryLines(markedMap + markedStates + markedKinds + "mark Places icon=flame pins Old site,Grave\nmark Foes icon=swords return foes()\n");
    CHECK(sites && sites->marks[0].pins == (std::vector<std::string>{"Old site", "Grave"}) && sites->marks[0].lua.empty() &&
          sites->marks[1].pins.empty() && sites->marks[1].lua == "return foes()");
    CHECK(!cryLines(markedMap + markedStates + markedKinds + "mark Places icon=flame pins Old site,Shop\n")); // no such map pin line
    CHECK(!cryLines(markedMap + markedKinds + "mark Places icon=flame pins Grave\n"));                    // no map states
    const auto picked = cryLines("button world Night pick=time set_hour(23)\n");
    CHECK((picked && picked->worldCalls.size() == 1 && picked->worldCalls[0].pick == "time" && picked->worldCalls[0].lua == "set_hour(23)"));
    CHECK(!cryLines("button world Night pick=mood set_hour(23)\n"));
    // Fly: its two parts, and the lines it moves the character through.
    const auto flying = cryLines("camera return view()\nposition return where()\nteleport go({x}, {y}, {z})\nfly up() / down()\n");
    CHECK((flying && flying->fly == "up() / down()"));
    CHECK(!cryLines("camera return view()\nfly up() / down()\n")); // no position or teleport line
    // The bindings: the defaults' keyboard controls, the player's replacing a whole superaction; names to key places.
    const auto bound = cry::keybinds("<superaction name=\"up\"><action name=\"moveforward\" /><control input=\"w\" controller=\"keyboard\" />"
                                     "<control input=\"pad_up\" controller=\"pad\" /></superaction>"
                                     "<superaction name=\"sprint\"><control input=\"lshift\" controller=\"keyboard\" /></superaction>",
                                     "<keybinds><superaction name=\"up\" controller=\"keyboard\"><control input=\"e\" slot=\"0\"/>"
                                     "<control input=\"up\" slot=\"1\"/></superaction></keybinds>");
    CHECK((bound.at("up") == std::vector<std::string>{"e", "up"} && bound.at("sprint") == std::vector<std::string>{"lshift"}));
    CHECK(cry::profileKeybinds("<attr name=\"keybinds_settings\" value=\"&lt;keybinds&gt;&#10;&lt;control input=&quot;e&quot;/&gt;\" />") ==
          "<keybinds>\n<control input=\"e\"/>");
    CHECK(cry::profileKeybinds("<attr name=\"fov\" value=\"60\" />").empty()); // no bindings changed
    CHECK(cry::keyScanCode("w") == 0x11 && cry::keyScanCode("a") == 0x1E && cry::keyScanCode("z") == 0x2C); // QWERTY places
    CHECK(cry::keyScanCode("space") == 0x39 && cry::keyScanCode("lshift") == 0x2A && cry::keyScanCode("0") == 0x0B);
    CHECK(cry::keyScanCode("up") == 0 && cry::keyScanCode("mouse1") == 0); // the arrows turn; no mouse buttons
    CHECK(xm::syntax::fill(manifest->give, {{"key", "abc"}, {"count", "5"}}) == "add('abc', 5)");

    // Half an inventory, an unknown key, a continuation with nothing before it, another engine: refused, said why.
    CHECK(!cryLines("carried return list()\n") && error.find("inventory") != std::string::npos);
    CHECK(!cryLines("position return where()\n") && error.find("teleport") != std::string::npos);
    const auto mapped = cryLines("worldmap Map level=eastland tiles=../../Data/G.pak:Maps/global_{n}.dds grid=7x5 tile=512 "
                                 "affine=0.5,-0.5,100,-0.5,-0.5,2000 places=../../Data/Levels/k/level.pak:objects.xml "
                                 "labels=../../Data/Tables.pak:labels.xml texts=../../Localization/{language}_xml.pak:quest.xml\n");
    CHECK(mapped && mapped->worldMaps.size() == 1);
    if (mapped && mapped->worldMaps.size() == 1) {
        const auto& map = mapped->worldMaps[0];
        CHECK(map.label == "Map" && map.level == "eastland" && map.pak == "../../Data/G.pak" && map.tiles == "Maps/global_{n}.dds" &&
              map.columns == 7 && map.rows == 5 && map.tile == 512 && map.first == 0 && map.affine[1] == -0.5 && map.affine[5] == 2000 &&
              map.placesFile == "objects.xml" && map.labelsPak == "../../Data/Tables.pak" && map.textsPak == "../../Localization/{language}_xml.pak");
    }
    // first=: the tile numbers start there (a region whose tile 0 is an inset); a number, not below 0.
    // map pins and map pin: the table naming the types, the kinds shown, after the worldmap lines.
    const std::string cryMap = "worldmap T level=t tiles=a.pak:t_{n}.dds grid=3x3 tile=512 affine=1,2,3,4,5,6\n";
    const std::string cryPins = "map pins types=T.pak:rpg/poi.xml names=ui_\n";
    const auto typed = cryLines(cryMap + cryPins + "map pin \"Enemy camp\" types=camp_stranger,den icon=flame\n");
    CHECK(typed && typed->mapPins && typed->mapPins->typesPak == "T.pak" && typed->mapPins->typesFile == "rpg/poi.xml" &&
          typed->mapPins->names == "ui_" && typed->mapPins->kinds.size() == 1 && typed->mapPins->kinds[0].label == "Enemy camp" &&
          (typed->mapPins->kinds[0].types == std::vector<std::string>{"camp_stranger", "den"}));
    const std::string cryStates = "map states G.dll+53322A0 list=B8,28 item=20 place=40,8 state=9C\n";
    const auto known = cryLines(cryMap + cryPins + cryStates);
    CHECK(known && known->mapPins && known->mapPins->states && known->mapPins->states->module == "G.dll" && known->mapPins->states->offset == 0x53322A0 &&
          known->mapPins->states->manager == 0xB8 && known->mapPins->states->list == 0x28 && known->mapPins->states->shape == 0x40 &&
          known->mapPins->states->state == 0x9C);
    CHECK(!cryLines(cryMap + cryStates) && error.find("after the map pins") != std::string::npos);
    CHECK(!cryLines(cryMap + cryPins + "map states G.dll+5 list=B8 item=20 place=40,8 state=9C\n") && error.find("map states") != std::string::npos);
    const auto things = cryLines(cryMap + "map things \"Locked chests\" icon=chest +done return chests(\"Stash\")\n");
    CHECK(things && things->mapThings.size() == 1 && things->mapThings[0].label == "Locked chests" && things->mapThings[0].ends &&
          things->mapThings[0].lua == "return chests(\"Stash\")");
    CHECK(!cryLines("map things A icon=chest return 1\n") && error.find("after the worldmap") != std::string::npos);
    CHECK(!cryLines(cryMap + "map things A icon=castle return 1\n") && error.find("map things") != std::string::npos);
    CHECK(!cryLines(cryPins) && error.find("map pins") != std::string::npos);                 // no worldmap before
    CHECK(!cryLines(cryMap + "map pins types=T.pak names=u\n") && error.find("map pins") != std::string::npos);
    CHECK(!cryLines(cryMap + cryPins + "map pin A types=b icon=flame +done\n") && error.find("+done") != std::string::npos);
    CHECK(!cryLines(cryMap + "map pin A types=b icon=flame\n") && error.find("after the map pins") != std::string::npos);
    const auto firstAt = cryLines("worldmap T level=t tiles=a.pak:t_{n}.dds grid=3x3 first=1 tile=512 affine=1,2,3,4,5,6\n");
    CHECK(firstAt && firstAt->worldMaps.size() == 1 && firstAt->worldMaps[0].first == 1);
    CHECK(!cryLines("worldmap T level=t tiles=a.pak:t_{n}.dds grid=3x3 first=-1 tile=512 affine=1,2,3,4,5,6\n"));
    CHECK(!cryLines("worldmap T level=t tiles=a.pak:t_{n}.dds grid=3x3 first=one tile=512 affine=1,2,3,4,5,6\n"));
    CHECK(!cryLines("worldmap Map level=k tiles=a.pak:t.dds grid=7x5 tile=512 affine=1,2,3,4,5,6\n") && error.find("worldmap") != std::string::npos);
    CHECK(!cryLines("worldmap Map level=k tiles=a.pak:t_{n}.dds grid=7x5 tile=512 affine=1,2,3,4,5\n") && error.find("worldmap") != std::string::npos);
    CHECK(!cryLines("worldmap Map level=k tiles=a.pak:t_{n}.dds grid=7x5 tile=512 affine=1,2,3,4,5,6 color=red\n") &&
          error.find("worldmap") != std::string::npos);
    CHECK(!cryLines("worldmap Map level=k tiles=a.pak:t_{n}.dds grid=7x5 tile=2048 affine=1,2,3,4,5,6\n") && error.find("tile=") != std::string::npos);
    CHECK(!cryLines("worldmap A level=k tiles=a.pak:t_{n}.dds grid=7x5 tile=512 affine=1,2,3,4,5,6\n"
                    "worldmap B level=m tiles=a.pak:u_{n}.dds grid=7x5 tile=256 affine=1,2,3,4,5,6\n") &&
          error.find("tile=") != std::string::npos);
    const auto world = cryLines("speed set({speed})\nposition return where()\nteleport go({x}, {y}, {z})\n");
    CHECK(world && world->speed == "set({speed})" && world->teleport == "go({x}, {y}, {z})");
    CHECK(!cryLines("fov return view()\n") && error.find("setfov") != std::string::npos);
    // Mark lines: label, icon=, Lua; they need the camera line. A view as the camera line gives it.
    const auto marks = cryLines("camera return view()\nmark Chests icon=chest return chests({range})\n"
                                          "mark \"Rare items\" icon=gem return rare()\n");
    CHECK(marks && marks->marks.size() == 2 && marks->marks[0].label == "Chests" && marks->marks[0].icon == "chest" &&
          marks->marks[0].lua == "return chests({range})" && marks->marks[1].whole && marks->marks[1].icon == "gem");
    CHECK(!cryLines("mark Chests icon=chest return chests()\n") && error.find("camera") != std::string::npos);
    const auto fields = xm::cry::markFields("1 2 3\tWolf\th\t0x12\t0.8 0.35");
    CHECK(fields[0] == "1 2 3" && fields[1] == "Wolf" && fields[2] == "h" && fields[3] == "0x12" && fields[4] == "0.8 0.35");
    CHECK(xm::cry::markFields("1 2 3\t\th")[2] == "h" && xm::cry::markFields("1 2 3\t\th")[4].empty());
    CHECK(xm::cry::lastHex("userdata: 00000001A2B3C4D0") == 0x1A2B3C4D0 && xm::cry::lastHex("nil") == 0 && xm::cry::lastHex("") == 0);
    // An entity's place in its world matrix, whichever members come before; none once it is elsewhere.
    std::vector<float> members(20, 1.0f);
    members[7] = 1000.5f, members[11] = 2000, members[15] = 30;
    CHECK(xm::cry::placeAmong(members, {1000, 2000.4, 30}) == 7 && !xm::cry::placeAmong(members, {1000, 2002, 30}));
    CHECK(!xm::cry::placeAmong(std::span(members).first(15), {1000, 2000, 30}) && !xm::cry::placeAmong({}, {0, 0, 0}));
    // Auto loot: what a line lists, then what it takes; it needs the catalog.
    const std::string bag = "carried return bag()\ncatalog return all()\ngive add()\nremove drop()\n";
    const std::string lies = "loot=ground +owned +quest types=Weapons,Odd_things grades=Poor,Fine combat=fights() full=heavy() load=held() limit=most() return lies({range}) / return take({items})\n";
    const auto loots = cryLines((bag + "hold \"Auto loot\" near=4 " + lies).c_str());
    CHECK(loots && loots->holds[0].loot && loots->holds[0].lua == "return lies({range})");
    if (loots && loots->holds[0].loot) {
        const auto& loot = *loots->holds[0].loot;
        const std::vector<std::string> types{"Weapons", "Odd things"};
        CHECK(loot.within == 4 && loot.source == 0 && loot.owned && loot.quest && loot.types == types &&
              loot.grades.size() == 2 && loot.combat == "fights()" && loot.full == "heavy()" && loot.load == "held()" && loot.limit == "most()" && loot.take == "return take({items})");
    }
    CHECK(!cryLines(("hold \"Auto loot\" near=4 " + lies).c_str()) && error.contains("catalog"));
    for (const char* wrong : {"near=4 loot=roof return a({range}) / b({items})", "loot=ground return a({range}) / b({items})", "near=0 loot=ground return a({range}) / b({items})",
                              "near=4 loot=ground return a({range})", "near=4 loot=ground return a() / b({items})", "near=4 loot=ground return a({range}) / b()",
                              "near=4 loot=ground types=a,,b return a({range}) / b({items})", "near=4 loot=ground full=f() load=l() return a({range}) / b({items})", "near=4 heal()", "+quest heal()"})
        CHECK(!cryLines((bag + "hold \"Auto loot\" " + wrong + "\n").c_str()));
    const auto lying = xm::cry::lootRows("7\tsword\tsq\t3\t4\t2\n8\tcoin\n\tnothing\n9\"\tsword\n");
    CHECK(lying.size() == 2 && lying[0].id == "7" && lying[0].key == "sword" && lying[0].theft && lying[0].quest && lying[0].quality == 3 && lying[0].carried == 4 &&
          lying[0].count == 2 && lying[1].count == 1 && lying[1].key == "coin" && !lying[1].theft && !lying[1].quest && !lying[1].quality);
    const auto playing = cryLines("ready return ok()\nplaying return not paused()\n");
    CHECK(playing && playing->ready == "return ok()" && playing->playing == "return not paused()");
    const auto switches = cryLines("switch world \"Hide the interface\" hud({on})\n");
    CHECK(switches && switches->switches.size() == 1 && switches->switches[0].label == "Hide the interface" &&
          switches->switches[0].lua == "hud({on})");
    const auto worldCalls = cryLines("button world Night night()\nbutton Heal heal()\n");
    CHECK(worldCalls && worldCalls->worldCalls.size() == 1 && worldCalls->worldCalls[0].label == "Night" &&
          worldCalls->worldCalls[0].lua == "night()" && worldCalls->calls.size() == 1);
    const auto mixed = cryLines("switch world Hud hud({on})\nswitch Ghost ghost({on})\n");
    CHECK(mixed && mixed->switches.size() == 2 && !mixed->switches[0].onPlayerPage && mixed->switches[1].onPlayerPage &&
          mixed->switches[1].label == "Ghost");
    const auto levels = cryLines("levels 30 Skills and stats\nlevel Sword sword({level})\n");
    CHECK(levels && levels->levelMost == 30 && levels->levelPage == "Skills and stats" && levels->levels.size() == 1 &&
          levels->levels[0].label == "Sword");
    CHECK(!cryLines("level Sword sword({level})\n")); // no levels line
    const auto commands = cryLines("button world \"Unlock fast travel\" +console wh_test_showPlaces fasttravel\n");
    CHECK(commands && commands->commands.size() == 1 && commands->commands[0].label == "Unlock fast travel" &&
          commands->commands[0].lua == "wh_test_showPlaces fasttravel");
    // A button +place: on the World page, in Lua, with the position and teleport lines.
    const std::string there = "position return here()\nteleport go({x}, {y}, {z})\n";
    const auto placed = cryLines((there + "button world \"To the flag\" +place return flag()\n").c_str());
    CHECK(placed && placed->worldCalls.size() == 1 && placed->worldCalls[0].place && placed->worldCalls[0].lua == "return flag()");
    CHECK(!cryLines("button world Flag +place return flag()\n"));
    for (const char* line : {"button Flag +place return flag()\n", "button world Flag +place +console flag\n"})
        CHECK(!cryLines((there + line).c_str()));
    CHECK(!cryLines("levels 0 Skills\n"));
    const auto plain = cry::parseLevel("14"), named = cry::parseLevel("14\tÉpée");
    CHECK(plain && plain->first == 14 && plain->second.empty());
    CHECK(named && named->first == 14 && named->second == "Épée");
    CHECK(!cry::parseLevel("nil") && !cry::parseLevel("") && !cry::parseLevel("error: x"));
    const auto summons = cryLines("summon Beasts \"Grey wolf\" Wolf f9418bb6-2f37-48f9-bae9-5a382aaa3533\n");
    CHECK(summons && summons->summons.size() == 1 && summons->summons[0].group == "Beasts" && summons->summons[0].title == "Grey wolf" &&
          summons->summons[0].entityClass == "Wolf" && summons->summons[0].soul == "f9418bb6-2f37-48f9-bae9-5a382aaa3533");
    CHECK(!cryLines("creature Beasts Wolf Wolf f9418bb6-2f37-48f9-bae9-5a382aaa3533\n")); // the older kind: gone
    const auto pictured = cryLines("summon Beasts Wolf picture=Icons/wolf.dds Wolf f9418bb6-2f37-48f9-bae9-5a382aaa3533\n");
    CHECK(pictured && pictured->summons[0].picture == "Icons/wolf.dds" && summons->summons[0].picture.empty());
    CHECK(!cryLines("summon Beasts Wolf Wolf f9418bb6-2f37-48f9-bae9-5a382aaa3533 more\n"));
    CHECK(!cryLines("summon Beasts Wolf Wolf not-a-guid\n"));
    CHECK(!cryLines("summon Beasts Wolf\n"));
    const auto params = cry::parseManifest(
        "exe G.exe\nengine cryengine\nparamswitch \"Unlimited carry weight\" BaseCarryLimit=9999999 MaxBaseCarryLimit=9999999\n", error);
    CHECK(params && params->paramSwitches.size() == 1 && params->paramSwitches[0].label == "Unlimited carry weight" &&
          params->paramSwitches[0].values.size() == 2 && params->paramSwitches[0].values[1].first == "MaxBaseCarryLimit" &&
          params->paramSwitches[0].values[1].second == 9999999.0f);
    CHECK(!cryLines("paramswitch Carry BaseCarryLimit\n"));
    CHECK(!cryLines("paramswitch Carry =5\n"));
    // A crosshair line: its label, then its Lua; one without Lua refused.
    CHECK(!cryLines("crosshair Aim return true\n") && error.contains("mark lines"));
    const auto aimed = cryLines("camera return 0\nmark Chests icon=chest return {}\ncrosshair \"Bow crosshair\" return __pw.bowInHand()\n");
    CHECK(aimed && aimed->crosshairs.size() == 1 && aimed->crosshairs[0].label == "Bow crosshair" &&
          aimed->crosshairs[0].lua == "return __pw.bowInHand()");
    CHECK(!cryLines("crosshair Aim\n"));
    // A timerhold line: its static pointer, the list's and the effects' offsets, and the Lua giving the owner's id.
    const auto timers = cryLines("timerhold \"Potions never wear off\" WHGame.dll+0x5A1B2C0 list=0x30 item=0x18 owner=0x88,0x30 "
                                 "kind=0x10,0x20=13 elapsed=0xE0 duration=0xD8 whose return tostring(player.soul.__OwnerId)\n");
    CHECK(timers && timers->timerHolds.size() == 1);
    if (timers && timers->timerHolds.size() == 1) {
        const auto& hold = timers->timerHolds[0];
        CHECK(hold.label == "Potions never wear off" && hold.module == "WHGame.dll" && hold.offset == 0x5A1B2C0 && hold.list == 0x30 &&
              hold.item == 0x18 && hold.ownerAt == 0x88 && hold.ownerId == 0x30 && hold.kindAt == 0x10 && hold.kindField == 0x20 &&
              hold.kind == 13 && hold.elapsed == 0xE0 && hold.duration == 0xD8 && hold.whose == "return tostring(player.soul.__OwnerId)");
    }
    CHECK(!cryLines("timerhold Potions WHGame.dll+0x5A1B2C0 list=0x30 item=0x18 owner=0x88,0x30 elapsed=0xE0 duration=0xD8 whose return 1\n"));
    CHECK(!cryLines("timerhold Potions WHGame.dll+0x5A1B2C0 list=0x30 list=0x30 item=0x18 owner=0x88,0x30 kind=0x10,0x20=13 elapsed=0xE0 whose return 1\n"));
    CHECK(!cryLines("timerhold Potions WHGame.dll+0x5A1B2C0 list=0x30 item=0x18 owner=0x88,0x30 kind=0x10,0x20=13 elapsed=0xE0 duration=0xD8\n"));
    // A title line: its Lua, as written.
    const auto titled = cryLines("title return not CryAction.IsGameStarted()\n");
    CHECK(titled && titled->title == "return not CryAction.IsGameStarted()");
    // A holddrawing line: "playing" only, with the playing line.
    CHECK(cryLines("playing return true\nholddrawing playing\n") &&
          cryLines("playing return true\nholddrawing playing\n")->holdDrawing == "playing");
    CHECK(!cryLines("holddrawing playing\n") && error.find("holddrawing playing") != std::string::npos);
    CHECK(!cryLines("playing return true\nholddrawing ready\n"));
    // A choice of factors over parameters, a "/" key divided.
    const auto multiplied = cryLines("choice \"Experience multiplier\" factors=1,2,5 SkillXPTest /RunningXPAwardDistance\n");
    CHECK(multiplied && multiplied->paramMultipliers.size() == 1 &&
          multiplied->paramMultipliers[0].label == "Experience multiplier" &&
          (multiplied->paramMultipliers[0].factors == std::vector<float>{1, 2, 5}) &&
          multiplied->paramMultipliers[0].keys.size() == 2 && !multiplied->paramMultipliers[0].keys[0].second &&
          multiplied->paramMultipliers[0].keys[1].first == "RunningXPAwardDistance" &&
          multiplied->paramMultipliers[0].keys[1].second);
    CHECK(!cryLines("parammultiplier X 1,2 SkillXPTest\n")); // the older form: gone
    const auto byLua = cryLines("choice \"Blows\" factors=1,2 +lua hit({factor})\n");
    CHECK(byLua && byLua->paramMultipliers[0].lua == "hit({factor})" && byLua->paramMultipliers[0].keys.empty());
    CHECK(!cryLines("choice \"Blows\" factors=1,2 +lua hit()\n")); // the factor read nowhere
    const auto toNothing = cryLines("choice \"Gear wear\" factors=1,0.5,0 DamageToWearStatus\n"); // ×0: never wears
    CHECK(toNothing && (toNothing->paramMultipliers[0].factors == std::vector<float>{1, 0.5f, 0}));
    for (const char* line : {"choice X factors=2,3 Key\n", "choice X factors=1,2\n", "choice X factors=1,2 /\n",
                             "choice X\n", "choice X factors=1,0 /Distance\n", "choice X factors=1,-1 Key\n"})
        CHECK(!cryLines(line) && error.find("choice [pausewand] <label>") != std::string::npos);
    CHECK(!cryLines("switch\n"));
    // A switch +console: its on and off console commands, split at the last " / ".
    const auto consoleSwitch = cryLines("switch Herbs +console herb_time 0.1 / herb_time 1.4\n");
    CHECK(consoleSwitch && consoleSwitch->switches[0].console && consoleSwitch->switches[0].lua == "herb_time 0.1" &&
          consoleSwitch->switches[0].off == "herb_time 1.4");
    // A switch +object: a number of an object of the engine's library.
    const auto objectSwitch = cryLines("switch Both +object C_Table@module@game A0=0\n");
    CHECK(objectSwitch && objectSwitch->switches.size() == 1 && objectSwitch->switches[0].object &&
          objectSwitch->switches[0].object->name == "C_Table@module@game" && objectSwitch->switches[0].object->offset == 0xA0 &&
          objectSwitch->switches[0].object->value == 0);
    for (const char* line : {"switch Both +object C_Table A0\n", "switch Both +object C_Table A0=0 x\n", "switch Both +object C_Table -8=0\n",
                             "switch Both +object C_Table A0=-1\n", "switch Both +object C_Table =0\n", "switch Both +object +console C_Table A0=0 / b\n"})
        CHECK(!cryLines(line) && error.find("+object <class> <hex>=<n>") != std::string::npos);
    // A switch +flag: a flag the game's Lua asks about, set by another function of the same class.
    const auto flagSwitch = cryLines("switch Calm +flag C_Flags@module@game 38/10 player:HasFlag(\"no target\")\n");
    CHECK(flagSwitch && flagSwitch->switches[0].flag && flagSwitch->switches[0].flag->name == "C_Flags@module@game" &&
          flagSwitch->switches[0].flag->ask == 0x38 && flagSwitch->switches[0].flag->set == 0x10 &&
          flagSwitch->switches[0].lua == "player:HasFlag(\"no target\")");
    for (const char* line : {"switch Calm +flag C_Flags 38/10\n", "switch Calm +flag C_Flags 38 ask()\n", "switch Calm +flag C_Flags 38/12 ask()\n",
                             "switch Calm +flag C_Flags 38/38 ask()\n", "switch Calm +flag C_Flags /10 ask()\n",
                             "switch Calm +flag C_Flags 38/x ask()\n", "switch Calm +flag C_Flags 3c/10 ask()\n"})
        CHECK(!cryLines(line) && error.find("+flag <class> <ask>/<set> <Lua>") != std::string::npos);
    CHECK(!cryLines("switch Calm +flag +console C_Flags 38/10 a / b\n"));
    for (const char* line : {"switch Herbs +console herb_time 0.1\n", "switch Herbs +console a / \n"})
        CHECK(!cryLines(line) && error.find("+console <on command> / <off command>") != std::string::npos);
    // A console command only as a World page button; a mark without its icon; an option a line does not know: refused.
    CHECK(!cryLines("button Map +console reveal\n") &&
          error.find("World page only") != std::string::npos);
    CHECK(!cryLines("camera return v()\nmark Chests return c()\n") &&
          error.find("icon=") != std::string::npos);
    CHECK(!cryLines("hold Health size=2 player.health = 100\n") &&
          error.find("unknown option size") != std::string::npos);
    const auto hiding = cryLines("overlayhide return paused()\n");
    CHECK(hiding && hiding->overlayHide == "return paused()" && !hiding->overlayHideObject);
    // Its object=: an object of the engine's that hides the overlay too; the Lua stays.
    const auto film = cryLines("overlayhide object=C_Films+50 return paused()\n");
    CHECK(film && film->overlayHide == "return paused()" && film->overlayHideObject && film->overlayHideObject->name == "C_Films" &&
          film->overlayHideObject->offset == 0x50);
    for (const char* line : {"overlayhide object=C_Films return p()\n", "overlayhide object=+50 return p()\n", "overlayhide object=C_Films+zz return p()\n",
                             "overlayhide object=C_Films+50\n"})
        CHECK(!cryLines(line) && error.find("object=<class>+<hex>") != std::string::npos);
    // A hold moving the view out of the character's eyes: its two functions are base lines of the code's.
    const std::string viewBases = "base Built +code 48 8B C4 55 53\nbase Head +code 48 89 5C 24 10\n", gamesBase = "base Games 48 8B 05 ?? ?? ?? ??\n";
    const auto viewOf = [&](const std::string& lines) { // the one hold's view
        const auto manifest = cryLines(viewBases + lines);
        return manifest && manifest->holds.size() == 1 ? manifest->holds[0].view : std::nullopt;
    };
    const auto outside = cryLines(viewBases + "hold pausewand \"Outside\" view=Built:CEye+1C head=Head:2D0 return behind({x}, {y}, {z})\n");
    CHECK(outside && outside->holds.size() == 1 && outside->holds[0].pausewand && outside->holds[0].lua == "return behind({x}, {y}, {z})");
    const auto bare = viewOf("hold pausewand Outside view=Built:CEye+1C head=Head:2D0 return b()\n");
    CHECK(bare && bare->built == "Built" && bare->camera.name == "CEye" && bare->camera.offset == 0x1C && bare->headShown == "Head" &&
          bare->headHidden == 0x2D0 && !bare->eyes && !bare->aiming);
    const auto games = viewOf(gamesBase + "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 eyes=Games,30,4C aim=7B0 return b()\n");
    CHECK(games && games->eyes && games->eyes->base == "Games" && (games->eyes->hops == std::vector<std::uint32_t>{0x30, 0x4C}) && games->aiming == 0x7B0u);
    const auto aims = viewOf("hold pausewand Outside view=Built:CEye+1C head=Head:2D0 aim=7B0 return b()\n");
    CHECK(aims && !aims->eyes && aims->aiming == 0x7B0u);
    for (const char* line : {"hold Outside view=Built:CEye+1C head=Head:2D0 return b()\n", "hold pausewand Outside view=Built:CEye+1C return b()\n", "hold pausewand Outside view=Built:CEye+1C aim=7B0 return b()\n",
                             "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 aim=zz return b()\n", "hold pausewand Outside view=Built:CEye head=Head:2D0 return b()\n",
                             "hold pausewand Outside view=CEye+1C head=Head:2D0 return b()\n", "hold pausewand Outside view=Built:CEye+1C head=Head:zz return b()\n",
                             "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 +owned return b()\n", "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 near=3 return b()\n",
                             "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 eyes=Games,zz return b()\n",
                             "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 eyes=+4C return b()\n"})
        CHECK(!cryLines(viewBases + line) && error.find("view=<base>:<class>+<hex>") != std::string::npos);
    CHECK(!cryLines("hold pausewand Outside view=Built:CEye+1C head=Head:2D0 return b()\n") && error.find("no base line named Built") != std::string::npos);
    CHECK(!cryLines(viewBases + "hold pausewand Outside view=Built:CEye+1C head=Head:2D0 eyes=Gone,4C return b()\n") && error.find("no base line named Gone") != std::string::npos);
    CHECK(!cryLines(viewBases + "hold pausewand A view=Built:CEye+1C head=Head:2D0 return b()\nhold pausewand B view=Built:CEye+1C head=Head:2D0 return b()\n") &&
          error.find("one hold line with view=") != std::string::npos);
    const auto pageChoice = cryLines("choice pausewand Far factors=1,2 +lua far({factor})\nchoice Near factors=1,2 +lua near({factor})\n");
    CHECK(pageChoice && pageChoice->paramMultipliers.size() == 2 && pageChoice->paramMultipliers[0].pausewand &&
          pageChoice->paramMultipliers[0].label == "Far" && !pageChoice->paramMultipliers[1].pausewand);
    // A hold on the menu's own page.
    const auto held = cryLines("hold pausewand \"No bars\" bars()\nhold Health heal()\n");
    CHECK(held && held->holds.size() == 2 && held->holds[0].pausewand && held->holds[0].label == "No bars" && held->holds[0].lua == "bars()" &&
          !held->holds[1].pausewand);
    const auto view = cry::parseView("1 2 3 0 1 0 0 0 1 0.76");
    CHECK(view && view->place[2] == 3 && view->ahead[1] == 1 && view->up[2] == 1 && view->fov == 0.76);
    CHECK(!cry::parseView("1 2 3 0 1 0 0 0 1") && !cry::parseView("1 2 3 0 1 0 0 0 1 0"));
    // A position as the position line gives it; anything else is no place.
    const auto place = cry::parsePlace("3010.26 785.94 57.41 eastland");
    CHECK(place && place->x == 3010.26 && place->z == 57.41 && place->map == "eastland");
    CHECK(!cry::parsePlace("3010.26 785.94 eastland") && !cry::parsePlace("1 2 3 map extra") && !cry::parsePlace(""));
    CHECK(!cryLines("value Health a b float\n") && error.find("line 3") != std::string::npos);
    CHECK(!cry::parseManifest("\tstray\nexe G.exe\nengine cryengine\n", error) && error.find("line 1") != std::string::npos);
    CHECK(!cry::parseManifest("exe G.exe\nengine unreal5\nvalue Health a b float\n", error) && error.find("not a CryEngine") != std::string::npos);

    // A chunk's result comes back as text, its own lines inside a function.
    CHECK(cry::wrap("return 1") == "local r = (function() return 1\nend)() if r == nil then return '' end return tostring(r)");
}

// A zip with one stored file, read by name in any case; DDS pictures, uncompressed and BC1.
static void cryPakAndPictures()
{
    const std::string name = "Icons/Sword_icon.dds", data = "DDS-ish bytes";
    std::string zip;
    const auto put16 = [&](std::uint16_t v) { zip.append(reinterpret_cast<const char*>(&v), 2); };
    const auto put32 = [&](std::uint32_t v) { zip.append(reinterpret_cast<const char*>(&v), 4); };
    put32(0x04034b50); put16(10); put16(0); put16(0); put16(0); put16(0); put32(0);
    put32(static_cast<std::uint32_t>(data.size())); put32(static_cast<std::uint32_t>(data.size()));
    put16(static_cast<std::uint16_t>(name.size())); put16(0);
    zip += name + data;
    const auto directory = static_cast<std::uint32_t>(zip.size());
    put32(0x02014b50); put16(20); put16(10); put16(0); put16(0); put16(0); put16(0); put32(0);
    put32(static_cast<std::uint32_t>(data.size())); put32(static_cast<std::uint32_t>(data.size()));
    put16(static_cast<std::uint16_t>(name.size())); put16(0); put16(0); put16(0); put16(0); put32(0); put32(0);
    zip += name;
    const auto directorySize = static_cast<std::uint32_t>(zip.size()) - directory;
    const std::string files = zip;
    put32(0x06054b50); put16(0); put16(0); put16(1); put16(1); put32(directorySize); put32(directory); put16(0);
    const auto file = std::filesystem::temp_directory_path() / "pausewand_test.pak";
    std::ofstream(file, std::ios::binary).write(zip.data(), static_cast<std::streamsize>(zip.size()));
    cry::Pak pak;
    std::string error;
    CHECK(pak.open(file, error) && pak.size() == 1);
    CHECK(pak.read("icons/sword_ICON.dds") == data);
    CHECK(!pak.read("icons/axe_icon.dds"));
    CHECK(pak.names("ICONS/").size() == 1 && pak.names("ICONS/")[0] == "icons/sword_icon.dds" && pak.names("maps/").empty());

    // The same as one of more than 65535 files ends: the numbers in a wider record, found by the one before the usual end.
    const auto put64 = [&](std::uint64_t v) { zip.append(reinterpret_cast<const char*>(&v), 8); };
    const auto wide = [&](std::uint32_t signature, std::uint64_t size) {
        zip = files;
        const std::uint64_t place = zip.size();
        put32(signature); put64(44); put16(45); put16(45); put32(0); put32(0); put64(1); put64(1); put64(size); put64(directory);
        put32(0x07064b50); put32(0); put64(place); put32(1);
        put32(0x06054b50); put16(0); put16(0); put16(0xFFFF); put16(0xFFFF); put32(0xFFFFFFFF); put32(0xFFFFFFFF); put16(0);
        std::ofstream(file, std::ios::binary).write(zip.data(), static_cast<std::streamsize>(zip.size()));
        cry::Pak large;
        return large.open(file, error) && large.size() == 1 && large.read(name) == data;
    };
    CHECK(wide(0x06064b50, directorySize));
    CHECK(!wide(0x06064b51, directorySize) && error.contains("zip64"));
    CHECK(!wide(0x06064b50, ~std::uint64_t{0}) && error.contains("past its end"));

    // A file past the first 4 GB, or an encrypted one, is left out.
    const auto without = [&](std::size_t at, char byte, std::size_t many) {
        zip = files;
        zip.replace(directory + at, many, many, byte);
        put32(0x06054b50); put16(0); put16(0); put16(1); put16(1); put32(directorySize); put32(directory); put16(0);
        std::ofstream(file, std::ios::binary).write(zip.data(), static_cast<std::streamsize>(zip.size()));
        cry::Pak left;
        return !left.open(file, error) && error.contains("no file read");
    };
    CHECK(without(42, '\xFF', 4) && without(8, 1, 1));
    std::filesystem::remove(file);

    // A DDS header: 2x1 BGRA, then 4x4 BC1 of a single red (color 0 = red in 5:6:5, all indices 0).
    const auto dds = [](std::uint32_t width, std::uint32_t height, std::uint32_t fourCc, std::uint32_t bits, std::uint32_t red) {
        std::string header(128, '\0');
        std::memcpy(header.data(), "DDS ", 4);
        std::memcpy(header.data() + 12, &height, 4);
        std::memcpy(header.data() + 16, &width, 4);
        std::memcpy(header.data() + 84, &fourCc, 4);
        std::memcpy(header.data() + 88, &bits, 4);
        std::memcpy(header.data() + 92, &red, 4);
        return header;
    };
    int width = 0, height = 0;
    const std::string bgra = dds(2, 1, 0, 32, 0xFF0000) + std::string("\x01\x02\x03\x04\x05\x06\x07\x08", 8);
    const auto pixels = cry::decodeDds(bgra, width, height, error);
    CHECK(width == 2 && height == 1 && pixels.size() == 8 && pixels[0] == 3 && pixels[2] == 1 && pixels[7] == 8);
    const std::string bc1 = dds(4, 4, 0x31545844 /* DXT1 */, 0, 0) + std::string("\x00\xF8\x00\x00\x00\x00\x00\x00", 8);
    const auto red = cry::decodeDds(bc1, width, height, error);
    CHECK(red.size() == 64 && red[0] == 255 && red[1] == 0 && red[2] == 0 && red[63] == 255);
    CHECK(cry::decodeDds("not a picture", width, height, error).empty() && !error.empty());
}

// The bug report: the player's folder out, the last sessions, the errors once each, the ticket's address.
static void bugReport()
{
    using namespace xm::report;
    CHECK(scrubbed(R"(C:\Users\Player\AppData\x and c:/users/player/y)", R"(C:\Users\Player)") == R"(%USERPROFILE%\AppData\x and %USERPROFILE%/y)");
    CHECK(scrubbed("nothing here", R"(C:\Users\Player)") == "nothing here");
    CHECK(scrubbed(R"(C:\Users\Max\a C:\Users\Maxine\b)", R"(C:\Users\Max)") == R"(%USERPROFILE%\a C:\Users\Maxine\b)");
    // A ``` of the log's own does not end the ticket's code block.
    CHECK(ticketBody({"t", "", "g", "", "", "lua error: ```x```\n"}).find("lua error: '''x'''\n```") != std::string::npos);
    CHECK(withoutName(R"(D:\OneDrive - Player\x, player)", "Player") == R"(D:\OneDrive - %USERNAME%\x, %USERNAME%)");
    CHECK(withoutName("an Al here", "Al") == "an Al here"); // too short to tell from a word
    CHECK(withoutAccounts("foe 1234-76561190000000001-Foe_C_2, 76561190000000002") == "foe 1234-<account>-Foe_C_2, <account>");
    CHECK(withoutAccounts("765611900000000011 176561190000000001 7656119") == "765611900000000011 176561190000000001 7656119"); // other numbers
    CHECK(withoutName("maximum, Max", "Max") == "maximum, %USERNAME%");            // inside a word: left alone
    CHECK(withoutName("%USERPROFILE%\\x", "user") == "%USERPROFILE%\\x");          // inside a placeholder: left alone
    CHECK(withoutName("the Game page", "Game") == "the %USERNAME% page");           // a whole word: taken out

    // Cut on a character's start: "é" is two bytes, never split.
    CHECK(cut("aé", 2) == "a" && cut("aé", 3) == "aé" && cut("abc", 2) == "ab" && cut("ab", 5) == "ab");
    // Text before the first session's start is not called a session.
    CHECK(logExcerpt("old line\n2026-12-04 10:00:00.001 [1] Pausewand loaded in A.exe\n", 5) ==
          "Earlier:\nold line\nThis session:\n10:00:00 Pausewand loaded in A.exe\n");

    const std::string log = "d t [1] Pausewand loaded in A.exe\nd t [1] old\n"
                            "d t [2] Pausewand loaded in A.exe\nd t [2] middle\n"
                            "d t [3] Pausewand loaded in A.exe\nd t [3] last\n";
    CHECK(lastSessions(log, 2) == "d t [2] Pausewand loaded in A.exe\nd t [2] middle\nd t [3] Pausewand loaded in A.exe\nd t [3] last\n");
    CHECK(lastSessions(log, 5) == log);
    CHECK(lastSessions("no session line\n", 2) == "no session line\n");
    // Only Pausewand's own first line starts a session, not a message quoting the words.
    const std::string quoting = "d t [1] Pausewand loaded in A.exe\nd t [1] mod: Pausewand loaded before it\n";
    CHECK(lastSessions(quoting, 1) == quoting);

    const std::string errors = "d t [1] Torch not found (A 0x1F00)\nd t [1] all fine\nd t [1] Torch not found (A 0x2E00)\n"
                               "d t [1] speed line: error 12\n";
    const std::string summary = errorSummary(errors, 1000);
    CHECK(summary == "speed line: error 12\n(2x) Torch not found (A 0x2E00)\n");
    CHECK(errorSummary("d t [1] all fine\n", 1000).empty());
    CHECK(errorKinds(errors) == 2 && errorKinds("d t [1] all fine\n") == 0);
    CHECK(errorSummary(errors, 25) == "speed line: error 12\n+ 1 more in the whole report\n");
    // Looked for at the title screen, found once the save is loaded: no error. Found, then lost again: one.
    CHECK(errorKinds("d t [1] m: Invincible not found (A x)\nd t [1] m: Invincible found on A\n") == 0);
    CHECK(errorKinds("d t [1] m: Torch found on A\nd t [1] m: Torch not found (A x)\n") == 1);
    // Two names' codes are two errors; the same one twice, with other numbers, is one.
    CHECK(errorKinds("d t [1] m: no #1a2b3c, error\nd t [1] m: no #4d5e6f, error\n") == 2);
    CHECK(errorKinds("d t [1] m: no #1a2b3c, error 1\nd t [1] m: no #1a2b3c, error 22\n") == 1);
    // One name found later answers only itself, not another missing name of the same shape.
    CHECK(errorKinds("d t [1] m: Item 12 not found\nd t [1] m: Item 15 not found\nd t [1] m: Item 15 found on A\n") == 1);
    // A label holding the word "found".
    CHECK(errorKinds("d t [1] m: Lost and found not found\nd t [1] m: Lost and found found on A\n") == 0);

    CHECK(urlEncoded("a b&é") == "a%20b%26%C3%A9");
    const Ticket ticket{"Game: froze", "It froze.", "Game (game 1.0)", "a.dll\n", "", "This session:\n22:16:55 a\n"};
    const std::string body = ticketBody(ticket);
    CHECK(body.starts_with("### What happened\nIt froze.\n\n### Game\nGame (game 1.0)\n"));
    CHECK(body.find("Modules: a.dll\nErrors in the log: none.\n") != std::string::npos);
    CHECK(ticketBody({"t", "", "g", "a.dll\nb.dll\n", "speed line: error\n", ""}).find("Modules: a.dll, b.dll\nErrors in the log:\n```text\nspeed line: error\n```") != std::string::npos);
    CHECK(body.find("### Log (its end)\n```text\nThis session:\n22:16:55 a\n```\n") != std::string::npos);
    CHECK(body.ends_with("22:16:55 a\n```\n\n") && body.find("<!--") == std::string::npos);
    CHECK(ticketBody({"t", "", "g", "", "", ""}).find("### Log") == std::string::npos);
    CHECK(ticketBody({"t", "", "g", "", "", ""}).find("<!-- Write here what you did") != std::string::npos);
    CHECK(ticketBody({"t", "", "g", "", "", "", "r.txt"}).ends_with("Whole report on the player's PC: `r.txt`, in the game's folder, `Pausewand\\diagnostics`.\n"));

    // The log's end: each session's last lines, with only their time of day.
    const std::string sessions = "2026-12-04 10:00:00.001 [1] Pausewand loaded in A.exe\n2026-12-04 10:00:01.002 [1] one\n"
                                 "2026-12-04 10:00:02.003 [1] two\n2026-12-04 11:00:00.001 [2] Pausewand loaded in A.exe\n"
                                 "2026-12-04 11:00:05.004 [2] three\n";
    CHECK(logExcerpt(sessions, 2) == "The session before:\n...\n10:00:01 one\n10:00:02 two\nThis session:\n11:00:00 Pausewand loaded in A.exe\n11:00:05 three\n");
    CHECK(logExcerpt("plain line\n", 5) == "This session:\nplain line\n");
    // A line said again is one line with its count, at its last time; the latest events stay last.
    const std::string repeated = "2026-12-04 10:00:00.001 [1] frames over 50 ms: 3\n2026-12-04 10:00:01.001 [1] torch not found\n"
                                 "2026-12-04 10:00:05.001 [1] frames over 50 ms: 7\n2026-12-04 10:00:09.001 [1] menu opened\n";
    CHECK(logExcerpt(repeated, 5) == "This session:\n10:00:01 torch not found\n10:00:05 (2x) frames over 50 ms: 7\n10:00:09 menu opened\n");
    CHECK(logExcerpt(repeated, 1) == "This session:\n...\n10:00:09 menu opened\n");
    CHECK(issueUrl(ticket) == std::string(kNewIssue) + "?title=Game%3A%20froze&body=" + urlEncoded(body));
}

// The weighing of a weights line, against what the loot mod it reproduces gives (its notes: x2 on a level 50 row).
void weighing()
{
    const auto near = [](const std::vector<double>& a, const std::vector<double>& b) {
        return a.size() == b.size() && std::ranges::equal(a, b, [](double x, double y) { return std::abs(x - y) < 0.002; });
    };
    const std::vector<double> row{0.19, 0.34, 0.30, 0.15, 0.02};
    CHECK(near(xm::reweigh(row, 1.0, {}), row));
    CHECK(near(xm::reweigh(row, 2.0, {}), {0.053, 0.189, 0.334, 0.334, 0.089}));
    // A level 10 row: Master, Epic and Unique locked at 0 get their chances, the others share what is left.
    CHECK(near(xm::reweigh({0.8, 0.2, 0, 0, 0}, 1.0, {0, 0, 0.13, 0.07, 0.04}), {0.608, 0.152, 0.13, 0.07, 0.04}));
    // Seeds together at most 95 % of the row.
    const auto capped = xm::reweigh({1, 0, 0}, 1.0, {0, 1, 1});
    CHECK(std::abs(capped[0] - 0.05) < 1e-9 && std::abs(capped[1] + capped[2] - 0.95) < 1e-9);
    CHECK(near(xm::reweigh({0, 0}, 2.0, {}), {0, 0})); // a row of nothing stays so
}

// The field of view held over a camera that blends toward what it is given (REDengine 4's SetFOV, 2026-12-07): the
// blend's steps are not the game's own view changing; a load's camera, or the game's own change, is.
void fieldOfViewBlend()
{
    namespace fov = xm::modules::fov;
    double view = 60, target = 60; // the camera's view now, and where it blends to
    const auto read = [&](std::string&) -> std::optional<double> { return view; };
    const auto write = [&](double degrees, std::string&) { target = degrees; return true; };
    const auto blend = [&] { view += std::clamp(target - view, -1.0, 1.0); };
    // The module's passes: each holds the choice, then the camera blends one step.
    const auto passes = [&](fov::Holder& holder, int choice, int count) {
        for (int pass = 0; pass < count; ++pass) {
            CHECK(holder.hold(choice, read, write).empty());
            blend();
        }
    };
    fov::Holder holder;
    const int plus20 = 6;
    passes(holder, plus20, 40);
    CHECK(std::abs(view - 80) < 0.01 && std::abs(target - 80) < 0.01); // no runaway: 60 + 20
    view = target = 60; // a load: a new camera at the same game's own 60, given its 80 again
    CHECK(holder.hold(plus20, read, write).empty() && std::abs(target - 80) < 0.01);
    for (int pass = 0; pass < 40; ++pass)
        blend();
    view = target = 70; // a load: a new camera, the game's own 70
    passes(holder, plus20, 40);
    CHECK(std::abs(view - 90) < 0.01);
    passes(holder, fov::kNone, 40); // back at +0°: the game's own given back once
    CHECK(std::abs(view - 70) < 0.01);
    // An easing blend (a third of the way each pass): its last steps, under kSame, are still the blend.
    fov::Holder eased;
    for (int pass = 0; pass < 60; ++pass) {
        CHECK(eased.hold(plus20, read, write).empty());
        view += (target - view) / 3;
    }
    CHECK(std::abs(view - 90) < 0.01 && std::abs(target - 90) < 0.01); // no runaway: 70 + 20
}

// A player's log: the game's own names coded, its addresses left out, the rest of the sentence as it is.
static void codedLog()
{
    const auto code = [](std::string_view name) { return "<" + std::to_string(name.size()) + ">"; };
    CHECK(coded("Health found on MainStatSet", code) == "Health found on <11>");
    CHECK(coded("Parry: 12 rows of Foe_Blows times 2", code) == "Parry: 12 rows of <9> times 2");
    CHECK(coded("base Foes: at +0x4bd950", code) == "base Foes: at +0x?");
    CHECK(coded("holds 0x2, 0x80070005, 0xC0000005, 0x7FF61234ABCD", code) == "holds 0x2, 0x80070005, 0xC0000005, 0x?");
    CHECK(coded("modules/MyGame.pwpack: sealed manifest opened", code) == "modules/MyGame.pwpack: sealed manifest opened");
    CHECK(coded("no Reader_C.GetText in /Game/UI_Main", code) == "no <8>.<7> in /Game/<7>");
    CHECK(coded("chunk 1a2b3c4d5e, 12345678 items, a HUD, CryEngine", code) == "chunk <10>, 12345678 items, a HUD, CryEngine");
    CHECK(coded("\xC3\x89p\xC3\xA9" "e: 100 % ok\n", code) == "\xC3\x89p\xC3\xA9" "e: 100 % ok\n");
    CHECK(coded("made on build 1A2B3C4D-123456789, running 5E6F7A8B-99", code) == "made on build 1A2B3C4D-123456789, running 5E6F7A8B-99");
    CHECK(coded("at 1A2B3C4D, 1A2B3C4D-x", code) == "at <8>, <8>-x");
    CHECK(coded("SomeGame.exe, SomeGame.execute, SomeGame.language", code) == "SomeGame.exe, <8>.execute, <8>.language");
    CHECK(coded("Foe_River_C_2147435026 enemy, OBJ012_630_9000", code) == "<11>_2147435026 enemy, <15>");
    CHECK(coded("", code).empty());
}

// The overlay's common rules (modules/common/overlay_rules.hpp): every game's kit goes through them.
void overlayRules()
{
    // Nothing before a save is played, at the title, over the game's menus or a cursor.
    const overlay::Moment played{.playing = true};
    CHECK((overlay::mayShow(played))); // shown while playing
    CHECK((!overlay::mayShow({}))); // nothing before a save is loaded
    CHECK((!overlay::mayShow({.atTitle = true, .playing = true}))); // nothing at the title
    CHECK((!overlay::mayShow({.playing = true, .hidden = true}))); // nothing over the game's menus
    CHECK((!overlay::mayShow({.playing = true, .cursor = true}))); // nothing under a cursor

    // A place the game has not set yet is no place.
    constexpr double kNone = std::numeric_limits<double>::quiet_NaN(), kFar = std::numeric_limits<double>::infinity();
    CHECK((overlay::placed({1, -2, 3})));
    CHECK((!overlay::placed({kNone, 2, 3}) && !overlay::placed({1, kFar, 3}) && !overlay::placed({1, 2, kNone})));

    using overlay::Row;
    const auto spot = [](int choice, bool left, Row row) {
        const overlay::Spot at = overlay::spotOf(choice);
        return at.left == left && at.row == row;
    };
    CHECK((spot(0, false, Row::Top) && spot(1, true, Row::Top) && spot(2, false, Row::Bottom) && spot(3, true, Row::Bottom))); // corners
    CHECK((spot(4, false, Row::Middle) && spot(5, true, Row::Middle))); // the sides' middles
    CHECK((overlay::topOf(Row::Top, 1080, 220, 28, 30) == 28 && overlay::topOf(Row::Bottom, 1080, 220, 28, 30) == 830 &&
           overlay::topOf(Row::Middle, 1080, 220, 28, 30) == 430)); // centred, whatever the insets

    // A marker follows what moves, unless the place read is no longer its own.
    const overlay::Place last{10, 20, 1}, moved{14, 23, 1};
    // A +neutral line on asks the enemies' and the allies' lines too, switched off or not.
    struct Asked {
        xm::syntax::MarkSide side;
    };
    const std::vector<Asked> kinds{{.side = {.hostile = true}}, {}, {.side = {.neutral = true}}, {.side = {.ally = true}}};
    CHECK(overlay::linesToAsk({false, false, true, false}, kinds) == (std::vector<bool>{true, false, true, true}));
    CHECK(overlay::linesToAsk({false, true, false, false}, kinds) == (std::vector<bool>{false, true, false, false}));
    const std::vector<Asked> neutralFirst{{.side = {.neutral = true}}, {.side = {.hostile = true}}};
    CHECK(overlay::linesToAsk({true, false}, neutralFirst) == (std::vector<bool>{true, true}));
    CHECK(overlay::placeAtFrame(last, std::nullopt) == last && overlay::placeAtFrame(last, moved) == moved);
    CHECK(overlay::placeAtFrame(last, overlay::Place{0, 0, 0}) != last && overlay::placeAtFrame(last, overlay::Place{900, 20, 1}) == last &&
          overlay::placeAtFrame(last, overlay::Place{std::numeric_limits<double>::quiet_NaN(), 20, 1}) == last);
    overlay::Slide slide;
    CHECK((!slide.known(5000))); // nowhere before it is told
    slide.to(0, 10, 20, 0, 0, 1000);
    CHECK((slide.known(1000) && slide.place(1000) == std::pair{10.0, 20.0})); // first place at once
    slide.to(0, 20, 20, 1, 0, 1100);
    CHECK((slide.place(1100).first == 10 && slide.place(1150).first == 15 && slide.place(1300).first == 20)); // from one to the next
    slide.to(0, 30, 20, 2, 0, 1150); // told again on the way
    CHECK((slide.place(1150).first == 15 && slide.place(1200).first == 30)); // goes on from where it is
    slide.to(0, 900, 20, 60, 0, 1250);
    CHECK((slide.place(1250).first == 900)); // a travel at once
    slide.to(1, 5, 5, 60, 0, 1300);
    CHECK((slide.layer() == 1 && slide.place(1300).first == 5)); // another map at once
    CHECK((slide.known(4300) && !slide.known(4301))); // lost after a while

    overlay::MapScale mapScale;
    CHECK(mapScale.pixelsPerMetre() == 0); // nothing measured yet
    mapScale.add(0);
    mapScale.add(2);
    mapScale.add(4);
    CHECK(mapScale.pixelsPerMetre() == 3); // the mean of what was measured, none counted as nothing
    for (int i = 0; i < 10 * overlay::MapScale::kMostWeighed; ++i)
        mapScale.add(10);
    CHECK(mapScale.pixelsPerMetre() > 9.99); // a long walk elsewhere still adapts

    overlay::Session session;
    const std::vector<bool> read{true};
    const auto point = [](std::string id, double x) { return overlay::Point{.x = x, .id = std::move(id)}; };
    const std::optional<std::vector<std::size_t>> fromIds;
    const auto next = [&](const std::vector<overlay::Point>& points, double x, long long now, double range = 50) {
        session.next({points, read, {x, 0, 0}, range, 0, now, fromIds});
    };
    next({point("chest", 5), point("far", 45)}, 0, 1000);
    CHECK((session.done()[0] == 0 && session.walked() == 0)); // nothing at the first read
    next({}, 3, 1500);
    CHECK((session.done()[0] == 1 && session.walked() == 3)); // gone while near is done, at the edge is not
    next({point("a", 5)}, 3, 2000);
    next({}, 3, 2500, 30);
    CHECK((session.done()[0] == 1)); // another range tells nothing
    next({point("b", 5)}, 3, 3000, 30);
    next({}, 3, 3000 + overlay::Session::kFollowedMs + 1, 30);
    CHECK((session.done()[0] == 1)); // not from a read long ago
    next({}, 103, 6500, 30);
    CHECK((session.walked() == 3)); // a teleport is not walked
    const std::optional<std::vector<std::size_t>> told{{0, 0}};
    session.next({{}, read, {103, 0, 0}, 30, 0, 7000, told});
    CHECK((session.done()[0] == 3)); // what the game's objects tell counts

    overlay::Session lines;
    const std::vector<bool> both{true, true};
    lines.next({{overlay::Point{.x = 5, .id = "chief", .line = 1}}, both, {0, 0, 0}, 50, 0, 1000, fromIds});
    lines.next({{overlay::Point{.x = 5, .id = "chief", .line = 0}}, both, {0, 0, 0}, 50, 0, 1500, fromIds});
    CHECK((lines.done() == std::vector<int>{0, 0})); // marked by another line now: still there
    lines.next({{}, both, {0, 0, 0}, 50, 0, 2000, fromIds});
    CHECK((lines.done() == std::vector<int>{1, 0}));

    overlay::Session unset; // a thing without a place for one read is still there, and tells nothing when it goes then
    unset.next({{point("chest", 5)}, read, {0, 0, 0}, 50, 0, 1000, fromIds});
    unset.next({{point("chest", kNone)}, read, {0, 0, 0}, 50, 0, 1500, fromIds});
    unset.next({{}, read, {0, 0, 0}, 50, 0, 2000, fromIds});
    CHECK((unset.done() == std::vector<int>{0}));

    overlay::Session dropped; // things the game stops saying from afar: only one gone at hand is done
    const auto lying = [](std::string id, double x) { return overlay::Point{.x = x, .id = std::move(id), .countedWithin = 10}; };
    dropped.next({{lying("near", 9), lying("far", 11)}, read, {0, 0, 0}, 80, 0, 1000, fromIds});
    dropped.next({{}, read, {0, 0, 0}, 80, 0, 1500, fromIds});
    CHECK((dropped.done() == std::vector<int>{1}));
    overlay::Session crowd; // a passer-by gone, even at the player's feet: nothing done
    crowd.next({{overlay::Point{.id = "guest", .countedWithin = overlay::kNeverCounted}}, read, {0, 0, 0}, 80, 0, 1000, fromIds});
    crowd.next({{}, read, {0, 0, 0}, 80, 0, 1500, fromIds});
    CHECK((crowd.done() == std::vector<int>{0}));
}

// An action choice (modules/common/action_choice.hpp): only the option it stays on is done, never one gone past, never a
// value restored with the menu closed.
void actionChoices()
{
    using xm::modules::ChoiceSettle;
    constexpr long long kSettle = ChoiceSettle::kSettleMs;
    ChoiceSettle settle(0);
    CHECK(!settle.look(2, false, 100)); // restored from the settings, the menu closed: not done
    CHECK(!settle.look(2, true, 200));  // the menu opened on it: nothing chosen
    CHECK(!settle.look(3, true, 1000)); // gone past
    CHECK(!settle.look(4, true, 1300)); // still moving
    CHECK(!settle.look(4, true, 1300 + kSettle - 1));
    CHECK(settle.look(4, true, 1300 + kSettle) == 4); // stayed on it: done once
    CHECK(!settle.look(4, true, 9000));
    CHECK(!settle.look(5, true, 9100));
    CHECK(settle.look(5, false, 9200) == 5); // the menu closed at once: done
    CHECK(!settle.look(6, true, 9300));
    CHECK(!settle.look(5, true, 9400)); // back on the one done before it settled
    CHECK(settle.look(5, true, 9400 + kSettle) == 5); // and left there a moment: chosen again (the same hour once more)
    CHECK(!settle.look(5, true, 9400 + 2 * kSettle));
    CHECK(!settle.look(6, true, 9450 + 2 * kSettle));
    CHECK(!settle.look(5, true, 9460 + 2 * kSettle));
    CHECK(!settle.look(5, false, 9470 + 2 * kSettle)); // back on it and the menu closed at once: left as it was
    CHECK(!settle.look(5, true, 9480 + 2 * kSettle));     // the menu open again
    CHECK(settle.look(6, false, 9500 + 2 * kSettle) == 6); // changed and the menu closed between two looks: still chosen
    CHECK(!settle.look(1, false, 9600 + 2 * kSettle));     // changed with the menu closed at both looks: restored
    CHECK((xm::syntax::knownPick("weather") && !xm::syntax::knownPick("rain")));
    // What a load gives back to the game: given again some time after the player is in a world, each once per world.
    using xm::modules::ChoiceAgain;
    constexpr long long kFirst = ChoiceAgain::kAfterMs[0], kLast = ChoiceAgain::kAfterMs.back();
    ChoiceAgain again;
    CHECK(!again.look(0, 90000)); // no world yet
    CHECK(!again.look(1, 100000));
    CHECK(!again.look(1, 100000 + kFirst - 1));
    CHECK(again.look(1, 100000 + kFirst));
    CHECK(!again.look(1, 100000 + kFirst + 100));
    for (const long long after : ChoiceAgain::kAfterMs)
        CHECK(again.look(1, 100000 + after) == (after != kFirst));
    CHECK(!again.look(1, 100000 + 10 * kLast));
    CHECK(!again.look(0, 300000)); // a travel: the character gone, then back
    CHECK(!again.look(1, 301000));
    CHECK(!again.look(2, 302000)); // another load before it was given: counted from the last
    CHECK(!again.look(2, 301000 + kFirst));
    CHECK(again.look(2, 302000 + kFirst));
    again.enter(3, 400000); // the menu open in another world, a choice made there: only the next world gives it again
    again.chosen();
    CHECK(!again.look(3, 400000 + kFirst));
    CHECK(!again.look(3, 400000 + kLast));
    CHECK(!again.look(4, 500000, true)); // another drawn by the game: undone too, not before the first giving
    CHECK(again.look(4, 500000 + kFirst));
    CHECK(again.look(4, 500000 + kFirst + 100, true));
    CHECK(!again.look(4, 500000 + kFirst + 200));
    CHECK(!again.look(0, 500000 + 2 * kFirst, true));
    const auto drawn = xm::parseDrawn("SkyManager.Today+1:0-6");
    CHECK((drawn && drawn->objectClass == "SkyManager" && drawn->field == "Today" && drawn->byte == 1 && drawn->first == 0 && drawn->last == 6));
    CHECK((drawn && drawn->covers(0) && drawn->covers(6) && !drawn->covers(7)));
    for (const char* wrong : {"", "SkyManager", "SkyManager.Today", "SkyManager.Today:6-0", "SkyManager.Today+x:0-6", ".Today:0-6",
                              "SkyManager.:0-6", "SkyManager.Today:0-300"})
        CHECK(!xm::parseDrawn(wrong));
}

// The head's swing softened for a view at the eyes (modules/common/steadied.hpp).
static void steadiedEyes()
{
    using Three = xm::modules::Steadied::Three;
    xm::modules::Steadied steadied(1);
    const auto start = std::chrono::steady_clock::now();
    const auto later = [&](int ms) { return start + std::chrono::milliseconds(ms); };
    CHECK(steadied.at({5, 0, 2}, {5, 0, 0}, start) == (Three{5, 0, 2}));                        // the first picture: where the head is
    const Three swung = steadied.at({5.5, 0, 2}, {5, 0, 0}, later(10));
    CHECK(swung[0] > 5 && swung[0] < 5.25 && swung[2] == 2);                                    // part of the way
    CHECK(std::abs(steadied.at({5.5, 0, 2}, {5, 0, 0}, later(1010))[0] - 5.5) < 1e-6);          // there in the end
    CHECK(std::abs(steadied.at({105.5, 0, 2}, {105, 0, 0}, later(1020))[0] - 105.5) < 1e-6);    // the character's own way, not late
    CHECK(steadied.at({105, 0, 0.5}, {105, 0, 0}, later(1030)) == (Three{105, 0, 0.5}));        // further than the cut: at once
    steadied.at({std::nan(""), 0, 0.5}, {105, 0, 0}, later(1040));
    CHECK(steadied.at({105, 0, 0.5}, {105, 0, 0}, later(1050)) == (Three{105, 0, 0.5}));        // no number once: not kept
}

// The view behind the character (modules/common/third_person.hpp): where it goes for what a game's line answers.
void thirdPerson()
{
    namespace view = xm::modules::thirdperson;
    const auto near = [](float a, float b) { return std::abs(a - b) < 0.001f; };
    const auto read = view::offsetOf("3.8 0.4 -0.2 12");
    CHECK(read && near(read->back, 3.8f) && near(read->right, 0.4f) && near(read->up, -0.2f) && near(read->ahead, 12));
    for (const char* wrong : {"", "1 2 3", "1 2 3 4 5", "1 2 x 4", "1 2 3 0", "1 2 3 -4", "nan 0 0 1", "inf 0 0 1"})
        CHECK(!view::offsetOf(wrong));
    CHECK(view::offsetOf("1 2 3 0.5") && near(view::Offset{.back = 2, .right = -1, .up = 2}.length(), 3));

    // Looking along y from (10, 20, 2): two metres back and one to the right, turned to the point four metres ahead.
    const view::Matrix eyes{1, 0, 0, 10, 0, 1, 0, 20, 0, 0, 1, 2};
    const auto there = view::moved(eyes, {.back = 2, .right = 1, .up = 0.5f, .ahead = 4});
    const auto place = view::column(there, view::kPlace), look = view::column(there, view::kAhead), side = view::column(there, view::kRight);
    CHECK(near(place[0], 11) && near(place[1], 18) && near(place[2], 2.5f));
    const float away = std::sqrt(1 + 36 + 0.25f);
    CHECK(near(look[0], -1 / away) && near(look[1], 6 / away) && near(look[2], -0.5f / away));
    CHECK(near(view::dot(look, side), 0) && near(view::dot(side, side), 1) && std::abs(side[2]) < 0.02f); // its tilt kept, within a degree
    const auto up = view::column(there, view::kUp);
    CHECK(near(view::dot(up, look), 0) && near(view::dot(up, side), 0) && near(view::dot(up, up), 1) && up[2] > 0.9f);
    CHECK(view::moved(eyes, {}) == eyes);

    // In front of a wall at once, out again slowly, there in the end.
    const view::Offset out{.back = 4}, in{.back = 1};
    const float pulled = out.back - view::eased(out, in, 0.02f).back, let = view::eased(in, out, 0.02f).back - in.back;
    CHECK(pulled > 2 * let && let > 0 && near(view::eased(in, out, 10).back, 4) && near(view::eased(out, in, 0).back, 4));
    // The look turns evenly: halfway between a point ten metres ahead and one at five, the inverse of the distance is.
    CHECK(near(view::eased({.ahead = 10}, {.ahead = 5}, view::kTurn * std::log(2.0f)).ahead, 1 / 0.15f));

    // Late behind a walk, never by more than its most; there again once the character stands; none of it at the eyes.
    view::Vector late{};
    for (int frame = 0; frame < 100; ++frame)
        late = view::trailed(late, {0, 0.05f, 0}, 0.01f);
    CHECK(late[1] < -0.2f && late[1] >= -view::kMostBehind - 0.001f && near(late[0], 0));
    CHECK(near(view::column(view::moved(eyes, out, late), view::kPlace)[1], 16 + late[1]));
    CHECK(view::column(view::moved(eyes, {}, late), view::kPlace)[1] == 20);
    CHECK(view::freeShare({}, 4) == 1 && near(view::freeShare(2.2f, 4), 0.5f) && view::freeShare(0.1f, 4) == 0 && view::freeShare(5.0f, 4) == 1);
    for (int frame = 0; frame < 100; ++frame)
        late = view::trailed(late, {}, 0.01f);
    CHECK(near(late[1], 0));
    const auto step = view::trailed({}, {0.1f, 0, 0.1f}, 0.05f); // a stair: softer up than along
    CHECK(step[2] < step[0] && step[0] < 0);

    // A cut from a scene to another, not a gallop's long frame (0.2 s at 13 m/s); a load's moves are cuts all the same.
    CHECK(view::elsewhere({0, 2.1f, 0}, 0.01f) && !view::elsewhere({0, 1.9f, 0}, 0.01f));
    CHECK(!view::elsewhere({0, 2.6f, 0}, 0.2f) && view::elsewhere({0, 4.1f, 0}, 0.2f) && view::elsewhere({0, 5.1f, 0}, 3));
}

// What every kit's pages share (modules/common/page_rows, positions, stored, work_queue), with a host standing for the
// menu: the files players have are read and written back as they were.
std::map<std::string, std::string> g_keptFiles;
std::map<std::string, std::function<void()>> g_pressed; // a row's label -> what its Enter does
char* g_typed = nullptr;                                // the last text row's

PwHost pagesHost()
{
    PwHost host{};
    host.size = sizeof(PwHost);
    host.log = [](const PwHost*, const char*) {};
    host.notify = [](const char*) {};
    host.describe = [](PwPage*, const char*) {};
    host.dynamic = [](PwPage*, const char*, void (*)(PwPage*, void*), void*) -> PwPage* { return nullptr; };
    host.action = [](PwPage*, const char* label, void (*run)(void*), void* user) { g_pressed[label] = [run, user] { run(user); }; };
    host.text = [](PwPage*, const char* label, char* buffer, std::size_t, void (*changed)(void*), void* user) {
        g_typed = buffer;
        g_pressed[label] = [changed, user] { changed(user); };
    };
    host.info = [](PwPage*, const char* label, void (*value)(void*, char*, std::size_t), void* user) {
        g_pressed[label] = [label = std::string(label), value, user] {
            char text[32] = {};
            value(user, text, sizeof(text));
            g_keptFiles[label] = text; // what the row shows
        };
    };
    host.fileRead = [](const char* name, void* buffer, std::size_t capacity) {
        const auto found = g_keptFiles.find(name);
        if (found == g_keptFiles.end())
            return static_cast<std::size_t>(-1);
        std::memcpy(buffer, found->second.data(), std::min(capacity, found->second.size()));
        return found->second.size();
    };
    host.fileWrite = [](const char* name, const void* data, std::size_t size) {
        g_keptFiles[name] = std::string(static_cast<const char*>(data), size);
        return true;
    };
    return host;
}

// A speed or a factor given through a command: when, and how often it is tried.
void givenChoices()
{
    using xm::modules::GivenChoice;
    GivenChoice speed;
    int runs = 0;
    bool takes = true;
    auto now = GivenChoice::Clock::now();
    const auto give = [&](float chosen) { return speed.give(chosen, 1, [&] { return ++runs, takes; }, now); };

    CHECK(give(1) && runs == 0);  // the game's own, nothing else given before: left alone
    CHECK(give(2) && runs == 1);
    CHECK(give(2) && runs == 1);  // once
    speed.again();                // a load
    CHECK(give(2) && runs == 2);
    CHECK(give(1) && runs == 3);  // the game's own given back, once
    speed.again();
    CHECK(give(1) && runs == 3);  // and not again after a load

    takes = false;
    CHECK(!give(3) && runs == 4 && speed.refused());
    CHECK(give(3) && runs == 4);  // waits before another try
    now += std::chrono::minutes(1);
    CHECK(give(3) && runs == 5);  // refused again: said once
    CHECK(give(4) && runs == 6);  // another option: tried at once
    takes = true;
    now += std::chrono::minutes(1);
    CHECK(give(4) && runs == 7 && !speed.refused());

    // A value naming itself, or another mark filled already, is left as it is.
    CHECK(xm::syntax::fill("{a} {b} {a}", {{"a", "x{a}"}, {"b", "2"}}) == "x{a} 2 x{a}");
}

// A value held while its switch is on, and when an open grid reads again.
void heldAndRefreshed()
{
    xm::modules::HeldValue<int> held;
    std::optional<int> game = 5; // none: the object is not made
    bool takes = true;
    int writes = 0;
    const auto pass = [&](bool on) {
        held.pass(on, 9, [&] { return game; }, [&](int value) {
            ++writes;
            if (!game || !takes)
                return false;
            game = value;
            return true;
        });
    };
    CHECK(!held.given());
    pass(false);
    CHECK((game == 5 && writes == 0 && !held.given()));
    pass(true), pass(true);
    CHECK((game == 9 && writes == 1 && held.given()));
    game = 6; // the game's again: held again, its first one kept
    pass(true);
    CHECK((game == 9 && writes == 2));
    takes = false;
    pass(false);
    CHECK((game == 9 && held.given())); // refused: tried again
    takes = true;
    pass(false), pass(false);
    CHECK((game == 5 && !held.given() && writes == 4)); // given back once
    game = 9; // already the line's when switched on: nothing of the game's to give back
    pass(true), pass(false);
    CHECK((game == 9 && writes == 4));
    // The same with an off value: that one given back, the game's own rather once it was seen.
    xm::modules::HeldValue<int> kept;
    int setting = 0;
    const auto passKept = [&](bool on) {
        kept.pass(on, 0, [&] { return std::optional(setting); }, [&](int value) { return setting = value, true; }, 1);
    };
    passKept(false);
    CHECK(setting == 0); // never on: left alone
    passKept(true), passKept(false);
    CHECK(setting == 1);
    setting = 2;
    passKept(true), passKept(false);
    CHECK(setting == 2);
    game.reset();
    pass(true);
    CHECK(!held.given()); // not made yet
    game = 7;
    pass(true);
    game.reset();
    pass(false);
    CHECK(!held.given()); // gone meanwhile: nothing left to give back to
    game = 8;
    pass(false);
    CHECK(game == 8);

    xm::modules::GridRefresh grid(1000);
    constexpr long long open = xm::modules::GridRefresh::kOpenMs;
    CHECK((!grid.due(0) && !grid.due(50'000))); // never asked
    grid.ask(50'000);
    CHECK(grid.due(50'000));
    grid.read(50'000);
    CHECK((!grid.due(50'999) && grid.due(51'000)));
    grid.readAtOnce();
    CHECK((grid.due(50'001) && grid.due(50'000 + open - 1) && !grid.due(50'000 + open))); // closed since
}

// Pieces of a text, and the running program's own code found through its headers.
int codeToFind() { return 0x5A17C0DE; }

void piecesAndSections()
{
    CHECK((xm::partsOf("a\t\tb", '\t') == std::vector<std::string>{"a", "", "b"} && xm::partsOf("", '\n') == std::vector<std::string>{""}));
    const std::string_view element = R"(<item kindname="k" name = "x y" empty="" bare=1 cut="z)";
    CHECK((xm::xmlAttribute(element, "name") == "x y" && xm::xmlAttribute(element, "kindname") == "k"));
    CHECK((xm::xmlAttribute(element, "empty").empty() && xm::xmlAttribute(element, "bare").empty() && xm::xmlAttribute(element, "cut").empty() &&
           xm::xmlAttribute(element, "none").empty() && xm::xmlAttribute("name=\"first\"", "name") == "first"));

    const std::uintptr_t base = xm::executable::base();
    const auto [first, last] = xm::executable::extent(base);
    CHECK((first == base && last > first && xm::executable::extent(0) == std::pair<std::uintptr_t, std::uintptr_t>(0, 0)));
    const auto code = reinterpret_cast<std::uintptr_t>(&codeToFind);
    bool seen = false;
    xm::executable::eachCodeRegion(base, [&](std::span<const std::uint8_t> region) {
        const auto at = reinterpret_cast<std::uintptr_t>(region.data());
        return seen = code >= at && code < at + region.size();
    });
    CHECK((codeToFind() != 0 && seen));

    // An address file's entry: section and offset, refused when written otherwise.
    const std::string entries = "{ \"hash\": \"12\", \"offset\": \"0001:00000010\" }, { \"symbol\": \"a::B\", \"offset\": \"9999:00000010\" }, "
                                "{ \"hash\": \"13\" }, { \"hash\": \"14\", \"offset\": \"1:10\" }";
    CHECK((xm::red4::entryAddress(entries, xm::red4::idKey(12)) == base + xm::executable::sections(base)[0].VirtualAddress + 0x10));
    CHECK((xm::red4::entryAddress(entries, xm::red4::symbolKey("a::B")) == 0 && xm::red4::entryAddress(entries, xm::red4::idKey(13)) == 0 &&
           xm::red4::entryAddress(entries, xm::red4::idKey(14)) == 0 && xm::red4::entryAddress(entries, xm::red4::idKey(15)) == 0));
}

std::set<std::string> g_tilePictures; // what the fake host below keeps
int g_tilesForgotten = 0;

// What the game does before its first picture: the lines read by each kit, what is kept of them, the code written.
// The addresses of the executable a manifest names, found again in another build by its exe= base lines.
// The exe= base lines of a manifest whose lines name three addresses of the executable.
const std::string kExeHead = "game G\nexe G.exe\nengine unreal5\nbuild 12345678-1000\n";
const std::string kExeUsed = "hold Weight exe +0xABCD00>+0x20 float =100\nchoice Prices factors=1,2 exe 0xABCD80[/24].0x8>0x80:float\n"
                             "hostiles +0x120>+0x40 exe:0x1234 enemies=-500\n";
const std::string kExeBases = "base Overload exe=0xABCD00 disp=1 next=5 then=17 E8 ?? ?? ?? ?? 33 C0\n"
                              "base Economy exe=0xABCD80 48 8B 05 ?? ?? ?? ??\nbase Attitude exe=0x1234 +code 40 53\n";

void exeBaseLines()
{
    std::string error;
    const auto manifest = xm::parseManifest(kExeHead + kExeBases + kExeUsed, error);
    CHECK(manifest && manifest->exeBases.size() == 3 && manifest->startPatches.bases.empty());
    if (!manifest)
        return;
    const xm::ExeBase& first = manifest->exeBases[0];
    CHECK(first.name == "Overload" && first.address == 0xABCD00 && first.displacement == 1 && first.next == 5 && first.then == 17 &&
          first.signature == "E8 ?? ?? ?? ?? 33 C0" && !first.code && manifest->exeBases[2].code && !manifest->exeBases[1].then);
    CHECK(xm::parseManifest(kExeHead + kExeUsed, error)); // none at all: these lines hold for the build line's build alone
    for (const auto& [lines, why] : {std::pair<std::string, const char*>{kExeUsed + "base Overload exe=0xABCD00 48 8B 05 ?? ?? ?? ??\n", "has no base line"},
                                     {kExeUsed + kExeBases + "base More exe=0xABCD40 48 8B 05 ?? ?? ?? ??\n", "no line names exe=0xABCD40"},
                                     {kExeUsed + kExeBases + "base Twice exe=0xABCD00 48 8B 05 ?? ?? ?? ??\n", "given twice"},
                                     {kExeUsed + kExeBases + "base Economy exe=0xABCD40 48 8B 05 ?? ?? ?? ??\n", "given twice"},
                                     {kExeUsed + "base Overload exe=0xABCD00 then=256 48 8B 05 ?? ?? ?? ??\n", "0 to 255"},
                                     {kExeUsed + "base Overload exe=ABCD00 48 8B 05 ?? ?? ?? ??\n", "exe=0x<address>"},
                                     {kExeUsed + "base Overload exe=0x0 48 8B 05 ?? ?? ?? ??\n", "exe=0x<address>"}})
        CHECK(!xm::parseManifest(kExeHead + lines, error) && error.contains(why));
}

// A manifest's text for another build: every way a line writes an address, the one not found left as it was.
void exeAddressesMoved()
{
    std::string error;
    const std::string written = "each A B exe:0x1234 with=exe:0xABCD00,{exe>+0xABCD00>+0x20} entries=0xABCD80&0xFF[8/96].0x8 id=+0x38@0xABCD80/32";
    CHECK(xm::movedTo(written, {{0xABCD80, 0xBBCD80}, {0x1234, 0x5678}, {0x38, 0x99}, {0x20, 0x99}, {0x8, 0x99}}) ==
          "each A B exe:0x5678 with=exe:0xABCD00,{exe>+0xABCD00>+0x20} entries=0xBBCD80&0xFF[8/96].0x8 id=+0x38@0xBBCD80/32");
    const std::string wrapped = "hold Weight exe\n  +0xABCD00>+0x20 float =100\r\n" // lines going on in the next
                                "choice Prices factors=1,2 exe\r\n\t0xABCD80[/24].0x8>0x80:float\n";
    CHECK(xm::movedTo(wrapped, {{0xABCD00, 0xBBCD00}, {0xABCD80, 0xBBCD80}}) ==
          "hold Weight exe\n  +0xBBCD00>+0x20 float =100\r\nchoice Prices factors=1,2 exe\r\n\t0xBBCD80[/24].0x8>0x80:float\n");
    CHECK(!xm::parseManifest(kExeHead + "base Overload exe=0xABCD00 48 8B 05 ?? ?? ?? ??\n" + wrapped, error) && error.contains("0xABCD80, an address"));
    auto moved = xm::parseManifest(xm::movedTo(kExeHead + kExeBases + kExeUsed, {{0xABCD80, 0xBBCD80}, {0x1234, 0x5678}}), error);
    CHECK(moved && moved->attitude->function == 0x5678 && moved->choices[0].set.field.starts_with("0xBBCD80[") &&
          moved->values[0].field.starts_with("+0xABCD00>"));
    if (moved) {
        moved->lost = {0xABCD00};
        CHECK(xm::namesLost(*moved, "exe +0xABCD00>+0x20") && xm::namesLost(*moved, "limit={exe>+0xABCD00>+0x20}"));
        CHECK(!xm::namesLost(*moved, "exe 0xBBCD80[/24].0x8") && !xm::namesLost(*moved, "+0xABCD00>+0x20")); // a path from something else
    }

}

// In a program laid out as Windows loads one: a page of headers, one of code. Calls lead to a small function, which reads
// the address looked for; a signature there twice leads nowhere, nor one leading out of the program.
void exeBasesFound()
{
    std::string error;
    const auto manifest = xm::parseManifest(kExeHead + kExeBases + kExeUsed, error);
    constexpr std::size_t kPage = 4096;
    auto* const image = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 2 * kPage, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(manifest && image);
    if (!manifest || !image)
        return;
    reinterpret_cast<IMAGE_DOS_HEADER*>(image)->e_lfanew = 0x80;
    auto* const headers = reinterpret_cast<IMAGE_NT_HEADERS64*>(image + 0x80);
    headers->FileHeader.NumberOfSections = 1;
    headers->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    headers->OptionalHeader.SizeOfImage = 2 * kPage;
    IMAGE_SECTION_HEADER& section = *IMAGE_FIRST_SECTION(headers);
    section.VirtualAddress = kPage, section.Misc.VirtualSize = kPage, section.Characteristics = IMAGE_SCN_MEM_EXECUTE;
    // The displacement after the bytes.
    const auto write = [&](std::size_t at, std::initializer_list<std::uint8_t> bytes, std::int32_t displacement) {
        std::ranges::copy(bytes, image + at);
        std::memcpy(image + at + bytes.size(), &displacement, sizeof displacement);
    };
    write(0x1100, {0xE8}, 0x1200 - 0x1105);            // a call, and what follows it
    image[0x1105] = 0x33, image[0x1106] = 0xC0;
    write(0x120E, {0x48, 0x8D, 0x0D}, 0x1800 - 0x1215); // 17 bytes into the function called
    write(0x1300, {0x48, 0x8B, 0x05}, 0x7000);
    image[0x1400] = image[0x1500] = 0x40, image[0x1401] = image[0x1501] = 0x53;
    const auto at = reinterpret_cast<std::uintptr_t>(image);
    const auto& lines = manifest->exeBases;
    CHECK(xm::modules::foundIn(at, lines[0]) == 0x1800u);
    CHECK(!xm::modules::foundIn(at, lines[1]) && !xm::modules::foundIn(at, lines[2]));
    image[0x1501] = 0; // now there once
    CHECK(xm::modules::foundIn(at, lines[2]) == 0x1400u);
    image[0x1210] = 0xC1; // the function called reads nothing there any more
    CHECK(!xm::modules::foundIn(at, lines[0]));
    VirtualFree(image, 0, MEM_RELEASE);
}

// This program as another build: a function found where the address not found lay in the manifest's own build.
void readForAnotherBuild()
{
    std::string error;
    PwHost log{};
    log.log = [](const PwHost*, const char*) {};
    const PwHost* const before = std::exchange(xm::modules::g_host, &log);
    const std::uintptr_t program = xm::executable::base();
    const auto* const code = reinterpret_cast<const std::uint8_t*>(&readForAnotherBuild);
    const auto here = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(code) - program);
    std::string signature;
    for (int i = 0; i < 64; ++i)
        signature += std::format(" {:02X}", code[i]);
    const auto other = xm::modules::parseForThisBuild(
        std::format("game G\nexe {}\nengine unreal5\nbuild 12345678-1000\nhold Weight exe +0x{:X}>+0x20 float =100\n"
                    "hostiles +0x120>+0x40 exe:0x1234 enemies=-500\nbase Found exe=0x1234 +code{}\n"
                    "base Lost exe=0x{:X} 48 8B 05 ?? ?? ?? ?? 01 23 45 67 89 AB CD EF\n",
                    xm::modules::executablePath().filename().string(), here, signature, here),
        error);
    CHECK(other && other->attitude->function == here && other->lost.size() == 1 && !std::ranges::contains(other->lost, here) &&
          xm::namesLost(*other, "exe " + other->values[0].field) && other->build != "12345678-1000");
    xm::modules::g_host = before;
    if (!other)
        return;
    const std::string found = std::format("exe:0x{:X}", here);
    CHECK(!xm::modules::astrayIn(*other)(found) && xm::modules::astrayIn(*other)("exe " + other->values[0].field));
    xm::Manifest notRead = *other;
    notRead.build = "12345678-1000"; // one without exe= bases: none of its addresses holds here
    CHECK(xm::modules::astrayIn(notRead)(found));
}

void startPatches()
{
    std::string error;
    const std::string lines = "base Films +code 40 53 48\npatch pausewand \"Skip the logos\" Films+2 EB\n";
    const auto one = [](const auto& manifest) {
        return manifest && manifest->startPatches.bases.size() == 1 && manifest->startPatches.patches.size() == 1 &&
               manifest->startPatches.patches[0].place.offset == 2;
    };
    CHECK(one(xm::cry::parseManifest("exe G.exe\nengine cryengine\n" + lines, error)));
    CHECK(one(xm::red3::parseManifest("game G\nexe G.exe\nengine redengine3\n" + lines, error)));
    CHECK(one(xm::parseManifest("game G\nexe G.exe\n" + lines, error)));
    // A signature (two bytes) that stops before the bytes replaced: refused.
    const auto patched = [&](std::string_view patch) {
        return xm::parseManifest(std::format("game G\nexe G.exe\nbase Films +code 40 53\npatch pausewand Skip {}\n", patch), error).has_value();
    };
    CHECK(patched("Films+1 EB") && patched("Films EB 00"));
    for (const char* past : {"Films+2 EB", "Films+1 EB 00", "Films+7F EB"})
        CHECK(!patched(past) && error.contains("past the signature of base Films"));
    const std::string baseless = "patch pausewand Skip Films EB\n";
    CHECK(!xm::cry::parseManifest("exe G.exe\nengine cryengine\n" + baseless, error) && error.contains("no base line named Films"));
    CHECK(!xm::red3::parseManifest("game G\nexe G.exe\nengine redengine3\n" + baseless, error) && error.contains("no base line named Films"));
    CHECK(!xm::parseManifest("game G\nexe G.exe\n" + baseless, error) && error.contains("no base line named Films"));

    const std::vector<std::uint8_t> bytes{0x0A, 0xFF};
    CHECK(xm::bytes::toHex(bytes.data(), bytes.size()) == "0AFF" && xm::bytes::ofHex("0AfF") == bytes && xm::bytes::ofHex("")->empty());
    CHECK(!xm::bytes::ofHex("0AF") && !xm::bytes::ofHex("0G") && !xm::bytes::ofHex("-1"));

    using namespace xm::start_patches;
    const Found found{"game.dll", "6754A3F1-123456789", {{true, 0x1F, {0x74, 0x1E}, {0xEB, 0x1E}, "40 53+2"}, {false, 0, {0x40}, {0xC3}, "40 53+0"}}};
    CHECK(read(toText(found)) == found);
    CHECK(read("\t1-2\n") == Found({"", "1-2", {}})); // the executable's own code, no line left
    for (const char* wrong : {"", "g.dll\n", "g.dll\t\n", "g.dll\t1-2", "g.dll\t1-2\nyes\t1F\t74\tEB\tx\n", "g.dll\t1-2\non\t1F\t74\tEB\n",
                              "g.dll\t1-2\non\t1G\t74\tEB\tx\n", "g.dll\t1-2\non\t1F\t74\tEB90\tx\n", "g.dll\t1-2\non\t1F\t7\tE\tx\n",
                              "g.dll\t1-2\non\t1F\t\t\tx\n", "g.dll\t1-2\non\t123456789\t74\tEB\tx\n"})
        CHECK(!read(wrong));

    constexpr std::size_t kPage = 4096;
    auto* const code = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kPage, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(code != nullptr);
    if (!code)
        return;
    const auto library = reinterpret_cast<std::uintptr_t>(code);
    const Patch patch{true, 4, {0x74, 0x1E}, {0xEB, 0x1E}, ""};
    CHECK(!put(library, patch, true) && code[4] == 0); // neither the game's bytes nor ours: left alone
    code[4] = 0x74, code[5] = 0x1E;
    CHECK(put(library, patch, true) == xm::detour::Patched::Written && code[4] == 0xEB);
    CHECK(!put(library, patch, true)); // there already
    CHECK(put(library, patch, false) == xm::detour::Patched::Written && code[4] == 0x74);
    VirtualFree(code, 0, MEM_RELEASE);
}

// A map's tiles past the memory they may take: none of those on screen let go (read again for ever), the others are.
void mapTileBudget()
{
    static PwHost host{};
    host.size = sizeof(host);
    host.picture = [](const char* key, const void* rgba, int, int) -> void* {
        if (rgba)
            g_tilePictures.insert(key);
        return g_tilePictures.contains(key) ? &host : nullptr;
    };
    host.forgetPicture = [](const char* key) { g_tilePictures.erase(key), ++g_tilesForgotten; };
    constexpr int kSide = 4096; // 64 MB: four tiles in the budget
    maptiles::Loader loader(&host, "test", kSide, kSide, [](auto...) { return std::vector<std::uint8_t>(std::size_t{4} * kSide * kSide); });
    // Frames showing the tiles from `first` on, until all are there, then a few more.
    const auto show = [&](std::uint32_t first, std::uint32_t count) {
        for (int after = 0, frames = 0; after < 20 && frames < 5000; ++frames) {
            bool whole = true;
            for (std::uint32_t x = first; x < first + count; ++x) {
                bool pending = false;
                whole = loader.tile(0, 0, x, 0, 0, pending) && whole;
            }
            after = whole ? after + 1 : 0;
            if (!whole)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    show(0, 12); // three times the budget
    CHECK(g_tilePictures.size() == 12 && g_tilesForgotten == 0);
    show(20, 2);
    CHECK(g_tilePictures.size() == 4 && g_tilePictures.contains("test:0:0:20:0:0") && g_tilePictures.contains("test:0:0:21:0:0"));
}

// The kinds a map with the game's own pins shows: a place's kind is 0 for a travel point, else its pin line's plus one.
void mapPinKinds()
{
    CHECK(mappage::pinKinds({}).size() == 1);
    const auto kinds = mappage::pinKinds({{.label = "Camps", .icon = "swords", .ends = true}, {.label = "Shops", .icon = "gem"}});
    CHECK(kinds.size() == 3 && kinds[0].label == mappage::travelKind().label && kinds[1].label == "Camps" && kinds[1].progress && !kinds[1].travel);
    CHECK(kinds.size() == 3 && kinds[2].label == "Shops" && kinds[2].icon == "gem" && !kinds[2].progress);
}

void sharedPageRows()
{
    static const PwHost host = pagesHost();
    xm::modules::g_host = &host;
    using namespace xm::modules;
    namespace saved = xm::modules::positions;

    g_keptFiles["lines"] = "one\ntwo\n";
    CHECK((storedLines(&host, "lines") == std::vector<std::string>{"one", "two", ""} && storedLines(&host, "none").empty()));

    static int given = 0;
    g_keptFiles["gold/kept.txt"] = "250";
    addAmountRow(&host, nullptr, "Gold", "gold/kept.txt", kFirstAmount, "", [](int count) { given += count; });
    CHECK(std::string(g_typed) == "250"); // the one typed last time
    g_pressed["Gold"]();
    CHECK(given == 250);
    std::memcpy(g_typed, "none", sizeof("none"));
    g_pressed["Gold"]();
    CHECK((given == 250 && g_keptFiles["gold/kept.txt"] == "none")); // no number: nothing given
    addAmountRow(&host, nullptr, "Other", "gold/new.txt", kFirstAmount, "", [](int) {});
    CHECK(std::string(g_typed) == "1000"); // nothing kept: the first amount

    struct Show {
        std::string label;
    };
    static const std::vector<Show> shows{{"level"}, {"age"}};
    static ShownValues values;
    values.add(&host, nullptr, shows);
    g_pressed["age"]();
    CHECK(g_keptFiles["age"].empty()); // not read yet
    values.read(shows, [](const Show& show) { return std::string(show.label == "level" ? "3" : "41"); });
    g_pressed["level"](), g_pressed["age"]();
    CHECK((g_keptFiles["level"] == "3" && g_keptFiles["age"] == "41"));

    const std::vector<int> shown{10, 20, 30};
    const std::size_t picked[] = {2, 7, 0}; // 7: a tile gone since the grid was filled
    int sum = 0;
    eachPicked(picked, std::size(picked), shown, [&](int item) { sum = sum * 100 + item; });
    CHECK(sum == 3010); // those there, in the order picked
    CHECK((counted("Apple", 1) == "Apple" && counted("Apple", 3) == "Apple x3" && lowered("BP_Tree 2") == "bp_tree 2"));

    CHECK((tileCount(3) == "x 3" && tileCount(0).empty() && tileCount(-1).empty()));
    static std::vector<std::string> offered;
    static int chosen = 1;
    PwHost choosing = pagesHost();
    choosing.choice = [](PwPage*, const char* label, int* index, const char* const* options, int count) {
        offered.assign(options, options + count);
        offered.push_back(std::format("{} {}", label, *index));
    };
    addChoice(&choosing, nullptr, "Regen", &chosen, {"x1", "x2"});
    CHECK((offered == std::vector<std::string>{"x1", "x2", "Regen 1"}));
    // The Unreal kit keeps its rows and gives them to the menu later: the options are gone by then.
    offered.clear();
    char kept[] = "x1";
    const char* options[] = {kept, "x2"};
    rows::recorder(&choosing)->choice(nullptr, "Regen", &chosen, options, 2);
    kept[1] = '9', options[1] = "gone";
    CHECK(offered.empty());
    rows::show(nullptr, {}, {});
    CHECK((offered == std::vector<std::string>{"x1", "x2", "Regen 1"}));

    WorkQueue queue;
    std::string ran;
    queue.push([&] {
        ran += "a";
        queue.push([&] { ran += "c"; });
    });
    queue.push([&] { ran += "b"; });
    CHECK((queue.runAll() && ran == "ab" && queue.runAll() && ran == "abc" && !queue.runAll())); // in their order, those given meanwhile next
    queue.push([&] { ran += "d"; });
    CHECK((queue.take().size() == 1 && !queue.runAll() && ran == "abc")); // taken away: never run
    queue.push([&] { ran += "e"; });
    queue.runNext(std::chrono::milliseconds(0)), queue.runNext(std::chrono::milliseconds(0));
    CHECK(ran == "abce");

    // The saved positions' file: what does not read is left out, the rest written back as it was.
    const std::string camp = "Valley\tCamp\t1.500 -2.000 3.250\n";
    g_keptFiles["teleport/game.txt"] = camp + "Valley\tBroken\t1 2\nno tabs\n\tNo map\t1 2 3\n";
    static saved::Place went;
    saved::add(host, nullptr, "teleport/game.txt",
                   {[] { return std::optional(saved::Place{"Valley", 7, 8, 9}); },
                    [](const saved::Place& place, std::string&) { return went = place, true; }, [](std::function<void()> job) { job(); }});
    g_pressed["Save this position"]();
    CHECK(g_keptFiles["teleport/game.txt"] == camp + "Valley\tPosition 1\t7.000 8.000 9.000\n");
    saved::teleport({"Hills", 1, 1, 1}, "Elsewhere");
    CHECK(went.map.empty()); // another map: not gone to
    saved::teleport({"Valley", 1, 1, 1}, "Camp");
    g_pressed["Back to the last point"]();
    CHECK((went.x == 7 && went.z == 9)); // where it was before
    saved::keepLastPoint({"Valley", 50, 0, 0}, [](const saved::Place& kept) { return kept.x == 7; });
    g_pressed["Back to the last point"]();
    CHECK(went.x == 7); // the way back kept as it was
    saved::keepLastPoint({"Valley", 50, 0, 0}, [](const saved::Place&) { return false; });
    g_pressed["Back to the last point"]();
    CHECK(went.x == 50); // or replaced

    // An Unreal game's: its FVector's bytes, floats or doubles.
    const std::string floats = "0000803f000000c000005040", doubles = "000000000000f03f00000000000000c00000000000000a40";
    for (const std::string& hex : {floats, doubles}) {
        const auto bytes = ::positions::bytesFrom(hex);
        CHECK((bytes && ::positions::vectorOf(*bytes) == std::array<double, 3>{1, -2, 3.25} && ::positions::hexOf(*bytes) == hex));
        CHECK((bytes && ::positions::bytesOf({1, -2, 3.25}, bytes->size()) == *bytes));
        CHECK(::positions::bytesFrom(hex + "\r") == bytes); // a file saved with Windows line ends
    }
    CHECK((!::positions::bytesFrom("") && !::positions::bytesFrom(floats.substr(2)) && !::positions::bytesFrom("zz" + floats.substr(2))));
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0); // a failed check is seen even if a later one crashes
    givenChoices();
    heldAndRefreshed();
    piecesAndSections();
    mapPinKinds();
    sharedPageRows();
    codedLog();
    fieldOfViewBlend();
    sdkFieldsAdded();
    manifestSyntax();
    treeOfNodes();
    lootRules();
    red3Manifest();
    steadiedEyes();
    memoryManifest();
    memoryMapFiles();
    landing();
    memoryCatalog();
    memoryTexts();
    memoryArchives();
    detourCallBefore();
    checkWordBehind();
    detourAnswers();
    detourCallAfter();
    detourReplaceWith();
    red4Bindings();
    rowsSharingAField();
    red4Resources();
    red4Manifest();
    red3Files();
    weighing();
    sharedPageAndPageOrder();
    byteOrderMark();
    wholeValueLabels();
    enemiesLine();
    artworkLine();
    worldMapLine();
    detailLines();
    detailText();
    layeredFiles();
    eachLines();
    blockLines();
    setLines();
    describeLines();
    markerLine();
    orderLines();
    sectionLines();
    menuSections();
    boolArguments();
    literalLines();
    antiCheats();
    modLoaders();
    stopLines();
    detectLines();
    recipesLine();
    detectClasses();
    summonLines();
    statArrayEntries();
    textCache();
    locations();
    enemyHealthRule();
    navigationWraps();
    closedMenuIgnoresInput();
    emptyPage();
    subMenusAndBack();
    sliderClamped();
    multiplierTyped();
    multiplierOddSteps();
    choiceEnds();
    choiceWithoutOptions();
    action();
    canvasPageGetsTheKeys();
    unavailableDoesNothing();
    shortcuts();
    pins();
    sliderSettingsOnChoice();
    rangeFactorsChoice();
    favoritesAndRecent();
    textRows();
    gridSort();
    store();
    dynamicPageRebuilt();
    heldDirectionRepeats();
    selectDoesNotRepeat();
    layoutAnchoring();
    rowDescriptionsAndPageLook();
    themeParsing();
    sealedPacks();
    keptSettings();
    writings();
    languagesAndTranslations();
    itemGrid();
    reviewedMenuCases();
    reviewedFileCases();
    settingsOfAbsentModules();
    utf16();
    reviewedStoreCases();
    gameBuilds();
    visibleRowWindow();
    signaturePatterns();
    memoryScan();
    pixelConversion();
    unrealReflection();
    manifestParsing();
    firstPersonLine();
    unbentBody();
    unrealContainers();
    playScript();
    cryManifest();
    multipliedValue();
    chromeManifest();
    fileBytes();
    chromeMap();
    emptiedSeen();
    tickQueue();
    classLayout();
    cryPakAndPictures();
    bugReport();
    overlayRules();
    actionChoices();
    thirdPerson();
    mapTileBudget();
    startPatches();
    exeBaseLines();
    exeAddressesMoved();
    exeBasesFound();
    readForAnotherBuild();

    std::printf(failures ? "%d failure(s)\n" : "core tests ok\n", failures);
    return failures != 0;
}
