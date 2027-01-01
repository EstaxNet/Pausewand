// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "chrome/manifest.hpp"

#include "core/read_number.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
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

// A mark line's "1C4:3" into it: how far from the script lies its item's number, the least colour.
bool readRare(const std::string& text, MarkLine& mark)
{
    std::string at, colour;
    return syntax::halves(text, at, colour) && readNumber(at, mark.item, 16) && mark.item != 0 && readNumber(colour, mark.leastColour) && mark.leastColour >= 1;
}

// A mark line's "Chest", "Chest/1C0" or "Body/2D8:byte".
std::optional<MarkClass> markClassOf(std::string_view text)
{
    const std::size_t slash = text.find('/');
    MarkClass type{std::string(text.substr(0, slash))};
    if (slash == std::string_view::npos)
        return type;
    std::string at(text.substr(slash + 1));
    constexpr std::string_view kByte = ":byte";
    type.emptyByte = at.ends_with(kByte);
    if (type.emptyByte)
        at.resize(at.size() - kByte.size());
    return !type.name.empty() && readNumber(at, type.contents, 16) && type.contents != 0 ? std::optional(type) : std::nullopt;
}

constexpr const char* kMarkUsage = "mark <label> icon=<icon> class=<class>[/<hex>[:byte]],... [health=<hex>.<hex>/<hex>] [rare=<hex>:<n>] [+hostile|+neutral|+friend] "
                                   "[+treasure] [+shown] <text>[,<text>...] [unless <field>=<number>]";
std::optional<MarkLine> markOf(const std::string& rest, std::string& why)
{
    auto row = syntax::row(rest, syntax::Pages::Player, {"icon", "class", "health", "rare"}, {"hostile", "neutral", "friend", "treasure", "shown"}, why);
    const auto side = row ? syntax::markSide(*row, why) : std::nullopt;
    if (!side)
        return std::nullopt;
    MarkLine mark{*side, row->label, row->option("icon"), row->flags.contains("treasure"), row->flags.contains("shown")};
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
    for (const std::string_view text : *classes) {
        const auto type = markClassOf(text);
        if (!type)
            return std::nullopt;
        mark.classes.push_back(*type);
    }
    if (row->options.contains("health") && !(mark.health = healthOf(row->option("health"))))
        return std::nullopt;
    if (row->options.contains("rare") && !readRare(row->option("rare"), mark))
        return std::nullopt;
    return mark;
}

