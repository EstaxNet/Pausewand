// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "chrome/manifest.hpp"

#include "core/read_number.hpp"

#include <algorithm>
#include <utility>

namespace xm::chrome {
namespace {

// "30.8.10/14": the hops, the health's offset, then its most's.
std::optional<HealthPath> healthOf(std::string_view text)
{
    HealthPath path;
    const std::size_t slash = text.find('/');
    if (slash == std::string_view::npos || !readNumber(text.substr(slash + 1), path.most, 16))
        return std::nullopt;
    text = text.substr(0, slash);
    for (std::size_t dot; (dot = text.find('.')) != std::string_view::npos; text = text.substr(dot + 1))
        if (!readNumber(text.substr(0, dot), path.hops.emplace_back(), 16))
            return std::nullopt;
    return readNumber(text, path.health, 16) ? std::optional(path) : std::nullopt;
}

constexpr const char* kMarkUsage = "mark <label> icon=<icon> class=<class>,... [health=<hex>.<hex>/<hex>] [+hostile] [+treasure] "
                                   "<text>[,<text>...] [unless <field>=<number>]";
std::optional<MarkLine> markOf(const std::string& rest, std::string& why)
{
    auto row = syntax::row(rest, syntax::Pages::Player, {"icon", "class", "health"}, {"hostile", "treasure"}, why);
    if (!row)
        return std::nullopt;
    MarkLine mark{row->label, row->option("icon"), row->flags.contains("hostile"), row->flags.contains("treasure")};
    if (!knownIcon(mark.icon)) {
        why = "no icon \"" + mark.icon + "\"";
        return std::nullopt;
    }
    constexpr std::string_view kUnless = " unless ";
    if (const std::size_t at = row->payload.find(kUnless); at != std::string::npos) {
        const std::string condition = row->payload.substr(at + kUnless.size());
        const std::size_t equal = condition.find('=');
        if (equal == 0 || equal == std::string::npos || !readNumber(condition.substr(equal + 1), mark.unlessValue))
            return std::nullopt;
        mark.unlessField = condition.substr(0, equal);
        row->payload.resize(at);
    }
    const auto texts = syntax::commaParts(row->payload);
    if (!texts)
        return std::nullopt;
    mark.presets.assign(texts->begin(), texts->end());
    const std::string names = row->option("class");
    const auto classes = syntax::commaParts(names);
    if (!classes)
        return std::nullopt;
    mark.classes.assign(classes->begin(), classes->end());
    if (row->options.contains("health") && !(mark.health = healthOf(row->option("health"))))
        return std::nullopt;
    return mark;
}

constexpr const char* kSummonUsage = "summon <Group> <label> <character>[;<preset>;<value>...]";
std::optional<Summon> summonOf(const std::string& rest, std::string& why)
{
    const auto row = syntax::row(rest, syntax::Pages::Player, {}, {}, why);
    Summon summon;
    if (!row || !syntax::firstWord(row->payload, summon.label, summon.character))
        return std::nullopt;
    summon.group = row->label;
    // Its name, then presets two by two: an odd number of parts.
    if (summon.character.empty() || summon.character.find(' ') != std::string::npos || std::ranges::count(summon.character, ';') % 2 != 0)
        return std::nullopt;
    return summon;
}

// "hour=SetHour day=10/14 Clock 0", in words.
std::optional<Clock> clockOf(std::vector<std::string> words)
{
    constexpr std::string_view kHour = "hour=", kDay = "day=";
    if (words.size() < 3 || !words[0].starts_with(kHour) || !words[1].starts_with(kDay))
        return std::nullopt;
    Clock clock{.setHour = words[0].substr(kHour.size())};
    const std::string_view days = std::string_view(words[1]).substr(kDay.size());
    const std::size_t slash = days.find('/');
    if (slash == std::string_view::npos || !readNumber(days.substr(0, slash), clock.day, 16) || !readNumber(days.substr(slash + 1), clock.changedDay, 16))
        return std::nullopt;
    words.erase(words.begin(), words.begin() + 2);
    const auto place = memory::placeOf(words);
    if (!place)
        return std::nullopt;
    clock.place = *place;
    return clock;
}

constexpr const char* kButtonUsage = "button [world] <label> [pick=time|weather] hour=<0-24>|weather=<name>";
std::optional<Button> buttonOf(const std::string& rest, std::string& why)
{
    // A row line has a payload; a button's is all in its options: read as a setting line, its page word first.
    const auto line = syntax::setting(rest, why);
    if (!line || !line->flags.empty())
        return std::nullopt;
    const bool world = line->words.size() == 2 && line->words.front() == "world";
    if (line->words.size() != (world ? 2u : 1u))
        return std::nullopt;
    Button button{world, line->words.back()};
    for (const auto& [name, value] : line->options) {
        float hour = 0;
        const auto weather = std::ranges::find(kWeathers, value);
        if (name == "pick" && syntax::knownPick(value))
            button.pick = value;
        else if (name == "hour" && readNumber(value, hour) && hour >= 0 && hour < kHours)
            button.hour = hour;
        else if (name == "weather" && weather != std::end(kWeathers))
            button.weather = static_cast<int>(weather - std::begin(kWeathers));
        else if (name != "weather" || value != "natural")
            return why = name + "=" + value, std::nullopt;
    }
    if (line->options.contains("hour") == line->options.contains("weather"))
        return std::nullopt;
    return button;
}

// What the lines need of each other; "" when all is there.
std::string missing(const Manifest& manifest)
{
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "chrome")
        return "game, exe and engine chrome expected";
    if (!manifest.position && (!manifest.teleport.empty() || !manifest.summoner.empty() || !manifest.marks.empty() || !manifest.buttons.empty()))
        return "teleport, summoner, mark and button lines need a position line";
    if (manifest.summoner.empty() != manifest.summons.empty())
        return "summon lines and a summoner line go together";
    if (!manifest.clock && std::ranges::any_of(manifest.buttons, [](const Button& button) { return button.hour.has_value(); }))
        return "a button's hour= needs a position hour= line";
    return "";
}

} // namespace

