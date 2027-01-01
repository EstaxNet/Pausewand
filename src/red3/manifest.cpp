// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red3/manifest.hpp"

#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <initializer_list>
#include <set>
#include <sstream>
#include <utility>

namespace xm::red3 {
namespace {

constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"gold", &Manifest::gold},
    {"speed", &Manifest::speed},
    {"summoner", &Manifest::summon},
    {"root", &Manifest::root},
    {"position", &Manifest::position},
    {"world", &Manifest::world},
    {"teleport", &Manifest::teleport},
    {"bindings", &Manifest::bindings},
    {"texts", &Manifest::texts},
    {"give", &Manifest::give},
    {"remove", &Manifest::remove},
};

// The whole text as a finite number of that type ("0.25", "-3"); nothing for anything else.
template <typename Number>
std::optional<Number> finiteNumber(std::string_view text)
{
    Number number{};
    if (!readNumber(text, number) || !std::isfinite(static_cast<double>(number))) // from_chars takes inf, nan
        return std::nullopt;
    return number;
}

// A hold line's value: "0" or "1" (a bool's byte), "int:<n>" or "float:<x>" (four bytes, the value's bits); nothing
// for anything else.
std::optional<HeldFlag> heldValue(std::string_view text)
{
    if (text == "0" || text == "1")
        return HeldFlag{.value = text == "1" ? 1u : 0u, .size = 1};
    constexpr std::uint8_t kNumberSize = 4;
    const auto number = [&](std::string_view prefix, auto type) -> std::optional<HeldFlag> {
        if (!text.starts_with(prefix))
            return std::nullopt;
        const auto parsed = finiteNumber<decltype(type)>(text.substr(prefix.size()));
        if (!parsed)
            return std::nullopt;
        return HeldFlag{.value = std::bit_cast<std::uint32_t>(*parsed), .size = kNumberSize};
    };
    if (auto held = number("int:", std::int32_t{}))
        return held;
    return number("float:", 0.0f);
}

// The keys a line may repeat, each value added to its list.
constexpr std::pair<std::string_view, std::vector<std::string> Manifest::*> kListKeys[] = {
    {"itembundle", &Manifest::itemBundles}, {"itemfiles", &Manifest::itemFiles}, {"exclude", &Manifest::hiddenTags},
};

// The keys whose line is a key then a value, each kept in its map; the usage said when one lacks its value.
struct PairKey {
    std::string_view key;
    std::map<std::string, std::string> Manifest::*field;
    std::string_view usage;
};
constexpr PairKey kPairKeys[] = {
    {"textlanguage", &Manifest::textLanguages, "textlanguage <menu language> <file language>"},
    {"group", &Manifest::groups, "group <category> <Group>"},
};

// A whole hexadecimal number ("54a0").
bool hexNumber(const std::string& text, unsigned& number)
{
    return readNumber(text, number, 16);
}

// The next words, one whole hexadecimal number each, into `numbers`, and nothing after them.
bool hexWords(std::istringstream& words, std::initializer_list<unsigned*> numbers)
{
    std::string word;
    for (unsigned* number : numbers)
        if (!(words >> word) || !hexNumber(word, *number))
            return false;
    return !(words >> word);
}

// A mark's condition, "<bool property>", "<inventory>#*" or "<inventory>#tag:<tag>", into `mark`; false when it is none.
bool parseCondition(const std::string& text, MarkLine& mark)
{
    constexpr std::string_view kAnything = "#*", kTagged = "#tag:"; // after an inventory's path
    if (const std::size_t equal = text.find('='); equal != std::string::npos) {
        const auto values = syntax::commaParts(std::string_view(text).substr(equal + 1));
        mark.condition = text.substr(0, equal);
        for (const std::string_view value : values.value_or(std::vector<std::string_view>{}))
            if (int number = 0; readNumber(value, number) && 0 <= number && number <= 255) // an enumeration's: a byte's
                mark.values.push_back(number);
            else
                return false;
        return !mark.condition.empty() && !mark.values.empty();
    }
    const std::size_t hash = std::min(text.find('#'), text.size());
    mark.condition = text.substr(0, hash);
    mark.holds = hash < text.size();
    if (!mark.holds)
        return true;
    const std::string_view what = std::string_view(text).substr(hash);
    if (what.starts_with(kTagged))
        mark.tag = what.substr(kTagged.size());
    return !mark.condition.empty() && (what == kAnything || !mark.tag.empty());
}

// A mark row's payload: an array's path, or classes (comma-separated) maybe with a condition.
bool parseTarget(const std::string& payload, MarkLine& mark)
{
    std::istringstream words(payload);
    std::string target, word, more;
    bool read = static_cast<bool>(words >> target);
    if (read && words >> word) { // a condition: stored entities only
        mark.unless = word == "unless";
        std::string condition;
        read = (word == "if" || word == "unless") && (words >> condition) && !(words >> more) && parseCondition(condition, mark);
    }
    if (target.find('.') != std::string::npos) { // a path: an array's things, no condition
        mark.array = target;
        return read && mark.condition.empty();
    }
    for (std::size_t from = 0; read && from <= target.size();) {
        const std::size_t comma = std::min(target.find(',', from), target.size());
        mark.classes.push_back(target.substr(from, comma - from));
        read = !mark.classes.back().empty();
        from = comma + 1;
    }
    return read;
}