constexpr const char* kSummonUsage = "summon <Group> <label> [picture=<name>] <character>[;<preset>;<value>...]";
std::optional<Summon> summonOf(const std::string& rest, std::string& why)
{
    Summon summon;
    std::string after;
    if (!syntax::firstWord(rest, summon.group, after))
        return std::nullopt;
    const auto row = syntax::row(after, syntax::Pages::Player, {"picture"}, {}, why);
    if (!row)
        return std::nullopt;
    summon.label = row->label;
    summon.picture = row->option("picture");
    summon.character = row->payload;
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

constexpr const char* kFreeCameraUsage = "freecamera <base>[+<hex>] [<hex>...] forward=<n>:<hex> back= left= right= up= down= [fast=]";
std::optional<FreeCamera> freeCameraOf(const std::string& rest, std::string& why)
{
    const auto line = syntax::setting(rest, why);
    const auto place = line && line->flags.empty() ? memory::placeOf(line->words) : std::nullopt;
    if (!place)
        return std::nullopt;
    FreeCamera camera{.list = *place};
    for (const auto& [name, value] : line->options) {
        const auto known = std::ranges::find(kCameraKeys, name);
        const std::size_t colon = value.find(':');
        if (known == std::end(kCameraKeys) || colon == std::string::npos)
            return why = name + "=" + value, std::nullopt;
        FreeCamera::Key& key = camera.keys[known - std::begin(kCameraKeys)];
        if (!readNumber(value.substr(0, colon), key.at) || !readNumber(value.substr(colon + 1), key.scan, 16) || !key.scan)
            return why = name + "=" + value, std::nullopt;
    }
    for (std::size_t i = 0; i < std::size(kCameraKeys); ++i)
        if (!camera.keys[i].scan && kCameraKeys[i] != "fast")
            return why = "no " + std::string(kCameraKeys[i]) + "=", std::nullopt;
    return camera;
}

// A line whose `wanted` options are numbers in base 16, each read into its place and taken off; its words and the options
// of `spare` it gives are left. None, `why` naming what is wrong: one of `wanted` missing, an option of neither, a flag.
struct Numbered {
    std::string_view name;
    std::size_t* into;
};
std::optional<syntax::Setting> numbered(const std::string& rest, std::initializer_list<Numbered> wanted, std::initializer_list<std::string_view> spare,
                                        std::string& why, std::string_view flag = {})
{
    auto line = syntax::setting(rest, why);
    if (!line || line->flags.size() > 1 || (line->flags.size() == 1 && *line->flags.begin() != flag))
        return std::nullopt;
    for (const Numbered& number : wanted) {
        const auto given = line->options.find(std::string(number.name));
        if (given == line->options.end() || !readNumber(given->second, *number.into, 16))
            return why = "no " + std::string(number.name) + "=<hex>", std::nullopt;
        line->options.erase(given);
    }
    for (const auto& [name, value] : line->options)
        if (std::ranges::find(spare, name) == spare.end())
            return why = name + "=" + value, std::nullopt;
    return line;
}

// Whether an offset can be a virtual function's among its object's.
bool isVirtual(std::size_t offset)
{
    return offset != 0 && offset % sizeof(void*) == 0; // the first is the destructor, or an offset forgotten
}

// How long the game's mark a text starts with is ("%COLOR(red)", "%COLOR_END"); 0 without one, a plain percent sign too.
std::size_t markLength(std::string_view text)
{
    if (!text.starts_with('%'))
        return 0;
    constexpr std::string_view kEnd = "_END"; // what follows it is the text's own, a capital letter or a parenthesis too
    const std::size_t after = std::min(text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_", 1), text.size());
    const std::string_view word = text.substr(1, after - 1);
    if (!word.empty() && !word.ends_with(kEnd) && text.substr(after).starts_with('('))
        if (const std::size_t closed = text.find(')', after); closed != std::string_view::npos)
            return closed + 1;
    const std::size_t end = word.find(kEnd);
    return end == std::string_view::npos ? 0 : 1 + end + kEnd.size();
}

constexpr const char* kAmountUsage = "amount <label> default=<n> call=<hex> [with=<n>] at=<hex> <base>[+<hex>] [<hex>...] [+gain]";
std::optional<Amount> amountOf(const std::string& rest, std::string& why)
{
    Amount amount;
    auto line = numbered(rest, {{"call", &amount.call}, {"at", &amount.at}}, {"default", "with"}, why, "gain");
    if (!line || line->words.empty() || !isVirtual(amount.call))
        return std::nullopt;
    amount.label = line->words.front();
    line->words.erase(line->words.begin());
    const auto place = memory::placeOf(line->words);
    amount.amount = line->options["default"];
    const std::string with = line->option("with");
    int first = 0;
    if (!place || !readNumber(amount.amount, first) || first <= 0 || (!with.empty() && !readNumber(with, amount.with)))
        return std::nullopt;
    amount.place = *place;
    amount.gain = !line->flags.empty();
    return amount;
}

// A catalog line's icon=: where every description keeps its picture's name, then those of some classes; false when it does not read.
bool readIcons(const std::string& value, std::vector<Catalog::Icon>& icons)
{
    const auto parts = syntax::commaParts(value);
    if (!parts)
        return false;
    for (const std::string_view part : *parts) {
        Catalog::Icon& icon = icons.emplace_back();
        std::string at(part);
        if (icons.size() > 1 && !syntax::halves(std::string(part), icon.type, at))
            return false;
        icon.ofItem = !icon.type.empty() && at.starts_with('>');
        if (!readNumber(std::string_view(at).substr(icon.ofItem ? 1 : 0), icon.at, 16))
            return false;
    }
    return !icons.empty();
}

constexpr const char* kCatalogUsage = "catalog <base>[+<hex>] [<hex>...] list=<hex> id=<hex> title=<hex> detail=<hex> rank=<hex> "
                                      "[icon=<hex>[,<class>:[>]<hex>]... icons=<pack>:<texture with {name}> [atlas=<pak>:<file>]] "
                                      "[number=<hex> [colour=<hex>] [bundle=<class>:<hex>]]";
std::optional<Catalog> catalogOf(const std::string& rest, std::string& why)
{
    Catalog catalog;
    const auto line = numbered(rest, {{"list", &catalog.list}, {"id", &catalog.id}, {"title", &catalog.title}, {"detail", &catalog.detail}, {"rank", &catalog.rank}},
                               {"icon", "icons", "atlas", "number", "colour", "bundle"}, why);
    const auto place = line ? memory::placeOf(line->words) : std::nullopt;
    if (!place)
        return std::nullopt;
    const auto given = [&](const char* name) { return line->options.contains(name); };
    if ((given("icon") || given("icons")) &&
        (!readIcons(line->option("icon"), catalog.icons) || !syntax::halves(line->option("icons"), catalog.pack, catalog.textures) ||
         !catalog.textures.contains("{name}")))
        return std::nullopt;
    if (given("atlas") && (catalog.icons.empty() || !syntax::halves(line->option("atlas"), catalog.atlasPak, catalog.atlas)))
        return why = "atlas=" + line->option("atlas"), std::nullopt;
    for (const auto& [name, into] : {std::pair{"number", &catalog.number}, {"colour", &catalog.colour}})
        if (given(name) && (!readNumber(line->option(name), *into, 16) || *into == 0))
            return why = std::string(name) + "=" + line->option(name), std::nullopt;
    if (std::string at; given("bundle") && (!syntax::halves(line->option("bundle"), catalog.bundleClass, at) || !readNumber(at, catalog.bundle, 16)))
        return std::nullopt;
    if (catalog.number == 0 && (given("colour") || given("bundle")))
        return why = "colour= and bundle= need number=", std::nullopt;
    if (catalog.number == 0 && std::ranges::contains(catalog.icons, true, &Catalog::Icon::ofItem))
        return why = "icon= with > needs number=", std::nullopt;
    catalog.place = *place;
    return catalog;
}

std::optional<Kill> killOf(const std::string& rest, std::string& why)
{
    Kill kill;
    const auto line = numbered(rest, {{"call", &kill.call}}, {}, why);
    if (!line || line->words.size() != 1 || !isVirtual(kill.call))
        return std::nullopt;
    kill.mark = line->words.front();
    return kill;
}

std::optional<Give> giveOf(const std::string& rest, std::string& why)
{
    Give give;
    const auto line = numbered(rest, {{"holder", &give.holder}}, {"remove"}, why);
    if (!line || line->words.size() != 1)
        return std::nullopt;
    give.function = line->words.front();
    give.remove = line->option("remove");
    return give;
}

constexpr const char* kCarriedUsage = "carried <base>[+<hex>] [<hex>...] sections=<hex>[><hex>],... list=<hex> item=<hex> count=<hex> [taken=<hex>[><hex>...]]";
std::optional<Carried> carriedOf(const std::string& rest, std::string& why)
{
    Carried carried;
    const auto line = numbered(rest, {{"list", &carried.list}, {"item", &carried.item}, {"count", &carried.count}}, {"sections", "taken"}, why);
    const auto place = line ? memory::placeOf(line->words) : std::nullopt;
    if (!place)
        return std::nullopt;
    carried.place = *place;
    for (const std::string& section : syntax::listed(*line, "sections")) {
        const std::size_t in = section.find('>');
        std::vector<std::size_t>& path = carried.sections.emplace_back(in == std::string::npos ? 1 : 2);
        if (!readNumber(std::string_view(section).substr(0, in), path.front(), 16) ||
            (path.size() == 2 && !readNumber(std::string_view(section).substr(in + 1), path.back(), 16)))
            return why = "sections: " + section, std::nullopt;
    }
    const std::string taken = line->option("taken");
    for (const auto step : std::views::split(taken, '>'))
        if (!readNumber(std::string_view(step.begin(), step.end()), carried.taken.emplace_back(), 16))
            return why = "taken: " + taken, std::nullopt;
    return carried.sections.empty() ? std::nullopt : std::optional(std::move(carried));
}

constexpr const char* kButtonUsage = "button [world] <label> [pick=time|weather] hour=<0-24>|weather=<name>, "
                                     "or button [world] <label> call=<hex>|call=<function> with=<n> [ask=<function>]|"
                                     "call=<function> all=<class> [done=<hex>] [open=<hex>]|forget=<hex> learnt=<hex>,<hex> skills=<hex>,<hex> "
                                     "node=<hex>,<hex> bought=<hex> kind=<hex> kinds=<n>,... <base>[+<hex>] [<hex>...]";

// A button's call=<function> with=<n> [ask=<function>]; none when they do not read.
std::optional<Order> orderOf(const syntax::Setting& line)
{
    Order order{.function = line.option("call"), .ask = line.option("ask")};
    const bool known = line.options.size() == 2 + line.options.count("ask");
    return known && !order.function.empty() && readNumber(line.option("with"), order.with) ? std::optional(order) : std::nullopt;
}

// A button's call=<function> all=<class> [done=<hex>] [open=<hex>]; none when they do not read.
std::optional<Each> eachOf(const syntax::Setting& line)
{
    Each each{.function = line.option("call"), .type = line.option("all")};
    const auto offset = [&](const char* name, std::size_t& at) { return !line.options.contains(name) || readNumber(line.option(name), at, 16); };
    const bool known = line.options.size() == 2 + line.options.count("done") + line.options.count("open");
    const bool named = !each.function.empty() && !each.type.empty();
    return known && named && offset("done", each.done) && offset("open", each.open) ? std::optional(each) : std::nullopt;
}

// A button's forget= and the options that go with it; none when they do not read.
std::optional<Forget> forgetOf(const syntax::Setting& line)
{
    Forget forget;
    const auto offset = [&](const char* name, std::size_t& at) { return readNumber(line.option(name), at, 16); };
    const auto two = [&](const char* name, std::size_t& first, std::size_t& second) {
        const std::vector<std::string> both = syntax::listed(line, name);
        return both.size() == 2 && readNumber(both[0], first, 16) && readNumber(both[1], second, 16);
    };
    for (const std::string& kind : syntax::listed(line, "kinds"))
        if (!readNumber(kind, forget.kinds.emplace_back()))
            return std::nullopt;
    constexpr std::size_t kOptions = 7; // each of them, and no other
    const bool reads = line.options.size() == kOptions && offset("forget", forget.call) && offset("bought", forget.bought) && offset("kind", forget.kind) &&
                       two("learnt", forget.learnt.holder, forget.learnt.in) && two("skills", forget.skills.holder, forget.skills.in) &&
                       two("node", forget.number, forget.how);
    return reads && isVirtual(forget.call) && !forget.kinds.empty() ? std::optional(std::move(forget)) : std::nullopt;
}

// `button` calling a function with what lies at the place, the words left on its line; none when they do not read.
std::optional<Button> callButton(const syntax::Setting& line, Button button)
{
    const auto place = memory::placeOf(line.words);
    if (!place)
        return std::nullopt;
    button.place = *place;
    bool reads = false;
    if (line.options.contains("forget"))
        reads = (button.forget = forgetOf(line)).has_value();
    else if (line.options.contains("all"))
        reads = (button.each = eachOf(line)).has_value();
    else if (line.options.contains("with"))
        reads = (button.order = orderOf(line)).has_value();
    else
        reads = line.options.size() == 1 && readNumber(line.option("call"), button.call, 16) && isVirtual(button.call);
    return reads ? std::optional(button) : std::nullopt;
}

std::optional<Button> buttonOf(const std::string& rest, std::string& why)
{
    // A row line has a payload; a button's is all in its options: read as a setting line, its page word first.
    auto line = syntax::setting(rest, why);
    if (!line || !line->flags.empty())
        return std::nullopt;
    const bool world = line->words.size() >= 2 && line->words.front() == "world";
    if (world)
        line->words.erase(line->words.begin());
    if (line->words.empty())
        return std::nullopt;
    Button button{world, line->words.front()};
    line->words.erase(line->words.begin()); // left: the place of a call
    if (line->options.contains("call") || line->options.contains("forget"))
        return callButton(*line, std::move(button));
    if (!line->words.empty())
        return std::nullopt;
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

constexpr const char* kWorldMapUsage = "worldmap <label> level=<name> tiles=<pack>:<texture with {x} and {y}> grid=<columns>x<rows> "
                                       "area=<left>,<top>,<right>,<bottom> detail=<pixels a metre> water=<height> levels=<n> tile=<pixels>, once";
std::optional<WorldMap> worldMapOf(const std::string& rest, std::string& why)
{
    const auto line = syntax::setting(rest, why);
    if (!line || line->words.size() != 1 || !line->flags.empty() || line->options.size() != 8)
        return std::nullopt;
    WorldMap map{.label = line->words.front(), .level = line->option("level")};
    const std::string grid = line->option("grid");
    const std::size_t x = grid.find('x');
    const std::vector<std::string> area = syntax::listed(*line, "area");
    double* const edges[] = {&map.left, &map.top, &map.right, &map.bottom};
    if (map.level.empty() || !syntax::halves(line->option("tiles"), map.pack, map.tiles) || !map.tiles.contains("{x}") || !map.tiles.contains("{y}") ||
        x == std::string::npos || !readNumber(std::string_view(grid).substr(0, x), map.columns) ||
        !readNumber(std::string_view(grid).substr(x + 1), map.rows) || area.size() != std::size(edges) || !readNumber(line->option("detail"), map.detail) ||
        !readNumber(line->option("water"), map.water) || !readNumber(line->option("levels"), map.levels) || !readNumber(line->option("tile"), map.tile))
        return std::nullopt;
    for (std::size_t i = 0; i < area.size(); ++i)
        if (!readNumber(area[i], *edges[i]) || !std::isfinite(*edges[i]))
            return std::nullopt;
    constexpr int kMostSquares = 64, kMostLevels = 8, kLeastTile = 64, kMostHeight = 254; // each way; a height is a byte
    constexpr double kMostPixels = 8192; // each way: drawn whole
    const auto within = [](int value, int least, int most) { return value >= least && value <= most; };
    if (!within(map.columns, 1, kMostSquares) || !within(map.rows, 1, kMostSquares) || !within(map.levels, 1, kMostLevels) || map.tile < kLeastTile ||
        !within(map.water, 0, kMostHeight) || !(map.detail > 0) || map.right == map.left || map.bottom == map.top)
        return std::nullopt;
    if (map.turned() != (map.bottom < map.top)) // seen from below
        return std::nullopt;
    if (!(map.width() * map.detail <= kMostPixels) || !(map.height() * map.detail <= kMostPixels) || map.pixelsAcross() < map.columns ||
        map.pixelsDown() < map.rows)
        return std::nullopt;
    if (map.pixelsAcross() % map.columns || map.pixelsDown() % map.rows)
        return why = "area= and detail= do not give each square of the grid whole pixels", std::nullopt;
    if (!syntax::tileFits(map.tile, std::vector<WorldMap>{}))
        return why = std::string(syntax::kTileUsage), std::nullopt;
    return map;
}

// The map lines after the worldmap's, `line` what follows the key: each false when it does not read or comes too soon.

bool readPins(const syntax::Setting& line, Manifest& manifest)
{
    MapPins pins;
    if (line.words.size() != 2 || !line.options.empty() || !line.flags.empty() || !manifest.worldMap || manifest.mapPins ||
        !syntax::halves(line.words.back(), pins.pak, pins.file))
        return false;
    manifest.mapPins = std::move(pins);
    return true;
}

bool readPinKind(syntax::Setting line, Manifest& manifest, std::string& why)
{
    double up = 0;
    const std::string given = line.option("up");
    line.options.erase("up");
    const auto kind = syntax::pinKind(line);
    if (!kind || (!given.empty() && !readNumber(given, up)) || !manifest.mapPins)
        return false;
    std::vector<int> types;
    for (const std::string& type : kind->types)
        if (!readNumber(type, types.emplace_back()))
            return why = "types=" + type, false;
    manifest.mapPins->kinds.push_back(*kind);
    manifest.mapPins->types.push_back(std::move(types));
    manifest.mapPins->up.push_back(up);
    return true;
}

bool readMarker(const syntax::Setting& line, Manifest& manifest)
{
    constexpr std::size_t kOptions = 2; // at= and shown=, both asked for
    if (line.words.size() != 2 || line.options.size() != kOptions || !line.flags.empty() || !manifest.mapPins || manifest.mapMarker)
        return false;
    std::vector<std::string> path = syntax::listed(line, "at");
    path.insert(path.begin(), line.words.back()); // the base, then its hops
    const auto place = memory::placeOf(path);
    std::uint32_t shown = 0;
    if (!place || place->hops.empty() || !readNumber(line.option("shown"), shown, 16))
        return false;
    manifest.mapMarker = MapMarker{*place, shown};
    return true;
}

bool readMapLine(const std::string& rest, Manifest& manifest, std::string& usage, std::string& why)
{
    const auto line = syntax::setting(rest, why);
    const std::string aspect = line && !line->words.empty() ? line->words.front() : "";
    if (aspect == "pin") {
        usage = std::string(syntax::kPinKindUsage) + " [up=<metres>]";
        return readPinKind(*line, manifest, why);
    }
    if (aspect == "marker") {
        usage = "map marker <base> at=<hex>[,<hex>]... shown=<hex>, once, after the map pins line";
        return readMarker(*line, manifest);
    }
    usage = "map pins <pak>:<file>, once, after the worldmap line";
    return aspect == "pins" && readPins(*line, manifest);
}

// A hold pausewand line, `rest` what follows its page, added to those before it; false, `why` or `usage` said, when it does not read.
bool readView(std::string_view rest, std::optional<ViewRow>& view, std::string& usage, std::string& why)
{
    usage = "hold pausewand <label> [call=<function> shown=<hex>] <place> <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>, all of one label, call= on one";
    const auto row = syntax::row(rest, syntax::Pages::Player, {"call", "shown"}, {}, why);
    auto value = row ? memory::heldOf(row->payload, usage) : std::nullopt;
    if (!value || (view && view->label != row->label))
        return false;
    ViewRow made = view.value_or(ViewRow{.label = row->label});
    if (const std::string call = row->option("call"), shown = row->option("shown"); !call.empty() || !shown.empty()) {
        if (call.empty() || !readNumber(shown, made.asked, 16) || !made.function.empty())
            return false;
        made.function = call;
    }
    made.values.push_back(std::move(*value));
    view = std::move(made);
    return true;
}

// What the lines need of each other; "" when all is there.
std::string missing(const Manifest& manifest)
{
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "chrome")
        return "game, exe and engine chrome expected";
    if (!manifest.position && (!manifest.teleport.empty() || !manifest.summoner.empty() || !manifest.marks.empty() || !manifest.buttons.empty() ||
                               manifest.freeCamera))
        return "teleport, summoner, mark, button and freecamera lines need a position line";
    if ((!manifest.catalog || manifest.catalog->pack.empty()) &&
        std::ranges::any_of(manifest.summons, [](const Summon& summon) { return !summon.picture.empty(); }))
        return "a summon's picture= needs the catalog line's icons=";
    if ((!manifest.overlayHides.empty() || manifest.mapMarker) && manifest.marks.empty())
        return "overlayhide and map marker lines need mark lines (the Overlay page)";
    if (manifest.mapMarker && manifest.teleport.empty())
        return "map marker needs a teleport line";
    if (manifest.summoner.empty() != manifest.summons.empty())
        return "summon lines and a summoner line go together";
    if (manifest.view && (!manifest.position || manifest.view->function.empty()))
        return "hold pausewand needs a position line, and call= on one of its lines";
    if (!manifest.clock && std::ranges::any_of(manifest.buttons, [](const Button& button) { return button.hour.has_value(); }))
        return "a button's hour= needs a position hour= line";
    if (manifest.worldMap && (!manifest.position || manifest.teleport.empty()))
        return "a worldmap line needs the position and teleport lines";
    const int items = manifest.catalog.has_value() + !manifest.groups.empty() + manifest.give.has_value();
    if ((items != 0 && items != 3) || (items == 0 && !manifest.excluded.empty()))
        return "catalog, group and give lines come together";
    if (manifest.carried.has_value() != (manifest.give && !manifest.give->remove.empty()))
        return "a carried line and a give line with remove= come together";
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.leastColour > 0; }) && !(manifest.catalog && manifest.catalog->colour))
        return "a mark's rare= needs the catalog line's colour=";
    if (manifest.mapPins && std::ranges::any_of(manifest.mapPins->kinds, &syntax::PinKind::ends) &&
        !(manifest.catalog && manifest.catalog->number && manifest.carried && !manifest.carried->taken.empty()))
        return "a map pin's +done needs the catalog line's number= and the carried line's taken=";
    if ((items || !manifest.amounts.empty()) && !manifest.position)
        return "amount and give lines need a position line";
    if (!manifest.position && std::ranges::any_of(manifest.choices, [](const memory::Multiplier& choice) { return choice.rows.has_value(); }))
        return "a choice's rows= needs a position line";
    if (manifest.kill && std::ranges::none_of(manifest.marks, [&](const MarkLine& mark) { return mark.label == manifest.kill->mark && mark.hostile && mark.health; }))
        return "kill: no +hostile mark line with a health= named " + manifest.kill->mark;
    for (const memory::Hold& a : manifest.holds) // lines of one label make one switch
        for (const memory::Hold& b : manifest.holds)
            if (a.label == b.label && a.world != b.world)
                return "hold " + a.label + ": its lines give different pages";
            else if (a.label == b.label && a.autoLoot() && !b.autoLoot()) // no switch of its own: the Auto loot page's
                return "hold " + a.label + ": a line without loot= or type= has the auto loot lines' label";
    for (const memory::Hold& a : manifest.holds)
        if (a.autoLoot() && std::ranges::none_of(manifest.holds, [](const memory::Hold& b) { return b.loot == memory::Hold::kLootOn; }))
            return "hold " + a.label + ": the auto loot's settings need its own line, loot=on";
    for (const memory::CodePatch& patch : manifest.patches) // each kind makes its own switch: two rows of one name
        if (std::ranges::contains(manifest.holds, patch.label, &memory::Hold::label))
            return "patch " + patch.label + ": a hold line has the same label";
    if (const std::string wrong = memory::patchesError(manifest.patches, manifest.bases); !wrong.empty())
        return wrong;
    return memory::multipliersDiffer(manifest.choices);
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