std::string_view characterName(std::string_view presets)
{
    constexpr std::string_view kKey = "Character;";
    const std::size_t at = presets.starts_with(kKey) ? 0 : presets.find(";Character;");
    if (at == std::string_view::npos)
        return {};
    presets.remove_prefix(at + (at ? 1 : 0) + kKey.size());
    return presets.substr(0, presets.find(';'));
}

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    Manifest manifest;
    const auto read = syntax::linesAfterHeader(text, manifest, error);
    if (!read)
        return std::nullopt;
    std::vector<std::pair<int, std::string>> named; // the bases the lines name, checked once every base is in
    for (const syntax::Line& line : *read) {
        std::string why;
        const auto bad = [&](const std::string& usage) {
            error = syntax::at(line.number, why.empty() ? usage : usage + ": " + why);
            return std::nullopt;
        };
        if (line.kind == "base") {
            auto base = memory::baseOf(line.rest, manifest.bases, why);
            if (!base)
                return bad(std::string(memory::kBaseUsage));
            manifest.bases.push_back(std::move(*base));
        } else if (line.kind == "hold") {
            std::string usage;
            auto hold = memory::holdOf(line.rest, usage, why);
            if (!hold || hold->menuOpen)
                return bad(usage);
            named.emplace_back(line.number, hold->place.base);
            manifest.holds.push_back(std::move(*hold));
        } else if (line.kind == "position") {
            const std::vector<std::string> words = syntax::wordsOf(line.rest);
            if (auto clock = clockOf(words)) {
                named.emplace_back(line.number, clock->setHour);
                named.emplace_back(line.number, clock->place.base);
                manifest.clock = std::move(clock);
            } else if (auto place = memory::placeOf(words)) {
                named.emplace_back(line.number, place->base);
                manifest.position = std::move(place);
            } else {
                return bad("position [hour=<function> day=<hex>/<hex>] <base>[+<hex>] [<hex>...]");
            }
        } else if (line.kind == "teleport" || line.kind == "summoner") {
            std::string& function = line.kind == "teleport" ? manifest.teleport : manifest.summoner;
            if (line.rest.empty() || line.rest.find(' ') != std::string::npos)
                return bad(line.kind + " <function>");
            function = line.rest;
            named.emplace_back(line.number, function);
        } else if (line.kind == "button") {
            auto button = buttonOf(line.rest, why);
            if (!button)
                return bad(kButtonUsage);
            manifest.buttons.push_back(std::move(*button));
        } else if (line.kind == "summon") {
            auto summon = summonOf(line.rest, why);
            if (!summon)
                return bad(kSummonUsage);
            manifest.summons.push_back(std::move(*summon));
        } else if (line.kind == "mark") {
            auto mark = markOf(line.rest, why);
            if (!mark)
                return bad(kMarkUsage);
            manifest.marks.push_back(std::move(*mark));
        } else {
            return bad("unknown line: " + line.kind);
        }
    }
    for (const auto& [number, name] : named)
        if (std::ranges::find(manifest.bases, name, &memory::Base::name) == manifest.bases.end()) {
            error = syntax::at(number, "no base line named " + name);
            return std::nullopt;
        }
    error = missing(manifest);
    return error.empty() ? std::optional(std::move(manifest)) : std::nullopt;
}

} // namespace xm::chrome
