// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/manifest.hpp"

#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <cmath>
#include <format>
#include <ranges>
#include <sstream>
#include <tuple>
#include <utility>

namespace xm::red4 {
namespace {

constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"addresses", &Manifest::addresses},
    {"gold", &Manifest::gold},       {"speed", &Manifest::speed},
    {"position", &Manifest::position}, {"teleport", &Manifest::teleport},
    {"fov", &Manifest::fov},         {"setfov", &Manifest::setFov},
    {"give", &Manifest::give},
    {"freecamera", &Manifest::freeCamera}, {"bindings", &Manifest::bindings}, {"fly", &Manifest::fly},
    {"facing", &Manifest::facing},   {"summonercharacter", &Manifest::summonCharacter},
    {"summoner", &Manifest::summon}, {"title", &Manifest::title},
};

// The single keys whose value is calls, checked as the rows' are.
constexpr std::string_view kCallKeys[] = {"gold",   "speed",      "position", "teleport", "fov",    "setfov",         "give",
                                          "freecamera", "summoner", "fly",      "facing", "summonercharacter",
                                          "title"};

// The keys that only work as a pair, and what the pair is for.
constexpr std::tuple<std::string Manifest::*, std::string Manifest::*, std::string_view> kPairs[] = {
    {&Manifest::position, &Manifest::teleport, "saved positions need position and teleport together"},
    {&Manifest::fov, &Manifest::setFov, "the field of view needs fov and setfov together"},
};

// The lines that start from where the character stands and faces: they need the position and facing lines.
constexpr std::pair<std::string Manifest::*, std::string_view> kFromTheCharacter[] = {
    {&Manifest::fly, "fly"}, {&Manifest::summonCharacter, "summoner character"}};

constexpr int kMinEvery = 50; // a hold's shortest period, in milliseconds: a few frames

constexpr std::string_view kAmounts = "+"; // a choice's options starting so: amounts added ("+0,50,100"), not factors
// What a choice's on calls are given: a factor's placeholders, or an amount's.
constexpr std::string_view kFactor = "factor", kBonus = "bonus", kInverse = "inverse", kInverse100 = "inverse100",
                           kAmount = "amount";
constexpr std::string_view kOfAFactor[] = {kFactor, kBonus, kInverse, kInverse100};
constexpr std::string_view kHeld = "hold"; // a choice's flag: its on calls run at every pass, as a hold's
constexpr std::string_view kEach = "each"; // an option of a hold or a held choice, and its placeholder: its calls for each word
constexpr std::string_view kLoot = "loot"; // an option of a hold with near=: a line of the Auto loot page
constexpr std::string_view kOwned = "owned"; // with loot=: the getter true when taking is stealing
constexpr std::string_view kQuest = "quest"; // with loot=: the getter true when a quest's item is in it
constexpr std::string_view kItem = "item", kCount = "count"; // {item}, {count}: an auto loot line's calls' one item, how many
constexpr std::string_view kNear = "near"; // an option of a hold: its calls for each thing that close to the character
constexpr std::string_view kItems = "items"; // a button's option: its calls run for each record of that group, {key} each one's
constexpr std::string_view kKey = "key";
constexpr std::string_view kView = "view"; // a hold's option, a choice's and an inmenu line's flag: the view out of the character's eyes
constexpr std::string_view kPlace = "place"; // a button's flag: its last call gives where the character goes

// The Player page's list or the World page's, by the row's page.
std::vector<Line>& onPage(const syntax::Row& row, std::vector<Line>& player, std::vector<Line>& world)
{
    return row.page == syntax::Page::World ? world : player;
}

// A hold's every= in milliseconds (none: 0): a whole number, kMinEvery at least.
bool periodOf(const std::string& text, int& every)
{
    every = 0;
    return text.empty() || (readNumber(text, every) && every >= kMinEvery);
}

// A switch's or a hold's calls before " / " and after it ("" when there is no " / ").
std::pair<std::string, std::string> onOff(const std::string& payload)
{
    constexpr std::string_view kOnOff = " / ";
    const std::size_t split = payload.find(kOnOff);
    if (split == std::string::npos)
        return {payload, ""};
    return {payload.substr(0, split), payload.substr(split + kOnOff.size())};
}

// A name as the scripts write one: letters, digits and _, not starting with a digit.
bool identifier(std::string_view text)
{
    if (text.empty())
        return false;
    for (const char c : text)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_'))
            return false;
    return !std::isdigit(static_cast<unsigned char>(text.front()));
}

// A record's name: identifiers joined by dots ("Items.x").
bool recordName(std::string_view text)
{
    const std::size_t dot = text.find('.');
    return dot != std::string_view::npos && identifier(text.substr(0, dot)) &&
           (identifier(text.substr(dot + 1)) || recordName(text.substr(dot + 1)));
}