std::string withoutMarks(std::string_view text)
{
    std::string kept;
    while (!text.empty()) {
        const std::size_t mark = markLength(text);
        if (!mark)
            kept += text.front();
        text.remove_prefix(mark ? mark : 1);
    }
    return kept;
}

const Catalog::Icon* Catalog::iconOf(std::string_view type) const
{
    if (icons.empty())
        return nullptr;
    const auto own = std::ranges::find(icons, type, &Icon::type);
    return own != icons.end() ? &*own : &icons.front();
}

bool Group::takes(std::string_view type, std::string_view id) const
{
    return std::ranges::contains(classes, type) && (ids.empty() || std::ranges::contains(ids, id));
}

bool MarkLine::names(std::string_view objectPresets) const
{
    return std::ranges::any_of(presets, [&](const std::string& text) { return text == "*" || objectPresets.contains(text); });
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
        const auto names = [&](const std::string& base) { named.emplace_back(line.number, base); };
        if (line.kind == "base") {
            auto base = memory::baseOf(line.rest, manifest.bases, why);
            if (!base)
                return bad(std::string(memory::kBaseUsage));
            manifest.bases.push_back(std::move(*base));
        } else if (std::string_view menuRow = line.rest; line.kind == "hold" && syntax::takeMenuPage(menuRow)) {
            std::string usage;
            if (!readView(menuRow, manifest.view, usage, why))
                return bad(usage);
            names(manifest.view->values.back().place.base);
            if (!manifest.view->function.empty())
                names(manifest.view->function);
        } else if (line.kind == "hold") {
            std::string usage;
            auto hold = memory::holdOf(line.rest, usage, why);
            if (!hold || hold->menuOpen)
                return bad(usage);
            names(hold->place.base);
            manifest.holds.push_back(std::move(*hold));
        } else if (line.kind == "patch") {
            auto patch = memory::patchOf(line.rest, why);
            if (!patch || patch->menuOpen || patch->fullWidth)
                return bad(std::string(memory::kPatchUsage));
            names(patch->place.base);
            manifest.patches.push_back(std::move(*patch));
        } else if (line.kind == "choice") {
            std::string usage;
            auto choice = memory::multiplierOf(line.rest, usage, why);
            if (!choice || !choice->table.empty() || choice->events)
                return bad(usage);
            names(choice->place.base);
            manifest.choices.push_back(std::move(*choice));
        } else if (line.kind == "position") {
            const std::vector<std::string> words = syntax::wordsOf(line.rest);
            if (auto clock = clockOf(words)) {
                names(clock->setHour);
                names(clock->place.base);
                manifest.clock = std::move(clock);
            } else if (auto place = memory::placeOf(words)) {
                names(place->base);
                manifest.position = std::move(place);
            } else {
                return bad("position [hour=<function> day=<hex>/<hex>] <base>[+<hex>] [<hex>...]");
            }
        } else if (line.kind == "title") {
            manifest.title = memory::placeOf(syntax::wordsOf(line.rest));
            if (!manifest.title)
                return bad("title <base>[+<hex>] [<hex>...]");
            names(manifest.title->base);
        } else if (line.kind == "overlayhide") {
            std::vector<std::string> words = syntax::wordsOf(line.rest);
            const bool byte = !words.empty() && words.back() == "+byte";
            if (byte)
                words.pop_back();
            auto place = memory::placeOf(words);
            if (!place)
                return bad("overlayhide <base>[+<hex>] [<hex>...] [+byte]");
            names(place->base);
            manifest.overlayHides.push_back({std::move(*place), byte});
        } else if (line.kind == "teleport" || line.kind == "summoner") {
            std::string& function = line.kind == "teleport" ? manifest.teleport : manifest.summoner;
            if (line.rest.empty() || line.rest.find(' ') != std::string::npos)
                return bad(line.kind + " <function>");
            function = line.rest;
            names(function);
        } else if (line.kind == "freecamera") {
            auto camera = freeCameraOf(line.rest, why);
            if (!camera)
                return bad(kFreeCameraUsage);
            names(camera->list.base);
            manifest.freeCamera = std::move(camera);
        } else if (line.kind == "button") {
            auto button = buttonOf(line.rest, why);
            if (!button)
                return bad(kButtonUsage);
            if (!button->place.base.empty())
                names(button->place.base);
            if (button->each)
                names(button->each->function);
            if (button->order)
                names(button->order->function);
            if (button->order && !button->order->ask.empty())
                names(button->order->ask);
            manifest.buttons.push_back(std::move(*button));
        } else if (line.kind == "show") {
            std::string usage;
            auto show = memory::showOf(line.rest, usage, why);
            if (!show)
                return bad(usage);
            names(show->place.base);
            manifest.shows.push_back(std::move(*show));
        } else if (line.kind == "amount") {
            auto amount = amountOf(line.rest, why);
            if (!amount)
                return bad(kAmountUsage);
            names(amount->place.base);
            manifest.amounts.push_back(std::move(*amount));
        } else if (line.kind == "catalog") {
            auto catalog = catalogOf(line.rest, why);
            if (!catalog)
                return bad(kCatalogUsage);
            names(catalog->place.base);
            manifest.catalog = std::move(catalog);
        } else if (line.kind == "carried") {
            auto carried = manifest.carried ? std::nullopt : carriedOf(line.rest, why);
            if (!carried)
                return bad(kCarriedUsage);
            names(carried->place.base);
            manifest.carried = std::move(carried);
        } else if (line.kind == "group") {
            const auto given = syntax::setting(line.rest, why);
            const auto classes = given && given->words.size() == 2 ? syntax::commaParts(given->words[1]) : std::nullopt;
            const std::string ids = given ? given->option("ids") : "";
            const auto alone = ids.empty() ? std::nullopt : syntax::commaParts(ids);
            if (!classes || !given->flags.empty() || given->options.size() != (alone ? 1u : 0u))
                return bad("group <Group> <class>[,<class>...] [ids=<id>[,<id>...]]");
            Group group{.label = given->words[0], .classes = {classes->begin(), classes->end()}};
            if (alone)
                group.ids.assign(alone->begin(), alone->end());
            manifest.groups.push_back(std::move(group));
        } else if (line.kind == "exclude") {
            const auto parts = syntax::commaParts(line.rest);
            if (!parts)
                return bad("exclude <text>[,<text>...]");
            manifest.excluded.insert(manifest.excluded.end(), parts->begin(), parts->end());
        } else if (line.kind == "give") {
            auto give = giveOf(line.rest, why);
            if (!give)
                return bad("give <function> holder=<hex> [remove=<function>]");
            names(give->function);
            if (!give->remove.empty())
                names(give->remove);
            manifest.give = std::move(give);
        } else if (line.kind == "summon") {
            auto summon = summonOf(line.rest, why);
            if (!summon)
                return bad(kSummonUsage);
            manifest.summons.push_back(std::move(*summon));
        } else if (line.kind == "kill") {
            auto kill = killOf(line.rest, why);
            if (!kill)
                return bad("kill <mark label> call=<hex>");
            manifest.kill = std::move(kill);
        } else if (line.kind == "mark") {
            auto mark = markOf(line.rest, why);
            if (!mark)
                return bad(kMarkUsage);
            manifest.marks.push_back(std::move(*mark));
        } else if (line.kind == "worldmap") {
            auto map = manifest.worldMap ? std::nullopt : worldMapOf(line.rest, why);
            if (!map)
                return bad(kWorldMapUsage);
            manifest.worldMap = std::move(map);
        } else if (line.kind == "map") {
            std::string usage;
            const bool marked = manifest.mapMarker.has_value();
            if (!readMapLine(line.rest, manifest, usage, why))
                return bad(usage);
            if (!marked && manifest.mapMarker)
                names(manifest.mapMarker->at.base);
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