// "Method(arg, arg); Method()" into `calls`; false when a part is no such call (quotes and nested parentheses are not read).
bool parseCalls(const std::string& text, std::vector<ScriptCall>& calls)
{
    for (const std::string& part : commands(text)) {
        const std::size_t open = part.find('(');
        if (open == 0 || open == std::string::npos || part.find(')') != part.size() - 1 || part.find_first_of(" '\"") < open)
            return false;
        ScriptCall call{part.substr(0, open), {}};
        std::istringstream arguments(part.substr(open + 1, part.size() - open - 2));
        for (std::string argument; std::getline(arguments, argument, ',');) {
            const std::size_t from = argument.find_first_not_of(' ');
            if (from == std::string::npos)
                return false;
            call.arguments.push_back(argument.substr(from, argument.find_last_not_of(' ') - from + 1));
        }
        calls.push_back(std::move(call));
    }
    return !calls.empty();
}

// A finite number above 0 ("0.25"), the whole text, into `number`.
bool positiveNumber(const std::string& text, float& number)
{
    const std::optional<float> parsed = finiteNumber<float>(text);
    if (!parsed || *parsed <= 0)
        return false;
    number = *parsed;
    return true;
}

// A holdeach row's things and the methods called on each, `open` its first "(" and `near` its option; false when it is none.
bool parseCallEach(const std::string& payload, std::size_t open, const std::string& near, CallEach& each)
{
    const std::size_t from = payload.rfind(' ', open);
    if (from == std::string::npos || !parseTarget(payload.substr(0, from), each.things) || !parseCalls(payload.substr(from + 1), each.calls))
        return false;
    return near.empty() ? each.things.classes.empty() // every stored entity of the world: never meant
                        : positiveNumber(near, each.within);
}

// The things' flags of an option ("locked,!enabled,fact#"); false when one has no name.
bool parseFlags(const std::string& text, std::vector<CallEach::Flag>& flags)
{
    if (text.empty())
        return true; // the option is not given
    const auto parts = syntax::commaParts(text);
    if (!parts)
        return false;
    for (std::string_view part : *parts) {
        CallEach::Flag flag;
        if ((flag.negate = part.starts_with('!')))
            part.remove_prefix(1);
        if ((flag.counted = part.ends_with('#')))
            part.remove_suffix(1);
        if (part.empty())
            return false;
        flags.push_back({std::string(part), flag.negate, flag.counted});
    }
    return true;
}

// A holdeach row's loot options into `each`; false when they do not go together.
bool parseLoot(const syntax::Row& row, CallEach& each)
{
    const std::string source = row.option("loot");
    each.from = row.option("from");
    if (source.empty())
        return each.from.empty() && row.option("owned").empty() && row.option("skip").empty();
    each.source = loot::sourceNamed(source);
    return each.source && !each.from.empty() && !each.things.classes.empty() && parseFlags(row.option("owned"), each.owned) &&
           parseFlags(row.option("skip"), each.skipped);
}

// The items line: hexadecimal numbers, each whole: the array's offset, an item's size, its name's and quantity's offsets;
// for auto loot, all three of its options too.
std::optional<ItemLayout> itemLayout(const syntax::Setting& line)
{
    ItemLayout layout;
    const std::vector<std::string>& words = line.words;
    if (words.size() != 4 || !line.flags.empty() || !hexNumber(words[0], layout.array) || !hexNumber(words[1], layout.size) || !hexNumber(words[2], layout.name) ||
        !hexNumber(words[3], layout.quantity) || layout.size == 0)
        return std::nullopt;
    if (line.options.empty())
        return layout;
    const bool all = line.options.size() == 3 && hexNumber(line.option("id"), layout.id) && hexNumber(line.option("category"), layout.category) &&
                     hexNumber(line.option("tags"), layout.tags);
    return all && layout.id ? std::optional(layout) : std::nullopt;
}