// Every call of a row read; each $name it uses kept before by one of its calls (or by the row's on calls, in `known`,
// for its off calls): a mistyped name is said here rather than making a call do nothing in the game.
bool callsRead(const std::string& text, std::string& error, std::set<std::string>& known)
{
    const std::vector<std::string> all = calls(text);
    if (all.empty()) {
        error = "no call";
        return false;
    }
    for (const std::string& one : all) {
        const std::optional<Guarded> guarded = parseGuarded(one, error);
        if (!guarded)
            return false;
        for (const std::string& argument : guarded->call.arguments)
            if (argument.starts_with(kNewObject) && !identifier(argument.substr(kNewObject.size()))) {
                error = "new takes one class's name: " + argument;
                return false;
            }
        std::vector<std::string> used = guarded->call.arguments;
        used.push_back(guarded->call.receiver);
        if (guarded->condition) {
            used.insert(used.end(), guarded->condition->getter.arguments.begin(), guarded->condition->getter.arguments.end());
            used.push_back(guarded->condition->getter.receiver);
        }
        for (const std::string& name : used)
            if (name.starts_with('$') && !known.contains(name)) {
                error = name + " is not kept before it is used: " + one;
                return false;
            }
        if (!guarded->name.empty())
            known.insert(guarded->name);
    }
    return true;
}

// Option `name`'s `count` numbers ("from=-8192,-8192"); false when they are not that.
bool numbersOf(const syntax::Setting& line, const std::string& name, std::size_t count, std::vector<double>& numbers)
{
    const std::vector<std::string> texts = syntax::listed(line, name);
    numbers.clear();
    for (const std::string& text : texts) {
        double value = 0;
        if (!readNumber(text, value) || !std::isfinite(value)) // from_chars takes inf, nan
            return false;
        numbers.push_back(value);
    }
    return numbers.size() == count;
}

bool callsRead(const std::string& text, std::string& error)
{
    std::set<std::string> known;
    return callsRead(text, error, known);
}

// The names a switch's or a hold's calls keep: kept between its runs, each known to all its calls from the first (an on
// call may give back what an earlier run kept: "?S.RemoveModifier(playerid, $m); $m = ...").
std::set<std::string> keptByRow(const std::string& text)
{
    std::set<std::string> names;
    std::string unused;
    for (const std::string& one : calls(text))
        if (const std::optional<Guarded> guarded = parseGuarded(one, unused); guarded && !guarded->name.empty())
            names.insert(guarded->name);
    return names;
}

// A row's calls and its off calls (maybe none) read; a switch's or a hold's (`keptBetweenRuns`) names known to all
// its calls from the first (what an earlier run kept), a button's only in their order.
bool onOffRead(const std::string& calls, const std::string& off, bool keptBetweenRuns, std::string& why)
{
    std::set<std::string> known = keptBetweenRuns ? keptByRow(calls) : std::set<std::string>();
    return callsRead(calls, why, known) && (off.empty() || callsRead(off, why, known));
}

// The calls of a hold with near=: $each is the thing, the rest kept in their order, as a button's; no off calls.
bool eachRead(const std::string& calls, const std::string& off, std::string& why)
{
    std::set<std::string> known{std::string(kEachThing)};
    return callsRead(calls, why, known) && off.empty();
}

std::string trimmed(std::string_view text)
{
    const std::size_t first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return {};
    return std::string(text.substr(first, text.find_last_not_of(" \t") - first + 1));
}

// Names separated by commas, or one: letters, digits, _ and commas only.
bool listOfNames(std::string_view word)
{
    return std::ranges::all_of(word, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == ','; });
}

// The things a mark or a hold with near= names, "<TSQ_ query> [<Class>,...] [if <Getter>] [unless <Getter>]", read word by word
// into `things`, what follows them in `after`; false when it is not that. A getter's "()" may be written or not (REDengine 3's
// lines write none).
bool thingsNamed(std::string_view payload, Things& things, std::string& after)
{
    constexpr std::string_view kCall = "()"; // after the getter's name
    std::istringstream words{std::string(payload)};
    std::string word, classes;
    const auto next = [&] { // "" at the end
        if (!(words >> word))
            word.clear();
    };
    if (!(words >> things.query) || !things.query.starts_with("TSQ_") || !identifier(things.query))
        return false;
    next();
    if (word != "if" && word != "unless" && listOfNames(word)) {
        classes = word;
        next();
    }
    for (const auto& [condition, kept] : {std::pair{"if", &things.only}, std::pair{"unless", &things.unless}}) {
        if (word != condition)
            continue;
        next();
        *kept = word.ends_with(kCall) ? word.substr(0, word.size() - kCall.size()) : word;
        if (!identifier(*kept))
            return false;
        next();
    }
    if (std::getline(words, after, '\0'); !word.empty()) // to the end: calls may go on on continuation lines
        after = word + after;
    for (std::size_t from = 0; !classes.empty() && from <= classes.size();) {
        const std::size_t comma = std::min(classes.find(',', from), classes.size());
        const std::string name = classes.substr(from, comma - from);
        if (!identifier(name))
            return false;
        things.classes.push_back(name);
        from = comma + 1;
    }
    return true;
}

// A mark line's target, after its label and options: "pins", or things with nothing after them (a space in the classes).
bool markTarget(std::string_view payload, MarkLine& mark)
{
    if (payload == "pins")
        return mark.pins = true;
    std::string after;
    return thingsNamed(payload, mark, after) && after.empty();
}

