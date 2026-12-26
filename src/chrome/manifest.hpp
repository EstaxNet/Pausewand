// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The manifest of a Chrome Engine game (C-Engine): the engine's own library exports its functions by name, so the kit asks
// it for the level, the camera, the characters and the ground; only what lives in the game's library (gamedll_*.dll) needs a
// signature.
//
//     game My Game
//     exe MyGame.exe
//     engine chrome
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
//     base <name> [disp=<n>] [next=<n>] [+code] <signature>   an address in the game's library, as the memory kit's base
//                                       line (memory/manifest): a global read by the code matched, the function a call
//                                       there goes to (disp=1 next=5: "E8 ?? ?? ?? ??..."), or with +code the match itself
//     hold [world] <label> [off=<n>] <place> <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>   a switch keeping that value there
//                                       while on, as the memory kit's hold line
//     position <place>                  where the player's object lies ("Player 0": the one the global Player points at):
//                                       the World page's saved positions (with a teleport line), the Overlay, the summons
//     teleport <function>               the base's function moving the player's object: (object, its placement, true, no
//                                       entity, no callback, a reason)
//     summoner <function>               the base's function asking the game for a character: (the requests kept, its name,
//                                       a placement, 0)
//     summon <Group> <label> <character>[;<preset>;<value>...]   a tile of the Summon page: the character of that name, with
//                                       the presets given ("Guard;Scenario;General")
//     mark <label> icon=<icon> class=<class>[,<class>...] [health=<hex>[.<hex>...]/<hex>] [+hostile] [+treasure]
//          <text>[,<text>...] [unless <field>=<number>]   a switch of the Overlay page: the objects of those classes around
//                                       whose presets hold one of the texts, but those whose field is that number (a chest
//                                       emptied). health=: a character's health, the last offset of a path from its script
//                                       (30.8.10: +10 of what lies at +8 of...), and its most's after the '/'. +hostile: enemies (health bars, the threat alert); +treasure:
//                                       what the treasure detector looks for
//     position hour=<function> day=<hex>/<hex> <place>   the button lines' hour: the base's function setting it, and where the
//                                       game's clock object lies; day=, the clock's day in it, then the day its last change
//                                       was made, put back to the first after a change (else the game counts a night gone by)
//     button [world] <label> [pick=time|weather] hour=<0-24>|weather=<name>   a button setting the time of day, or the weather
//                                       (foggy, clear, overcast, cloudy, rainy, stormy, or natural: the game's own again);
//                                       with pick=, one option of that choice row
//     describe <row text> <line> | section <title> <row text>...
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/manifest_syntax.hpp"
#include "memory/manifest.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::chrome {

// The engine's weathers, each at its number, and the number that leaves it to the game.
inline constexpr std::string_view kWeathers[] = {"foggy", "clear", "overcast", "cloudy", "rainy", "stormy"};
inline constexpr int kNaturalWeather = -1;

inline constexpr float kHours = 24; // of a day: past the last hour a button can set

struct Summon {
    std::string group, label;
    std::string character; // as the game's spawner takes it: its name, then its presets
};

// Where a character's health lies: a pointer followed at each hop, then its two floats in what is there.
struct HealthPath {
    std::vector<std::size_t> hops;
    std::size_t health = 0, most = 0;
};

struct MarkLine {
    std::string label, icon;
    bool hostile = false, treasure = false;
    std::vector<std::string> presets;             // an object's presets hold one of them
    std::vector<std::string> classes;             // the game's names
    std::optional<HealthPath> health;
    std::string unlessField;                      // "" none: an object whose field is unlessValue is left out
    int unlessValue = 0;
};

struct Button {
    bool world = false; // on the World page
    std::string label;
    std::string pick;                // pick= (syntax::knownPick): one option of that choice row rather than a row
    std::optional<float> hour;       // else the weather
    int weather = kNaturalWeather;   // the engine's number (kWeathers)
};

struct Clock {
    std::string setHour;                // the base of the function setting the hour
    memory::Place place;                // the game's clock object
    std::size_t day = 0, changedDay = 0; // offsets in it: its day, the day of its last change
};

struct Manifest : syntax::ManifestHeader {
    std::vector<memory::Base> bases;
    std::vector<memory::Hold> holds;
    std::optional<memory::Place> position; // the player's object
    std::string teleport, summoner;         // bases, "" without
    std::optional<Clock> clock;             // the position hour= line's
    std::vector<Button> buttons;
    std::vector<Summon> summons;
    std::vector<MarkLine> marks;
};

// The manifest, or none with `error` ("line 4: ..."): an unknown line, a row missing its parts, a base no line gives, a
// line without those it needs.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The character's name in its presets as the game says them ("Character;Guard;Tier;Tier_2"): what ties one met in the world
// to its summon line's tile; "" when none is said.
std::string_view characterName(std::string_view presets);

} // namespace xm::chrome