// The inventory line's options, how auto loot takes; nothing when they do not say it.
std::optional<LootCalls> lootCalls(const syntax::Setting& line)
{
    LootCalls loot{.weight = line.option("weight"), .quality = line.option("quality"), .grades = syntax::listed(line, "grades"),
                   .graded = syntax::listed(line, "graded"), .left = syntax::listed(line, "leaves"), .quest = syntax::listed(line, "quest"),
                   .combat = line.option("combat"), .unlimited = line.option("unlimited")};
    std::vector<ScriptCall> take;
    if (!parseCalls(line.option("take"), take) || take.size() != 1 || !std::ranges::contains(take[0].arguments, "{item}"))
        return std::nullopt;
    loot.take = take[0];
    for (const auto& [name, into] : {std::pair{"full", &loot.full}, std::pair{"load", &loot.load}, std::pair{"limit", &loot.limit}}) {
        const std::string asked = line.option(name); // "player.HasEffect(Kind)"
        if (asked.empty())
            continue;
        const std::size_t dot = asked.rfind('.', asked.find('('));
        std::vector<ScriptCall> calls;
        if (dot == 0 || dot == std::string::npos || !parseCalls(asked.substr(dot + 1), calls) || calls.size() != 1)
            return std::nullopt;
        *into = {asked.substr(0, dot), calls[0]};
    }
    if (loot.load.of.empty() != loot.limit.of.empty() || (!loot.load.of.empty() && loot.full.of.empty()) ||
        (!loot.unlimited.empty() && loot.limit.of.empty()))
        return std::nullopt;
    for (const auto& [name, list] : {std::pair{"grades", &loot.grades}, std::pair{"graded", &loot.graded}, std::pair{"leaves", &loot.left},
                                     std::pair{"quest", &loot.quest}})
        if (list->empty() && line.options.contains(name))
            return std::nullopt; // "a,,b"
    if (loot.quality.empty() != loot.grades.empty() || loot.quality.empty() != loot.graded.empty())
        return std::nullopt; // a quality nobody can name, or that is for nothing
    return loot;
}

// A hold line on the menu's own page (EyesLine), after its page; none when it does not read.
std::optional<EyesLine> eyesOf(std::string_view words, std::string& why)
{
    constexpr float kFurthest = 50; // cm: further from the head, no longer its eyes
    const auto line = syntax::setting(words, why);
    if (!line || line->words.size() != 1 || !line->flags.empty())
        return std::nullopt;
    for (const auto& [name, value] : line->options)
        if (value.empty() || (name != "eyes" && name != "hide" && name != "still" && name != "turn" && name != "unless"))
            return std::nullopt;
    const std::vector<std::string> place = syntax::listed(*line, "eyes");
    EyesLine eyes{.label = line->words[0], .hidden = syntax::listed(*line, "hide"), .still = line->option("still"), .filmed = syntax::listed(*line, "unless")};
    if (place.size() != 3 || !readNumber(place[1], eyes.ahead) || !readNumber(place[2], eyes.up) || !(std::abs(eyes.ahead) <= kFurthest) ||
        !(std::abs(eyes.up) <= kFurthest) || eyes.hidden.empty() == line->options.contains("hide") || eyes.filmed.empty() == line->options.contains("unless") ||
        eyes.still.empty() == line->options.contains("turn"))
        return std::nullopt;
    eyes.bone = place[0];
    if (!eyes.still.empty()) {
        std::vector<ScriptCall> turn;
        if (!parseCalls(line->option("turn"), turn) || turn.size() != 1 || !std::ranges::contains(turn[0].arguments, "{yaw}"))
            return std::nullopt;
        eyes.turn = std::move(turn[0]);
    }
    return eyes;
}

// What the lines naming things (`key`: mark, holdeach) need of the others; "" when it is all there.
std::string missingFor(const Manifest& manifest, const MarkLine& things, const std::string& key)
{
    if (!things.classes.empty() && manifest.storage.size == 0)
        return key + " lines of classes need the storage line";
    if (things.holds && manifest.items.size == 0)
        return key + " lines of an inventory's condition (#*) need the items line";
    if (!things.tag.empty() && !manifest.catalog())
        return key + " lines of an item's tag (#tag:) need the Add items lines (the item definitions)";
    return {};
}

} // namespace