// A hold's near= (none: true, nothing changed): the metres, then in its payload the things its calls run for, `calls` those left.
bool nearRead(const std::string& metres, std::string& calls, Line& hold)
{
    if (metres.empty())
        return true;
    std::string after;
    if (!readNumber(metres, hold.within) || !std::isfinite(hold.within) || hold.within <= 0 || !thingsNamed(calls, hold.things, after))
        return false;
    calls = after;
    return true;
}

// Whether `calls` hold the placeholder {name}.
bool uses(const std::string& calls, std::string_view name)
{
    return calls.contains(std::format("{{{}}}", name));
}

// A hold's loot=, owned= and quest= (none: true, nothing changed), once near= and its calls are read; false when they do not go
// together, or a loot= line's calls do not say which item.
bool lootRead(const syntax::Row& row, const std::string& calls, Line& hold)
{
    const std::string source = row.option(std::string(kLoot));
    hold.owned = row.option(std::string(kOwned));
    hold.quest = row.option(std::string(kQuest));
    hold.source = loot::sourceNamed(source);
    if (source.empty())
        return hold.owned.empty() && hold.quest.empty();
    return hold.source && hold.within > 0 && row.page == syntax::Page::Player && row.option("every").empty() && row.option(std::string(kEach)).empty() &&
           (hold.owned.empty() || identifier(hold.owned)) && (hold.quest.empty() || identifier(hold.quest)) && uses(calls, kItem) && uses(calls, kCount);
}

// The remove line, its options (LootRules) and its calls, into `manifest`; false and `why` when it is not that.
bool removeRead(const std::string& rest, Manifest& manifest, std::string& why)
{
    const auto line = syntax::row("remove " + rest, syntax::Pages::Player, {"quest", "graded", "value", "combat", "full", "limit"}, {}, why);
    if (!line || !callsRead(line->payload, why))
        return false;
    LootRules& loot = manifest.loot;
    for (const auto& [name, words] : {std::pair{"quest", &loot.quest}, std::pair{"graded", &loot.graded}}) {
        *words = syntax::listed(syntax::Setting{.options = line->options}, name);
        if (words->empty() && line->options.contains(name))
            return false;
    }
    for (const auto& [name, calls] : {std::pair{"value", &loot.value}, std::pair{"combat", &loot.combat}, std::pair{"full", &loot.full},
                                      std::pair{"limit", &loot.limit}}) {
        std::set<std::string> known;
        if (calls == &loot.value)
            known = {std::string(kEachThing), std::string(kEachItem)};
        if (*calls = line->option(name); !calls->empty() && !callsRead(*calls, why, known))
            return false;
    }
    manifest.remove = line->payload;
    return (loot.value.empty() || loot.value.contains(kEachItem)) && (loot.limit.empty() || !loot.full.empty());
}

// A hold's or a held choice's each= ("WeaponRight,WeaponLeft"): its calls written once for each of those words, {each} the
// word, what they keep kept apart ("$id", then "$id_2"), but `shared` (near='s $each), the same for all. False when there is
// {each} without words, or words without it.
bool repeated(const std::string& given, std::string& on, std::string& off, std::string_view shared = {})
{
    if (given.empty())
        return !uses(on, kEach) && !uses(off, kEach);
    const std::string name(kEach);
    const std::vector<std::string> words = syntax::listed(syntax::Setting{.options = {{name, given}}}, name);
    if (words.empty() || !uses(on, kEach))
        return false;
    for (std::string* calls : {&on, &off}) {
        if (calls->empty())
            continue;
        std::string all;
        for (std::size_t n = 0; n < words.size(); ++n) {
            std::string one = syntax::fill(*calls, {{std::string(kEach), words[n]}});
            const auto named = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
            for (std::size_t at = one.find('$'); n && at != std::string::npos; at = one.find('$', at)) {
                const std::size_t from = at;
                at = static_cast<std::size_t>(std::find_if_not(one.begin() + static_cast<std::ptrdiff_t>(at) + 1, one.end(), named) - one.begin());
                if (one.substr(from, at - from) != shared)
                    one.insert(at, std::format("_{}", n + 1));
            }
            all += (n ? "; " : "") + one;
        }
        *calls = std::move(all);
    }
    return true;
}

// A choice's options and its on calls: factors ("1,1.5,2": syntax::factors) with {factor}, {bonus}, {inverse} or
// {inverse100}, or amounts ("+0,50,100", the first 0) with {amount}, never the other kind's; false for anything else.
bool choiceRead(const std::string& options, Line& choice)
{
    const bool amounts = options.starts_with(kAmounts);
    const auto values = amounts ? syntax::numbers(std::string_view(options).substr(kAmounts.size())) : syntax::factors(options);
    if (!values || (amounts && values->front() != 0))
        return false;
    choice.options = *values;
    choice.amounts = amounts;
    const bool factorUsed = std::ranges::any_of(kOfAFactor, [&](std::string_view name) { return uses(choice.call, name); });
    const bool amountUsed = uses(choice.call, kAmount);
    // {bonus} is the factor less 1: a factor below 1 would take from the game's own (as a scale's offset may not).
    if (uses(choice.call, kBonus) && std::ranges::any_of(choice.options, [](float factor) { return factor < 1; }))
        return false;
    return amounts ? amountUsed && !factorUsed : factorUsed && !amountUsed;
}

} // namespace