// What lines say together that they cannot: "" when nothing.
std::string crossLineError(const Manifest& manifest)
{
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "redengine3")
        return "a REDengine 3 manifest needs game, exe and engine redengine3";
    if (std::string wrong = memory::startPatchesError(manifest.startPatches); !wrong.empty())
        return wrong;
    const int placeLines = !manifest.position.empty() + !manifest.world.empty() + !manifest.teleport.empty();
    if (placeLines != 0 && (placeLines != 3 || manifest.root.empty()))
        return "saved positions need position, world and teleport together, and the root line";
    // Lines that would show nothing without others: said here rather than a page or a value left out without a word.
    if ((!manifest.heldFlags.empty() || !manifest.multipliers.empty() || !manifest.heldEaches.empty() || !manifest.callEaches.empty()) &&
        manifest.root.empty())
        return "hold, holdeach and multiplier lines need the root line: the game's object their paths start from";
    for (const CallEach& each : manifest.callEaches) {
        if (each.within > 0 && manifest.position.empty())
            return "holdeach near= needs the position line: where the character stands";
        if (std::string missing = missingFor(manifest, each.things, "holdeach"); !missing.empty())
            return missing;
        if (each.source && (!manifest.loot || !manifest.items.id))
            return "holdeach loot= needs the inventory line's take= and the items line's id=, category= and tags=";
        if (each.source && std::ranges::any_of(manifest.callEaches, [&](const CallEach& other) { return !other.source && other.things.label == each.things.label; }))
            return "holdeach " + each.things.label + ": a line without loot= has the auto loot lines' label";
    }
    if (manifest.eyes && manifest.position.empty())
        return "hold pausewand needs the position line: the character whose eyes they are";
    if (manifest.eyes && !manifest.eyes->hidden.empty() && (manifest.inventory.empty() || !manifest.items.id))
        return "hold pausewand hide= needs the inventory line, and the items line's id= and category=";
    if (const std::string label = manifest.loot ? manifest.loot->unlimited : ""; !label.empty() &&
        std::ranges::none_of(manifest.toggles, [&](const Line& toggle) { return toggle.label == label; }))
        return "inventory unlimited=" + label + ": no switch line of the Player page has that label";
    if (!manifest.remove.empty() && manifest.inventory.empty())
        return "the remove line needs the inventory line: it acts on the Inventory page";
    if (!manifest.inventory.empty() && (manifest.root.empty() || manifest.items.size == 0 || !manifest.catalog()))
        return "the inventory line needs the root and items lines, and the Add items lines (its names)";
    if (manifest.items.size == 0 &&
        std::ranges::any_of(manifest.shows, [](const Line& show) { return show.command.find('#') != std::string::npos; }))
        return "a show line counting an item (#) needs the items line";
    if (manifest.summon.empty() != manifest.creatures.empty() || (!manifest.summon.empty() && manifest.texts.empty()))
        return "the Summon page needs summoner, summon and texts lines together";
    if (!manifest.freeCamera.empty() && (manifest.root.empty() || manifest.freeCameraGetter.empty()))
        return "freecamera <method> <place getter> <state getter>, with the root line: the game's object holding the camera";
    if (!manifest.marks.empty() && (manifest.root.empty() || manifest.camera.world.empty()))
        return "mark lines need the root and camera lines";
    for (const MarkLine& mark : manifest.marks)
        if (std::string missing = missingFor(manifest, mark, "mark"); !missing.empty())
            return missing;
    if (!manifest.shows.empty() && manifest.root.empty())
        return "show lines need the root line: the game's object their paths start from";
    // The texts alone serve the Summon page too.
    const bool anyCatalog = !manifest.itemBundles.empty() || !manifest.itemFiles.empty() || !manifest.give.empty();
    if (anyCatalog && !manifest.catalog())
        return "the Add items page needs itembundle, itemfiles, texts and give together";
    return {};
}

std::uint32_t ownValue(std::string_view path, std::optional<std::uint32_t> own, std::optional<std::uint32_t> written, std::uint32_t now)
{
    const bool neverSaved = path.starts_with(kAbilityPath) || path.find(kComponent) != std::string_view::npos;
    return own && (!neverSaved || now == written) ? *own : now;
}

namespace {

// A worldmap line, its tiles as large as those of the maps `before`; none: `why`.
std::optional<WorldMap> worldMapOf(const std::string& rest, const std::vector<WorldMap>& before, std::string& why)
{
    const auto refuse = [&](std::string_view usage) {
        why = usage;
        return std::nullopt;
    };
    WorldMap map;
    std::string after = rest; // the label first, quoted when it has spaces
    if (after.starts_with('"')) {
        const std::size_t close = after.find('"', 1);
        map.label = close == std::string::npos ? std::string() : after.substr(1, close - 1);
        after = close == std::string::npos ? std::string() : after.substr(close + 1);
    } else {
        const std::size_t space = after.find(' ');
        map.label = after.substr(0, space);
        after = space == std::string::npos ? std::string() : after.substr(space);
    }
    std::istringstream words(after);
    std::string size, levels, tile, extra;
    const auto value = [](const std::string& word, std::string_view key, std::string& out) {
        if (!word.starts_with(key))
            return false;
        out = word.substr(key.size());
        return !out.empty();
    };
    std::string w1, w2, w3, w4;
    const std::size_t dash = (words >> w1 >> w2 >> w3 >> w4 >> map.cache >> map.prefix) ? w3.find('-') : std::string::npos;
    while (words >> extra) { // the options, after the tiles
        std::string option;
        if (value(extra, "pins=", option) && option.find(':') != std::string::npos) {
            map.pinsBundle = option.substr(0, option.find(':'));
            map.pinsFile = option.substr(option.find(':') + 1);
        } else if (value(extra, "travel=", option)) {
            for (std::size_t from = 0; from <= option.size();) {
                const std::size_t comma = std::min(option.find(',', from), option.size());
                if (comma > from)
                    map.travel.push_back(option.substr(from, comma - from));
                from = comma + 1;
            }
        } else if (!value(extra, "names=", map.names)) {
            return refuse("worldmap options: pins=<bundle>:<file> travel=<kind>,... names=<key prefix>");
        }
        extra.clear();
    }
    const bool pins = !map.pinsBundle.empty() && !map.pinsFile.empty() && !map.travel.empty();
    if (!pins && (!map.pinsBundle.empty() || !map.pinsFile.empty() || !map.travel.empty() || !map.names.empty()))
        return refuse("worldmap pins=<bundle>:<file>, travel=<kind>,... go together, names= with them");
    if (map.label.empty() || !extra.empty() || !value(w1, "world=", map.world) || !value(w2, "size=", size) || !value(w3, "levels=", levels) ||
        !value(w4, "tile=", tile) || dash == std::string::npos || !readNumber(size, map.size) || map.size <= 0 ||
        !readNumber(levels.substr(0, levels.find('-')), map.lowest) || !readNumber(levels.substr(levels.find('-') + 1), map.highest) ||
        map.lowest < 0 || map.highest < map.lowest || map.highest > 8 || !readNumber(tile, map.tile) || map.tile <= 0)
        return refuse("worldmap <label> world=<name> size=<metres> levels=<lowest>-<highest> tile=<pixels> <cache> <prefix>");
    if (!syntax::tileFits(map.tile, before))
        return refuse(syntax::kTileUsage);
    return map;
}

} // namespace

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    Manifest manifest;
    const auto read = syntax::linesAfterHeader(text, manifest, error);
    if (!read)
        return std::nullopt;
    for (const syntax::Line& line : *read) {
        const std::string& key = line.kind;
        const std::string& rest = line.rest;
        const auto bad = [&](std::string_view usage) {
            error = syntax::at(line.number, usage);
            return std::nullopt;
        };
        std::string* const single = syntax::fieldNamed(manifest, kSingleKeys, key);
        std::vector<std::string>* const list = syntax::fieldNamed(manifest, kListKeys, key);
        const PairKey* pair = nullptr;
        for (const PairKey& candidate : kPairKeys)
            if (key == candidate.key)
                pair = &candidate;
        std::string why; // what the grammar refused in a row, said after the line's usage
        const auto said = [&](std::string usage) { return bad(why.empty() ? usage : usage + ": " + why); };
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            *single = rest;
            if (const auto parts = key == "speed" ? syntax::onOff(rest) : std::nullopt) {
                const auto& [slowed, own] = *parts;
                const std::size_t open = own.find('(');
                if (open == 0 || open == std::string::npos || !own.ends_with(')') || open + 2 >= own.size())
                    return bad("speed <command with {speed}> [/ <Method>(<name>)]");
                manifest.speed = slowed;
                manifest.speedOwn = {own.substr(0, open), own.substr(open + 1, own.size() - open - 2)};
            }
        } else if (key == "button" || key == "switch") {
            const bool button = key == "button";
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {button ? "pick" : "state"}, {button ? "" : "again"}, why);
            if (!row)
                return said(key + " [world] <label> " + (button ? "[pick=time|weather|season]" : "[state=<path>&<hex bits>] [+again]") +
                            " <command>");
            if (const std::string pick = row->option("pick"); !pick.empty() && !syntax::knownPick(pick))
                return bad(syntax::kPickUsage);
            // An on / off line with one part left out: the trimmed line keeps only its " /" or "/ " (never a command).
            const std::string& command = row->payload;
            if (!button && (command.ends_with(" /") || command.starts_with("/ ") || command == "/"))
                return bad("switch [world] <label> <on command> / <off command>: both parts needed");
            Line made{row->label, command, {}, row->option("pick")};
            made.again = row->flags.contains("again");
            if (made.again && !setsState(command))
                return bad("switch +again: a command that sets a state ({on}, or \" / \"), given again while on");
            if (const std::string state = row->option("state"); !state.empty()) {
                const std::size_t bits = state.find('&');
                const char* end = state.data() + state.size();
                if (bits == 0 || bits == std::string::npos || setsState(command) ||
                    std::from_chars(state.data() + bits + 1, end, made.mask, 16) != std::from_chars_result{end, std::errc{}} || !made.mask)
                    return bad("switch state=<path>&<hex bits>: where the game holds what its own on/off command flips "
                               "(no {on}, no \" / \")");
                made.state = state.substr(0, bits);
            }
            const bool world = row->page == syntax::Page::World;
            auto& lines = button ? (world ? manifest.worldCalls : manifest.calls)
                                 : (world ? manifest.worldToggles : manifest.toggles);
            lines.push_back(std::move(made));
        } else if (key == "show") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {}, {}, why);
            if (!row)
                return said("show <label> <path>");
            manifest.shows.push_back({row->label, row->payload, {}});
        } else if (key == "amount") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {"default"}, {}, why);
            if (!row || row->option("default").empty())
                return said("amount <label> default=<amount> <command>");
            manifest.amounts.push_back({row->label, row->payload, row->option("default")});
        } else if (std::string_view menuRow = rest; key == "hold" && syntax::takeMenuPage(menuRow)) {
            auto eyes = manifest.eyes ? std::nullopt : eyesOf(menuRow, why);
            if (!eyes)
                return said("hold pausewand <label> eyes=<bone>,<cm ahead>,<cm up> [hide=<category>,...] [still=<bool property> turn=<Method>({yaw}, ...)] [unless=<flag>,...], once");
            manifest.eyes = std::move(eyes);
        } else if (key == "hold") {
            const auto row = syntax::row(rest, syntax::Pages::Player, why);
            // One or more properties held by the same switch, each a path and its value: one entry each, its label.
            constexpr const char* usage = "hold <label> <path> <0|1|int:<n>|float:<x>> [<path> <value>]...";
            if (!row || !syntax::onlyKnown(*row, {}, {}, why))
                return said(usage);
            std::string pairs = row->payload, path, value;
            bool first = true;
            do {
                std::string after;
                if (!syntax::firstWord(pairs, path, after) || !syntax::firstWord(after, value, pairs))
                    return said(usage);
                std::optional<HeldFlag> held = heldValue(value);
                if (!held)
                    return said(usage);
                held->label = row->label;
                held->path = path;
                held->sameSwitch = !first;
                first = false;
                manifest.heldFlags.push_back(std::move(*held));
            } while (!pairs.empty());
        } else if (key == "holdeach") {
            constexpr const char* usage = "holdeach <label> <array> [if <bool property>] <float property>=<float property>, or "
                                          "holdeach <label> [near=<metres>] [loot=<ground|bodies|plants|chests> from=<inventory> [owned=<flags>] [skip=<flags>]] "
                                          "<array, or classes [if|unless <condition>]> <Method>([arguments])[; ...]";
            const auto row = syntax::row(rest, syntax::Pages::Player, {"near", "loot", "from", "owned", "skip"}, {}, why);
            if (!row)
                return said(usage);
            const std::string near = row->option("near");
            if (const std::size_t open = row->payload.find('('); open != std::string::npos) { // methods called
                CallEach each{.things = {.label = row->label}};
                if (!parseCallEach(row->payload, open, near, each) || !parseLoot(*row, each))
                    return bad(usage);
                manifest.callEaches.push_back(std::move(each));
                continue;
            }
            if (!row->options.empty())
                return bad(usage);
            std::istringstream words(row->payload);
            std::vector<std::string> parts;
            for (std::string word; words >> word;)
                parts.push_back(word);
            const bool when = parts.size() == 4 && parts[1] == "if";
            if (parts.size() != (when ? 4u : 2u))
                return bad(usage);
            const std::string& copied = parts.back();
            const std::size_t equal = copied.find('=');
            if (equal == std::string::npos || equal == 0 || equal + 1 == copied.size())
                return bad(usage);
            manifest.heldEaches.push_back({row->label, parts[0], when ? parts[2] : "", copied.substr(0, equal), copied.substr(equal + 1)});
        } else if (key == "choice") {
            // Without base=: factors multiplying float properties (on the Player page). With it: factors running a
            // command with {value}, the base times the factor chosen.
            constexpr const char* usage = "choice <label> factors=<1,2,...> <path>..., or "
                                          "choice [world] <label> factors=<1,0.5,...> base=<number above 0> [+divide] <command with {value}>";
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {"base", "factors"}, {"divide"}, why);
            if (!row)
                return said(usage);
            const auto factors = syntax::factors(row->option("factors"));
            if (row->options.contains("base")) {
                FactorLine factor{.label = row->label, .command = row->payload, .divide = row->flags.contains("divide"),
                                  .world = row->page == syntax::Page::World};
                if (!factors || !positiveNumber(row->option("base"), factor.base) || factor.command.find("{value}") == std::string::npos)
                    return bad(usage);
                factor.factors = *factors;
                manifest.factorLines.push_back(std::move(factor));
            } else {
                if (row->page == syntax::Page::World || !row->flags.empty())
                    return bad(usage); // a paths' choice is on the Player page, without flags
                MultiplierLine multiplier{.label = row->label};
                if (factors)
                    multiplier.factors = *factors;
                std::istringstream words(row->payload);
                for (std::string path; words >> path;)
                    multiplier.paths.push_back(path);
                if (multiplier.factors.empty() || multiplier.paths.empty())
                    return bad(usage);
                // A path multiplied twice would read the other's write as its own: both rewritten at each pass, without end.
                std::set<std::string_view> named;
                for (const MultiplierLine& other : manifest.multipliers)
                    named.insert(other.paths.begin(), other.paths.end());
                for (const std::string& path : multiplier.paths)
                    if (!named.insert(path).second)
                        return bad(std::string(usage) + ": " + path + " multiplied twice");
                manifest.multipliers.push_back(std::move(multiplier));
            }
        } else if (key == "mark") {
            constexpr const char* usage = "mark <label> icon=<icon> [+hostile|+neutral|+friend] [+treasure] <array, or classes [if|unless <condition>]>";
            const auto row = syntax::row(rest, syntax::Pages::Player, {"icon"}, {"hostile", "neutral", "friend", "treasure"}, why);
            const auto side = row ? syntax::markSide(*row, why) : std::nullopt;
            if (!side || row->option("icon").empty())
                return said(usage);
            MarkLine mark{*side};
            mark.label = row->label;
            mark.icon = row->option("icon");
            mark.treasure = row->flags.contains("treasure");
            if (!parseTarget(row->payload, mark))
                return bad(usage);
            manifest.marks.push_back(std::move(mark));
        } else if (key == "summon") {
            constexpr const char* usage = "summon <group> <name key> [picture=<texture>] <alias>";
            Creature creature;
            std::string after;
            if (!syntax::firstWord(rest, creature.group, after))
                return bad(usage);
            const auto row = syntax::row(after, syntax::Pages::Player, {"picture"}, {}, why);
            if (!row || row->payload.find_first_of(" '\"") != std::string::npos)
                return said(usage);
            creature.nameKey = row->label;
            creature.alias = row->payload;
            creature.picture = row->option("picture");
            manifest.creatures.push_back(std::move(creature));
        } else if (list) {
            if (rest.empty())
                return bad(key + " <value>");
            list->push_back(rest);
        } else if (pair) {
            std::string first, second;
            if (!syntax::firstWord(rest, first, second) || second.empty())
                return bad(pair->usage);
            (manifest.*(pair->field))[first] = second;
        } else if (key == "freecamera") {
            std::string getters;
            if (!syntax::firstWord(rest, manifest.freeCamera, getters) ||
                !syntax::firstWord(getters, manifest.freeCameraGetter, manifest.freeCameraState) ||
                manifest.freeCameraState.empty() || manifest.freeCameraState.find(' ') != std::string::npos)
                return bad("freecamera <method> <place getter> <state getter>");
        } else if (key == "worldmap") {
            auto map = worldMapOf(rest, manifest.worldMaps, why);
            if (!map)
                return bad(why);
            manifest.worldMaps.push_back(std::move(*map));
        } else if (key == "map") {
            std::string wrong;
            const auto setting = syntax::setting(rest, wrong);
            const std::string aspect = setting && !setting->words.empty() ? setting->words[0] : "";
            if (aspect == "pins") {
                MapPins pins;
                pins.known = syntax::listed(*setting, "known");
                pins.done = syntax::listed(*setting, "done");
                pins.placed = syntax::listed(*setting, "placed");
                const bool placed = setting->options.contains("placed");
                if (setting->words.size() != 1 || !setting->flags.empty() || setting->options.size() != (placed ? 4u : 3u) ||
                    !setting->options.contains("system") || (placed && pins.placed.size() != 2) || pins.known.empty() ||
                    pins.done.empty() || manifest.worldMaps.empty() || manifest.mapPins)
                    return bad("map pins system=<getter> known=<method>[,<method>...] done=<method>[,<method>...] "
                               "[placed=<count getter>,<area getter>], once, after the worldmap lines");
                pins.system = setting->options.at("system");
                manifest.mapPins = std::move(pins);
            } else if (aspect == "pin") {
                const auto kind = syntax::pinKind(*setting);
                if (!kind || !manifest.mapPins)
                    return bad(syntax::kPinKindUsage);
                manifest.mapPins->kinds.push_back(*kind);
            } else {
                return bad("map <pins|pin> ..." + (wrong.empty() ? std::string() : " (" + wrong + ")"));
            }
        } else if (key == "pictures") {
            if (!syntax::firstWord(rest, manifest.iconCache, manifest.iconPart) || manifest.iconPart.empty() ||
                manifest.iconPart.find(' ') != std::string::npos)
                return bad("pictures <texture cache> <part of its names>");
        } else if (key == "camera") {
            std::istringstream words(rest);
            CameraLayout& camera = manifest.camera;
            if (!(words >> camera.world >> camera.getter) || !hexWords(words, {&camera.place, &camera.angles, &camera.fov}))
                return bad("camera <world> <getter> <place> <angles> <fov>, the offsets in hexadecimal");
        } else if (key == "title") {
            // title <condition>...: each a native getter "IsActive()" or a bool property's path, "!" before it to negate
            std::istringstream words(rest);
            for (std::string word; words >> word;)
                manifest.titleConditions.push_back(word);
            const auto bare = [](const std::string& word) { return word.starts_with('!') ? word.substr(1) : word; };
            // "Getter().Getter()=Class": each step a getter with a name, a class after the "=" (objects::classThrough)
            const auto badChain = [](const std::string& word) {
                const std::size_t equal = word.find('=');
                if (equal == std::string::npos)
                    return false;
                if (equal + 1 == word.size() || word.substr(equal + 1) == "*")
                    return true;
                std::istringstream steps(word.substr(0, equal));
                bool any = false;
                for (std::string step; std::getline(steps, step, '.'); any = true)
                    if (step.size() <= 2 || !step.ends_with("()"))
                        return true;
                return !any;
            };
            if (manifest.titleConditions.empty() || std::ranges::any_of(manifest.titleConditions, [&](const std::string& word) {
                    return bare(word).empty() || bare(word) == "()" || badChain(bare(word));
                }))
                return bad("title <getter()> or <property path>, \"!\" before one to negate, all of them true at the title screen");
        } else if (key == "overlayhide") {
            if (rest.empty() || rest.find(' ') != std::string::npos)
                return bad("overlayhide <getter()> or <property path>");
            manifest.overlayHides.push_back(rest);
        } else if (key == "storage") {
            std::istringstream words(rest);
            StorageLayout& storage = manifest.storage;
            if (!hexWords(words, {&storage.member, &storage.elements, &storage.count, &storage.size}) || storage.size == 0)
                return bad("storage <member> <elements> <count> <size>, in hexadecimal");
        } else if (key == "health") {
            constexpr std::string_view kPosture = " posture="; // the last word
            HealthLayout& health = manifest.health;
            const std::size_t posture = rest.find(kPosture);
            if (posture != std::string::npos) { // "<kind>@<property>"
                const std::string_view word = std::string_view(rest).substr(posture + kPosture.size());
                const std::size_t at = std::min(word.find('@'), word.size());
                health.postureIf = word.substr(std::min(at + 1, word.size()));
                if (!readNumber(word.substr(0, at), health.posture) || health.posture < 0 || health.postureIf.empty() ||
                    health.postureIf.find(' ') != std::string::npos)
                    return bad("health ... posture=<kind>@<property>: the stat enemies lose before they give way, and the int property at 1 on those who have one");
            }
            std::istringstream words(rest.substr(0, posture));
            if (!(words >> health.manager >> health.stats >> health.kind) ||
                !hexWords(words, {&health.size, &health.current, &health.most, &health.kindAt}) || health.size == 0)
                return bad("health <manager> <stats> <kind> <size> <current> <most> <kind at> [posture=<kind>@<property>], the four before it in "
                           "hexadecimal");
        } else if (key == "items") {
            constexpr const char* usage = "items <array offset> <item size> <name offset> <quantity offset> "
                                          "[id=<offset> category=<offset> tags=<offset>], in hexadecimal";
            const auto offsets = syntax::setting(rest, why);
            if (!offsets)
                return said(usage);
            const auto layout = itemLayout(*offsets);
            if (!layout)
                return bad(usage);
            manifest.items = *layout;
        } else if (key == "inventory") {
            constexpr const char* usage = "inventory <path> [take=\"<Method>({to}, {item}, {count})\" [weight=<Method>] [quality=<Method> grades=<names> graded=<groups>] "
                                          "[leaves=<tags>] [quest=<tags>] [combat=<flag>] [full=<path>.<Method>(<arguments>) [load=<path>.<Method>() limit=<path>.<Method>() [unlimited=<switch>]]]]";
            const auto bag = syntax::setting(rest, why);
            if (!bag)
                return said(usage);
            static const std::set<std::string_view> kOptions{"take", "weight", "quality", "grades", "graded", "leaves", "quest", "combat", "full",
                                                              "load", "limit", "unlimited"};
            if (bag->words.size() != 1 || !bag->flags.empty() ||
                std::ranges::any_of(bag->options, [](const auto& option) { return !kOptions.contains(option.first); }))
                return bad(usage);
            manifest.inventory = bag->words[0];
            if (!bag->options.empty() && !(manifest.loot = lootCalls(*bag)))
                return bad(usage);
        } else if (memory::startPatchKey(key)) {
            if (std::string usage = memory::addStartPatch(key, rest, manifest.startPatches, why); !usage.empty())
                return said(std::move(usage));
        } else {
            return bad("unknown line " + key);
        }
    }
    if (error = crossLineError(manifest); !error.empty())
        return std::nullopt;
    return manifest;
}