std::string choiceCalls(const Line& choice, float value)
{
    const auto number = [](float v) { return std::format("{}", v); };
    if (choice.amounts)
        return syntax::fill(choice.call, {{std::string(kAmount), number(value)}});
    // {inverse}: a time where smaller is faster. {inverse100}: a price kept as a discount d in percent, which becomes the
    // factor f's with (d + 100/f - 100) x f. Neither divides by 0: factors are positive (syntax::factors).
    return syntax::fill(choice.call, {{std::string(kFactor), number(value)}, {std::string(kBonus), number(value - 1)},
                              {std::string(kInverse), number(1 / value)}, {std::string(kInverse100), number(100 / value)}});
}

std::string choiceName(const Line& choice, float value)
{
    return choice.amounts ? std::format("{}{}", kAmounts, value) : syntax::factorName(value);
}

// The menu's own page's choice of how far the view goes, once; false, `why` maybe saying more, when it is not one.
static bool viewFactorsRead(std::string_view words, Manifest& manifest, std::string& why)
{
    const auto row = syntax::row(words, syntax::Pages::Player, {}, {kView}, why);
    const auto factors = row && !row->flags.empty() ? syntax::factors(row->payload) : std::nullopt;
    if (!factors || manifest.viewFactors)
        return false;
    manifest.viewFactors = Line{.label = row->label, .options = *factors};
    return true;
}

// The menu's own page's hold taking the view out of the character's eyes, once; false, `why` maybe saying more, when it is
// not one.
static bool viewRead(std::string_view words, Manifest& manifest, std::string& why)
{
    const auto row = syntax::row(words, syntax::Pages::Player, {kView}, {}, why);
    std::vector<double> place;
    if (!row || manifest.view || !numbersOf({.options = row->options}, std::string(kView), 3, place) || place[0] <= 0)
        return false;
    Line line{.label = row->label};
    line.view = {static_cast<float>(place[0]), static_cast<float>(place[1]), static_cast<float>(place[2])};
    const auto [out, after] = onOff(row->payload);
    const auto [again, back] = onOff(after);
    for (const auto& [text, into] : {std::pair{out, &line.call}, std::pair{again, &line.again}, std::pair{back, &line.off}}) {
        std::set<std::string> known{"$camera"};
        if (!callsRead(text, why, known))
            return false;
        *into = text;
    }
    manifest.view = std::move(line);
    return true;
}

// An inmenu line: +view, from= or under=, then its calls; false, `why` maybe saying more, when it is none.
static bool inMenuRead(std::string rest, Manifest& manifest, std::string& why)
{
    Manifest::InMenu asked;
    std::string option, after;
    while (syntax::firstWord(rest, option, after)) {
        const bool from = option.starts_with("from="), under = option.starts_with("under=");
        double number = 0;
        if (option == "+view")
            asked.viewOnly = true;
        else if (!from && !under)
            break;
        else if (asked.from || asked.under || !readNumber(std::string_view(option).substr(option.find('=') + 1), number) || !std::isfinite(number))
            return false;
        else
            (from ? asked.from : asked.under) = number;
        rest = after;
    }
    asked.calls = rest;
    if (!callsRead(asked.calls, why))
        return false;
    manifest.inMenus.push_back(std::move(asked));
    return true;
}

// What lines say together that they cannot: "" when nothing.
std::string crossLineError(const Manifest& manifest)
{
    for (const auto& [line, key] : kFromTheCharacter)
        if (!(manifest.*line).empty() && (manifest.position.empty() || manifest.facing.empty()))
            return std::string(key) + " needs the position and facing lines (where the character stands and faces)";
    for (const auto* buttons : {&manifest.calls, &manifest.worldCalls})
        for (const Line& button : *buttons) {
            if (button.place && manifest.teleport.empty())
                return "a button with +place needs the position and teleport lines";
            const bool keyed = uses(button.call, kKey);
            const bool ofAGroup = std::ranges::contains(manifest.groups | std::views::values, button.items);
            if (button.items.empty() ? keyed : !keyed || !ofAGroup || button.place)
                return std::format("button {}: items=<a group line's group> and {{key}} in its calls go together, without +place", button.label);
        }
    for (const auto& [first, second, why] : kPairs)
        if ((manifest.*first).empty() != (manifest.*second).empty())
            return std::string(why);
    if (manifest.give.empty() != manifest.groups.empty() || (manifest.give.empty() && !manifest.remove.empty()))
        return "the Add items page needs give and group lines together, and the Inventory's remove needs them too";
    if (manifest.remove.empty() && std::ranges::any_of(manifest.holds, [](const Line& hold) { return hold.source.has_value(); }))
        return "a hold with loot= needs the give, group and remove lines: what it takes is told apart as their pages do";
    if (std::ranges::any_of(manifest.marks, &MarkLine::pins) &&
        (!manifest.mapPins || std::ranges::none_of(manifest.mapPins->kinds, &syntax::PinKind::ends)))
        return "mark ... pins needs the map pins line and a map pin line with +done";
    if (manifest.view && manifest.freeCamera.empty())
        return "a hold with view= needs the freecamera line: the camera it moves";
    if (!manifest.view && (manifest.viewFactors || std::ranges::any_of(manifest.inMenus, &Manifest::InMenu::viewOnly)))
        return "choice +view and inmenu +view go with a hold with view=";
    if (std::string wrong = memory::startPatchesError(manifest.startPatches); !wrong.empty())
        return wrong;
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "redengine4" || manifest.addresses.empty())
        return "a REDengine 4 manifest needs game, exe, engine redengine4 and addresses";
    return {};
}

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    Manifest manifest;
    const auto read = syntax::linesAfterHeader(text, manifest, error);
    if (!read)
        return std::nullopt;
    int order = 0;
    for (const syntax::Line& line : *read) {
        ++order;
        std::string key = line.kind;
        std::string rest = line.rest;
        // "summoner character <calls>": the characters' summoner, read as its inner kind (a manifest may not write it).
        if (key == "summonercharacter")
            key = "unknown:" + key;
        if (std::string aspect, after; key == "summoner" && syntax::firstWord(rest, aspect, after) && aspect == "character")
            key = "summonercharacter", rest = after;
        const auto bad = [&](std::string_view usage) {
            error = syntax::at(line.number, usage);
            return std::nullopt;
        };
        std::string why; // what the grammar refused in a row, said after the line's usage
        const auto said = [&](std::string usage) { return bad(why.empty() ? usage : usage + ": " + why); };
        std::string* const single = syntax::fieldNamed(manifest, kSingleKeys, key);
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            if (std::ranges::find(kCallKeys, key) != std::end(kCallKeys) && !callsRead(rest, why))
                return said(key + " <calls>");
            if (key == "freecamera" && !keptByRow(rest).contains("$camera")) // the module moves $camera
                return bad("freecamera <calls keeping $camera, the camera component>");
            *single = rest;
        } else if (key == "remove") {
            if (!removeRead(rest, manifest, why))
                return said("remove [quest=<tag>,...] [graded=<group>,...] [value=<call, with $item>] [combat=<calls>] [full=<calls>] <calls>");
        } else if (key == "inmenu") {
            if (!inMenuRead(rest, manifest, why))
                return said("inmenu [+view] [from=<n>|under=<n>] <calls>");
        } else if (std::string_view words = rest; (key == "hold" || key == "choice") && syntax::takeMenuPage(words)) {
            if (key == "hold" && !viewRead(words, manifest, why))
                return said("hold pausewand <label> view=<back>,<right>,<up> <calls as it goes out> / <calls again and again> / <calls as it is back>, once");
            if (key == "choice" && !viewFactorsRead(words, manifest, why))
                return said("choice pausewand <label> +view <factors 1,0.7,1.5>, once");
        } else if (key == "button" || key == "hold") {
            const bool hold = key == "hold";
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, why);
            int every = 0;
            const bool periodRead = !row || periodOf(row->option("every"), every);
            // A hold's calls for its turning off, after " / " (maybe none); a button's are all its calls.
            auto [calls, off] = row && hold ? onOff(row->payload) : std::pair{row ? row->payload : "", std::string()};
            Line made;
            const bool known = row && (hold ? syntax::onlyKnown(*row, {"every", kEach, kNear, kLoot, kOwned, kQuest}, {}, why)
                                            : syntax::onlyKnown(*row, {"pick", kItems}, {kPlace}, why));
            if (!known ||
                !periodRead || !nearRead(row->option(std::string(kNear)), calls, made) ||
                !lootRead(*row, calls, made) || !repeated(row->option(std::string(kEach)), calls, off, made.within > 0 ? kEachThing : "") ||
                !(made.within > 0 ? eachRead(calls, off, why) : onOffRead(calls, off, hold, why)))
                return said(hold ? "hold [world] <label> [every=<ms>, 50 at least] [each=<words>] <calls, with {each}> [/ <off calls>], or "
                                   "hold [world] <label> near=<metres> [every=<ms>] [each=<words>] <TSQ_ query> [<Class>,...] [if <Getter>] "
                                   "[unless <Getter>] <calls, with $each>, or "
                                   "hold <label> near=<metres> loot=<ground|bodies|plants|chests> [owned=<Getter>] [quest=<Getter>] <the same> <calls, with $each, {item} and {count}>"
                                 : "button [world] <label> [+place] [items=<group>] [pick=time|weather|season] <calls>");
            if (const std::string pick = row->option("pick"); !pick.empty() && !syntax::knownPick(pick))
                return bad(syntax::kPickUsage);
            auto& lines = hold ? onPage(*row, manifest.holds, manifest.worldHolds) : onPage(*row, manifest.calls, manifest.worldCalls);
            lines.push_back({.label = row->label, .call = calls, .off = off, .every = every, .order = order,
                             .place = row->flags.contains(std::string(kPlace)), .items = row->option(std::string(kItems)), .pick = row->option("pick"),
                             .source = made.source, .owned = std::move(made.owned), .quest = std::move(made.quest), .within = made.within, .things = std::move(made.things)});
        } else if (key == "switch") {
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, why);
            const auto [on, off] = row ? onOff(row->payload) : std::pair<std::string, std::string>();
            if (!row || !syntax::onlyKnown(*row, {}, {}, why) || off.empty() || !onOffRead(on, off, true, why))
                return said("switch [world] <label> <on calls> / <off calls>");
            onPage(*row, manifest.toggles, manifest.worldToggles).push_back({row->label, on, {}, off, 0, order});
        } else if (key == "choice") {
            // Its options, then its on calls and its off calls: checked with its first option past the game's own.
            // +hold: its on calls run at every pass while an option past the first is chosen, as a hold's (every=).
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, why);
            std::string options, payload;
            const bool split = row && syntax::firstWord(row->payload, options, payload);
            auto [on, off] = onOff(payload);
            const bool held = row && row->flags.contains(std::string(kHeld));
            int every = 0;
            const bool periodRead = row && periodOf(row->option("every"), every) && (held || every == 0);
            const std::string each = row ? row->option(std::string(kEach)) : "";
            const bool eachRead = (held || each.empty()) && repeated(each, on, off);
            Line choice{.label = row ? row->label : "", .call = on, .off = off, .every = every, .order = order, .held = held};
            if (!split || !syntax::onlyKnown(*row, {"every", kEach}, {kHeld}, why) || !periodRead || !eachRead || off.empty() || !choiceRead(options, choice) ||
                !onOffRead(choiceCalls(choice, choice.options[1]), off, true, why))
                return said("choice [world] <label> [+hold [every=<ms>, 50 at least] [each=<words>]] <factors 1,1.5,2 | amounts +0,50,100> "
                            "<on calls with {factor}, {bonus}, {inverse}, {inverse100} | {amount}> / <off calls>");
            onPage(*row, manifest.choices, manifest.worldChoices).push_back(std::move(choice));
        } else if (key == "show") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {}, {}, why);
            if (!row || !callsRead(row->payload, why))
                return said("show <label> <calls>");
            manifest.shows.push_back({row->label, row->payload, {}});
        } else if (key == "amount") {
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {"default"}, {}, why);
            if (!row || row->option("default").empty() ||
                !callsRead(row->payload, why))
                return said("amount [world] <label> default=<amount> <calls>");
            onPage(*row, manifest.amounts, manifest.worldAmounts).push_back({row->label, row->payload, row->option("default")});
        } else if (key == "summon") {
            // A tile of the Summon page: its group, its label, its calls. A group starting like a call's variable ("$q")
            // is the older summon line (the vehicles' calls, now summoner): refused rather than read as a tile.
            std::string group, row;
            const auto tile = syntax::firstWord(rest, group, row) ? syntax::row(row, syntax::Pages::Player, why) : std::nullopt;
            if (!tile || group.empty() || group.starts_with('$') || !syntax::onlyKnown(*tile, {}, {}, why) || !callsRead(tile->payload, why))
                return said("summon <group> <label> <calls>");
            manifest.summonRows.push_back({tile->label, tile->payload, {}, {}, 0, order, group});
        } else if (key == "mark") {
            constexpr const char* usage = "mark <label> icon=<icon> [+hostile|+neutral|+friend] [+treasure] <TSQ_ query> [<Class>,...] [if <Getter>] [unless <Getter>], or pins";
            const auto row = syntax::row(rest, syntax::Pages::Player, {"icon"}, {"hostile", "neutral", "friend", "treasure"}, why);
            const auto side = row ? syntax::markSide(*row, why) : std::nullopt;
            if (!side || row->option("icon").empty())
                return said(usage);
            MarkLine mark{{}, *side};
            mark.label = row->label;
            mark.icon = row->option("icon");
            mark.treasure = row->flags.contains("treasure");
            if (!markTarget(row->payload, mark))
                return bad(usage);
            manifest.marks.push_back(std::move(mark));
        } else if (key == "worldmap") {
            const auto setting = syntax::setting(rest, why);
            WorldMap map;
            std::vector<double> from, numbers[4];
            constexpr const char* kNumbers[] = {"size", "detail", "levels", "tile"};
            bool good = setting && setting->words.size() == 1 && setting->flags.empty() && setting->options.size() == 5 &&
                        numbersOf(*setting, "from", 2, from) && !manifest.worldMap;
            for (std::size_t i = 0; good && i < std::size(kNumbers); ++i)
                good = numbersOf(*setting, kNumbers[i], 1, numbers[i]) && numbers[i][0] > 0;
            constexpr int kMostTile = 1024, kMostLevels = 8; // the menu's pictures from pixels: 1024 at most each way
            // Both counts: whole numbers, 1 at least (0.5 would be a map of no level).
            const auto countUpTo = [](double value, int most) { return value >= 1 && value <= most && value == std::floor(value); };
            good = good && countUpTo(numbers[2][0], kMostLevels) && countUpTo(numbers[3][0], kMostTile);
            if (good) {
                map.label = setting->words[0], map.x = from[0], map.y = from[1];
                map.size = numbers[0][0], map.detail = numbers[1][0];
                map.levels = static_cast<int>(numbers[2][0]), map.tile = static_cast<int>(numbers[3][0]);
            }
            // Every level a whole number of tiles: the least detailed too.
            const double tiles = good ? std::ldexp(map.size * map.detail / map.tile, 1 - map.levels) : 0;
            if (!good || tiles < 1 || tiles != std::floor(tiles))
                return said("worldmap <label> from=<x>,<y> size=<metres> detail=<pixels a metre> levels=<count> tile=<pixels>, once, "
                            "each level a whole number of tiles");
            manifest.worldMap = std::move(map);
        } else if (key == "map") {
            const auto setting = syntax::setting(rest, why);
            const std::string aspect = setting && !setting->words.empty() ? setting->words[0] : "";
            const std::size_t given = setting ? setting->words.size() : 0;
            if (aspect == "mesh") {
                static const std::map<std::string, WorldMap::Part> kParts = {{"terrain", WorldMap::Part::Terrain}, {"water", WorldMap::Part::Water},
                                                                             {"edges", WorldMap::Part::Edges}, {"roads", WorldMap::Part::Roads},
                                                                             {"rails", WorldMap::Part::Rails}};
                const auto part = setting->options.find("part");
                std::vector<double> at = {0, 0};
                const bool moved = setting->options.contains("at");
                const bool turned = setting->flags.contains("turned");
                if (given != 2 || part == setting->options.end() || !kParts.contains(part->second) || setting->options.size() != (moved ? 2u : 1u) ||
                    setting->flags.size() != (turned ? 1u : 0u) || (moved && !numbersOf(*setting, "at", 2, at)) || !manifest.worldMap)
                    return said("map mesh <path> part=<terrain|water|edges|roads|rails> [at=<x>,<y>] [+turned], after the worldmap line");
                manifest.worldMap->models.push_back({setting->words[1], kParts.at(part->second), turned, static_cast<float>(at[0]), static_cast<float>(at[1])});
            } else if (aspect == "blocks") {
                std::vector<double> least, most, size;
                if (given != 2 || !setting->flags.empty() || setting->options.size() != 3 || !numbersOf(*setting, "least", 3, least) ||
                    !numbersOf(*setting, "most", 3, most) || !numbersOf(*setting, "size", 1, size) || size[0] <= 0 || !manifest.worldMap)
                    return said("map blocks <path> least=<x>,<y>,<z> most=<x>,<y>,<z> size=<metres>, after the worldmap line");
                WorldMap::Blocks blocks{setting->words[1], {}, {}, static_cast<float>(size[0])};
                std::ranges::transform(least, blocks.least.begin(), [](double v) { return static_cast<float>(v); });
                std::ranges::transform(most, blocks.most.begin(), [](double v) { return static_cast<float>(v); });
                manifest.worldMap->blocks.push_back(std::move(blocks));
            } else if (aspect == "pins") {
                MapPins pins;
                pins.journals = syntax::listed(*setting, "journal");
                if (given != 2 || !setting->flags.empty() || setting->options.size() != 1 || pins.journals.empty() || !manifest.worldMap || manifest.mapPins)
                    return said("map pins <file> journal=<file>[,<file>...], once, after the worldmap line");
                pins.file = setting->words[1];
                manifest.mapPins = std::move(pins);
            } else if (aspect == "pin") {
                const auto kind = syntax::pinKind(*setting);
                if (!kind || !manifest.mapPins)
                    return said(syntax::kPinKindUsage);
                manifest.mapPins->kinds.push_back(*kind);
            } else {
                return said("map <mesh|blocks|pins|pin> ...");
            }
        } else if (memory::startPatchKey(key)) {
            if (std::string usage = memory::addStartPatch(key, rest, manifest.startPatches, why); !usage.empty())
                return said(std::move(usage));
        } else if (key == "group") {
            std::string type, group;
            if (!syntax::firstWord(rest, type, group) || group.empty() || !(identifier(type) || recordName(type)))
                return bad("group <item type | record, Items.x> <group>");
            manifest.groups[type] = group;
        } else {
            return bad("unknown line " + key);
        }
    }
    if (error = crossLineError(manifest); !error.empty())
        return std::nullopt;
    return manifest;
}