// Shortest text that reads back as the same float ("0.125"): what the game's script parses.
std::string factorCommand(const FactorLine& line, float factor)
{
    const float value = line.divide ? line.base / factor : line.base * factor;
    return syntax::fill(line.command, {{"value", std::format("{}", value)}});
}

// A command given {on} is never split: a " / " in it is the game's (a division).
std::string toggleCommand(const std::string& command, bool on)
{
    if (command.find("{on}") != std::string::npos)
        return syntax::fill(command, {{"on", on ? "true" : "false"}});
    if (const auto parts = syntax::onOff(command))
        return on ? parts->first : parts->second;
    return command;
}

std::vector<std::string> commands(const std::string& text)
{
    constexpr std::string_view kThen = "; ";
    std::vector<std::string> out;
    // A continuation line (joined with a line break) is a command of its own: its indentation and a ";" ending the
    // line before it taken off.
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        line.erase(0, line.find_first_not_of(" \t"));
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == ';'))
            line.pop_back();
        for (std::size_t start = 0;;) {
            const std::size_t end = line.find(kThen, start);
            if (std::string one = line.substr(start, end - start); !one.empty())
                out.push_back(std::move(one));
            if (end == std::string::npos)
                break;
            start = end + kThen.size();
        }
    }
    return out;
}

bool setsState(const std::string& command)
{
    return command.find("{on}") != std::string::npos || command.find(syntax::kOnOff) != std::string::npos;
}

} // namespace xm::red3