std::optional<Call> parseCall(std::string_view text, std::string& error)
{
    const std::string call = trimmed(text);
    const std::size_t open = call.find('(');
    if (open == std::string::npos || !call.ends_with(")")) {
        error = "a call is [<receiver>.]<Function>(<arguments>): " + call;
        return std::nullopt;
    }
    Call out;
    const std::string target = trimmed(std::string_view(call).substr(0, open));
    const std::size_t dot = target.rfind('.');
    out.function = dot == std::string::npos ? target : target.substr(dot + 1);
    out.receiver = dot == std::string::npos ? "" : target.substr(0, dot);
    const bool variable = out.receiver.starts_with('$');
    if (!identifier(out.function) || (dot != std::string::npos && !identifier(variable ? out.receiver.substr(1) : out.receiver))) {
        error = "a call's receiver and function are names: " + call;
        return std::nullopt;
    }
    const std::string_view inside = std::string_view(call).substr(open + 1, call.size() - open - 2);
    if (trimmed(inside).empty())
        return out;
    std::string argument;
    bool quoted = false, wasQuoted = false;
    const auto finish = [&]() {
        std::string value = wasQuoted ? argument : trimmed(argument);
        if (!wasQuoted && value.empty())
            return false;
        out.arguments.push_back(std::move(value));
        argument.clear();
        wasQuoted = false;
        return true;
    };
    for (const char c : inside) {
        if (c == '"') {
            if (!quoted && (wasQuoted || !trimmed(argument).empty())) {
                error = "a quote inside an argument: " + call;
                return std::nullopt;
            }
            if (!quoted)
                argument.clear();
            quoted = !quoted;
            wasQuoted = true;
        } else if (c == ',' && !quoted) {
            if (!finish()) {
                error = "an empty argument: " + call;
                return std::nullopt;
            }
        } else if (quoted || !wasQuoted || c == ' ' || c == '\t') {
            if (quoted || !wasQuoted)
                argument += c;
        } else {
            error = "text after a quoted argument: " + call;
            return std::nullopt;
        }
    }
    if (quoted) {
        error = "a quote not closed: " + call;
        return std::nullopt;
    }
    if (!finish()) {
        error = "an empty argument: " + call;
        return std::nullopt;
    }
    return out;
}

std::optional<Guarded> parseGuarded(std::string_view text, std::string& error)
{
    // "$name = <call>": the name taken off first.
    // "?<call>": its false result ignored.
    if (const std::string whole = trimmed(text); whole.starts_with('?')) {
        std::optional<Guarded> rest = parseGuarded(std::string_view(whole).substr(1), error);
        if (rest)
            rest->ignoreFalse = true;
        return rest;
    }
    // Only when what comes before the first '=' (or "?=") is a $name and that '=' is no "==" (a condition's).
    if (const std::string whole = trimmed(text); whole.starts_with('$')) {
        const std::size_t equals = whole.find('=');
        const bool once = equals != std::string::npos && equals > 0 && whole[equals - 1] == '?';
        const std::string name =
            equals == std::string::npos ? "" : trimmed(std::string_view(whole).substr(0, once ? equals - 1 : equals));
        if (name.size() >= 2 && identifier(std::string_view(name).substr(1)) && whole.substr(equals, 2) != "==") {
            std::optional<Guarded> rest = parseGuarded(std::string_view(whole).substr(equals + 1), error);
            if (rest) {
                rest->name = name;
                rest->once = once;
            }
            return rest;
        }
    }
    // The condition starts at the first " if " outside quotes and parentheses.
    std::size_t split = std::string_view::npos;
    bool quoted = false;
    int depth = 0;
    for (std::size_t i = 0; i < text.size() && split == std::string_view::npos; ++i) {
        const char c = text[i];
        if (c == '"')
            quoted = !quoted;
        else if (!quoted && c == '(')
            ++depth;
        else if (!quoted && c == ')')
            --depth;
        else if (!quoted && depth == 0 && text.substr(i).starts_with(" if "))
            split = i;
    }
    Guarded out;
    const std::optional<Call> call = parseCall(text.substr(0, split), error);
    if (!call)
        return std::nullopt;
    out.call = *call;
    if (split == std::string_view::npos)
        return out;
    const std::string condition = trimmed(text.substr(split + 4));
    const std::size_t close = condition.rfind(')');
    std::istringstream rest(close == std::string::npos ? "" : condition.substr(close + 1));
    Condition parsed;
    std::string more;
    const std::optional<Call> getter = close == std::string::npos ? std::nullopt : parseCall(condition.substr(0, close + 1), error);
    constexpr std::string_view kOps[] = {"<", "<=", ">", ">=", "==", "!="};
    if (!getter || !(rest >> parsed.op >> parsed.value) || (rest >> more) || std::ranges::find(kOps, parsed.op) == std::end(kOps)) {
        error = "a condition is if <getter call> <op> <number> (op: < <= > >= == !=): " + std::string(text);
        return std::nullopt;
    }
    parsed.getter = *getter;
    out.condition = std::move(parsed);
    return out;
}

bool Condition::holds(double result) const
{
    if (op == "<")
        return result < value;
    if (op == "<=")
        return result <= value;
    if (op == ">")
        return result > value;
    if (op == ">=")
        return result >= value;
    if (op == "==")
        return result == value;
    return result != value;
}

std::vector<std::string> calls(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream lines(text); // a continuation line is a call of its own
    for (std::string line; std::getline(lines, line);) {
        bool quoted = false;
        std::string current;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '"')
                quoted = !quoted;
            if (!quoted && line[i] == ';') {
                if (std::string one = trimmed(current); !one.empty())
                    out.push_back(std::move(one));
                current.clear();
                continue;
            }
            current += line[i];
        }
        if (std::string one = trimmed(current); !one.empty())
            out.push_back(std::move(one));
    }
    return out;
}

std::uint64_t nameHash(std::string_view name)
{
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char c : name)
        h = (h ^ c) * 0x100000001B3ull;
    return h;
}

std::uint64_t tweakDbId(std::string_view name)
{
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char c : name)
        crc = table[(crc ^ c) & 0xFF] ^ (crc >> 8);
    return static_cast<std::uint64_t>(static_cast<std::uint32_t>(~crc)) | (static_cast<std::uint64_t>(name.size() & 0xFF) << 32);
}

} // namespace xm::red4
