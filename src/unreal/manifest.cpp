// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/manifest.hpp"

#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <sstream>
#include <tuple>

namespace xm {

namespace {

// A detect line's options that take one path, by their word: read and written from this one list.
constexpr std::pair<const char*, std::string ManifestDetect::*> kDetectPaths[] = {
    {"value", &ManifestDetect::valuePath},   {"title", &ManifestDetect::titlePath},   {"rarity", &ManifestDetect::rarityPath},
    {"stolen", &ManifestDetect::stolenPath}, {"locked", &ManifestDetect::lockedPath},
};

constexpr std::string_view kHeadless = "headless";     // a flag of the hold with eyes=
constexpr std::string_view kProjection = "projection"; // and one of both its forms

std::string joined(const std::vector<std::string>& words, std::string_view between)
{
    std::string text;
    for (const std::string& word : words)
        text.append(text.empty() ? "" : between).append(word);
    return text;
}

// Words as an option lists them ("A,B").
std::string withCommas(const std::vector<std::string>& words) { return joined(words, ","); }

// A label as a line writes it: quoted when it has a space, so that takeQuoted reads it back whole.
std::string labelWord(const std::string& label)
{
    return label.contains(' ') ? "\"" + label + "\"" : label;
}

// A set line's " where <field>=<names>" as written, empty without one.
std::string whereText(const ManifestSet& set)
{
    if (set.whereField.empty())
        return {};
    std::string text = " where " + set.whereField + "=";
    for (std::size_t i = 0; i < set.whereNames.size(); ++i)
        text += (i ? "," : "") + set.whereNames[i];
    return text;
}

constexpr std::string_view kBlank = " \t\n"; // between a line's words (\n: a line continued on the next one)

// The next word in quotes ("Free camera"), taken from the front of `remaining`; false if there is none.
// A line naming an object, a function, then words (summoner, unsummon); none without the first two.
std::optional<ManifestCall> callLine(const std::string& rest)
{
    std::istringstream parts(rest);
    ManifestCall call;
    if (!(parts >> call.objectClass >> call.function))
        return std::nullopt;
    for (std::string word; parts >> word;)
        call.args.push_back(word);
    return call;
}

void skipBlanks(std::string_view& remaining)
{
    remaining.remove_prefix(std::min(remaining.find_first_not_of(kBlank), remaining.size()));
}

// A quoted text taken off the front of `remaining`; false when there is none, or its quotes hold nothing.
bool takeQuoted(std::string_view& remaining, std::string& out)
{
    skipBlanks(remaining);
    if (!remaining.starts_with('"'))
        return false;
    const auto close = remaining.find('"', 1);
    if (close == std::string_view::npos)
        return false;
    out = std::string(remaining.substr(1, close - 1));
    remaining.remove_prefix(close + 1);
    return !out.empty();
}

// The label a line starts with, one word or quoted; what follows it, as words. No label: the words do not read either.
std::istringstream afterLabel(std::string_view rest, std::string& label)
{
    const bool quoted = takeQuoted(rest, label);
    std::istringstream words{std::string(rest)};
    if (!quoted)
        words >> label;
    return words;
}

// A quoted text, or the next word (up to a space or a tab), taken off the front of `remaining`; false when there is
// none, or the quotes hold nothing.
bool takeWord(std::string_view& remaining, std::string& out)
{
    skipBlanks(remaining);
    if (remaining.starts_with('"'))
        return takeQuoted(remaining, out);
    const std::size_t end = std::min(remaining.find_first_of(kBlank), remaining.size());
    out = std::string(remaining.substr(0, end));
    remaining.remove_prefix(end);
    return !out.empty();
}

// Whether a where can choose among the elements the set line's field leads through: by key, the last container is a
// map; by a field beside the last one, the path does not end on the elements themselves (numbers have no fields).
bool whereFits(const ManifestSet& set)
{
    const std::size_t map = set.field.rfind(ManifestSet::kEachValue), array = set.field.rfind(ManifestSet::kEachElement);
    const bool lastIsMap = map != std::string::npos && (array == std::string::npos || array < map);
    if (set.whereField == ManifestSet::kWhereKey)
        return lastIsMap;
    return !set.field.ends_with(ManifestSet::kEachElement) && !set.field.ends_with(ManifestSet::kEachValue);
}

// A set line's "where <field>=<name>[,<name>...]" after its value, taken off `remaining` when there: false when it is
// malformed, or given to a field that leads through no container (nothing there to choose among). A key chooses among
// the values of the last container, a map; another field, among structures beside the last field (not elements, a
// path ending on "[]" or "{}"): another where would never match.
bool takeWhere(std::string_view& remaining, ManifestSet& set)
{
    std::string_view ahead = remaining;
    std::string word, condition;
    if (!takeWord(ahead, word) || word != "where")
        return true;
    remaining = ahead;
    const std::size_t equal = takeWord(remaining, condition) ? condition.find('=') : std::string::npos;
    if (equal == std::string::npos || equal == 0 || !set.nested()) // no names after "=": refused with the names below
        return false;
    set.whereField = condition.substr(0, equal);
    if (!whereFits(set))
        return false;
    const auto names = syntax::commaParts(std::string_view(condition).substr(equal + 1));
    if (!names)
        return false; // an empty name
    set.whereNames.assign(names->begin(), names->end());
    return true;
}

// What a choice or a literal line's factors come after, in the place of its value.
constexpr std::string_view kFactorsPrefix = "factors=";

// A literal line's value into it, its other words read: none (a variable's name, `with` saying which), true, false, a
// finite number that fits a float (one out of range is refused, not 0), or factors=<factors>.
bool literalValue(const std::string& value, ManifestLiteral& literal)
{
    if (value.starts_with(kFactorsPrefix)) {
        const auto factors = syntax::factorsDownToZero(std::string_view(value).substr(kFactorsPrefix.size()));
        literal.factors = factors.value_or(std::vector<float>{});
        return factors.has_value();
    }
    if ((literal.unnames = value == ManifestLiteral::kNone))
        return literal.lets() && !literal.with.empty();
    literal.value = value == "true";
    float given = 0;
    if (readNumber(value, given) && std::isfinite(given)) {
        literal.number = given;
        return true;
    }
    return value == "true" || value == "false";
}

// A name and the row of its picture when that is another: "Wolf" ("Wolf", "") or "Wolf=WolfPicture"; none when a side is
// empty.
std::optional<std::pair<std::string, std::string>> nameAndPicture(const std::string& word)
{
    const std::size_t equal = word.find('=');
    if (word.empty() || equal == 0 || equal + 1 == word.size())
        return std::nullopt;
    return std::pair(word.substr(0, equal), equal == std::string::npos ? std::string() : word.substr(equal + 1));
}

// What a summon line has after its path: an optional title in quotes, then optionally "row <name>", nothing else.
bool summonOptions(std::string_view remaining, ManifestSummon& summon)
{
    takeQuoted(remaining, summon.title);
    std::istringstream parts{std::string(remaining)};
    std::string word, extra;
    if (!(parts >> word))
        return remaining.find('"') == std::string_view::npos; // an empty or unclosed quote is no title
    std::string row;
    if (word != "row" || !(parts >> row) || parts >> extra)
        return false;
    const auto named = nameAndPicture(row);
    if (named)
        std::tie(summon.row, summon.picture) = *named;
    return named.has_value();
}

constexpr std::int32_t kPointer = 8, kInt = 4, kHalf = 2; // bytes
constexpr std::int32_t kLargestOffset = 0x10000;          // past any class's size: a written offset beyond is a mistake
constexpr std::int32_t kLargestEntry = 1024;              // bytes, of a table's or a list's in the game's memory: more is a misread

// Hex offsets written "0x110", from words[first] on: false if one is not, or is out of reach.
bool parseOffsets(const std::vector<std::string>& words, std::size_t first, std::vector<std::int32_t>& offsets)
{
    offsets.clear();
    for (std::size_t i = first; i < words.size(); ++i) {
        std::int32_t offset = -1;
        const std::string& word = words[i];
        if (!word.starts_with("0x") || !readNumber(std::string_view(word).substr(2), offset, 16) || offset < 0 || offset > kLargestOffset)
            return false;
        offsets.push_back(offset);
    }
    return true;
}

// Whole numbers 0 to 255 separated by commas ("37,38"); none if one is not.
std::optional<std::vector<int>> byteList(std::string_view text)
{
    std::vector<int> values;
    while (true) {
        const std::size_t comma = std::min(text.find(','), text.size());
        int value = -1;
        if (!readNumber(text.substr(0, comma), value) || value < 0 || value > std::numeric_limits<std::uint8_t>::max())
            return std::nullopt;
        values.push_back(value);
        if (comma == text.size())
            return values;
        text.remove_prefix(comma + 1);
    }
}

// A function's name, or a table's or a column's that may go into a query: letters, digits and _ only.
bool plainName(const std::string& name)
{
    return !name.empty() && std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

// A map pins line's words (as its inner line) into the map's; false when one is missing or wrong.
bool parseMapPins(const std::string& rest, ManifestWorldMap& map)
{
    const std::vector<std::string> w = syntax::wordsOf(rest);
    constexpr std::size_t kWithState = 5; // the database, class, function, done=, known=
    constexpr std::size_t kWithSave = 7;  // the database, the save's property, its table, class, functions, done=, known=
    if (!w.empty() && (w.size() == 1 || w.size() == kWithState || w.size() == kWithSave) && w[0].starts_with(ManifestWorldMap::kDatabase) &&
        w[0].size() > ManifestWorldMap::kDatabase.size()) {
        if (w.size() > 1) {
            if (!w[w.size() - 2].starts_with("done=") || !w.back().starts_with("known="))
                return false;
            const auto done = byteList(std::string_view(w[w.size() - 2]).substr(std::string_view("done=").size()));
            const auto known = byteList(std::string_view(w.back()).substr(std::string_view("known=").size()));
            if (!done || done->size() != 1 || !known)
                return false;
            map.pinsDone = done->front(), map.pinsKnown = *known;
        }
        if (w.size() == kWithState)
            map.pinsClass = w[1], map.pinsStateFunction = w[2];
        if (w.size() == kWithSave) {
            map.pinsSaveImage = w[1], map.pinsSaveTable = w[2], map.pinsSlotsClass = w[3];
            for (const auto function : std::views::split(w[4], ','))
                map.pinsSlotsFunctions.emplace_back(std::string_view(function));
            if (!plainName(map.pinsSaveTable) || std::ranges::contains(map.pinsSlotsFunctions, std::string()))
                return false;
        }
        map.pinsTable = w[0];
        return true;
    }
    constexpr std::size_t kWords = 9; // table, place, type, class@map/stride, library, two functions, done=, known=
    if (w.size() != kWords || !w[0].starts_with('/') || !w[7].starts_with("done=") || !w[8].starts_with("known="))
        return false;
    const std::size_t at = w[3].find('@'), slash = w[3].find('/');
    if (at == std::string::npos || at == 0 || slash == std::string::npos || slash < at)
        return false;
    std::vector<std::int32_t> offsets;
    const auto done = byteList(std::string_view(w[7]).substr(5));
    const auto known = byteList(std::string_view(w[8]).substr(6));
    int stride = 0;
    const std::string strideText = w[3].substr(slash + 1);
    if (!parseOffsets({w[3].substr(at + 1, slash - at - 1)}, 0, offsets) || !readNumber(strideText, stride) ||
        stride < 8 || stride > 1024 || !done || done->size() != 1 || !known)
        return false;
    map.pinsTable = w[0], map.pinsPlace = w[1], map.pinsType = w[2], map.pinsClass = w[3].substr(0, at);
    map.pinsMap = offsets.front(), map.pinsStride = stride;
    map.pinsLibrary = w[4], map.pinsPlaceFunction = w[5], map.pinsStateFunction = w[6];
    map.pinsDone = done->front(), map.pinsKnown = *known;
    return true;
}

// A map pin line's tables of a database: "Table[:<prefix>][?<column>]", comma-separated; empty when one is wrong.
std::vector<ManifestWorldMap::PinTable> pinTables(std::string_view text)
{
    std::vector<ManifestWorldMap::PinTable> tables;
    for (std::size_t start = 0; start <= text.size();) {
        const std::size_t end = std::min(text.find(',', start), text.size());
        std::string_view one = text.substr(start, end - start);
        ManifestWorldMap::PinTable table;
        if (const std::size_t mark = one.find('?'); mark != std::string_view::npos)
            table.column = one.substr(mark + 1), one = one.substr(0, mark);
        if (const std::size_t colon = one.find(':'); colon != std::string_view::npos)
            table.prefix = one.substr(colon + 1), one = one.substr(0, colon);
        table.table = one;
        if (!plainName(table.table) || !(table.column.empty() || plainName(table.column)))
            return {};
        tables.push_back(std::move(table));
        start = end + 1;
    }
    return tables;
}

std::string pinTablesText(const std::vector<ManifestWorldMap::PinTable>& tables)
{
    std::string text;
    for (const auto& [table, prefix, column] : tables)
        text += (text.empty() ? "" : ",") + table + (prefix.empty() ? "" : ":" + prefix) + (column.empty() ? "" : "?" + column);
    return text;
}

// Whether `text` is an id of `digits` hexadecimal digits (a file chunk's, a spawn's).
bool hexId(std::string_view text, std::size_t digits)
{
    return text.size() == digits && std::ranges::all_of(text, [](unsigned char c) { return std::isxdigit(c) != 0; });
}

// A worldmap line's words after its kind, over what is said of every map; none when one is missing or wrong.
std::optional<ManifestWorldMap> worldMapOf(const std::string& rest, const ManifestWorldMap& every)
{
    std::string label, after;
    syntax::firstWord(rest, label, after);
    std::vector<std::string> words = syntax::wordsOf(after);
    words.insert(words.begin(), label);
    ManifestWorldMap map = every;
    map.label = label;
    if (const auto floors = syntax::takeOption(words, "floors"))
        for (const auto part : std::views::split(std::string_view(*floors), ',')) {
            double height = 0;
            if (!readNumber(std::string_view(part), height) || (!map.floors.empty() && height <= map.floors.back()))
                return std::nullopt;
            map.floors.push_back(height);
        }
    if (const auto world = syntax::takeOption(words, "world")) {
        if (world->empty())
            return std::nullopt;
        map.world = *world;
    }
    if (const auto heights = syntax::takeOption(words, "heights")) {
        const auto ends = syntax::commaParts(*heights);
        if (!ends || ends->size() != 2 || !readNumber(ends->front(), map.lowest) || !readNumber(ends->back(), map.highest) || map.lowest >= map.highest)
            return std::nullopt;
    }
    constexpr std::size_t kLeastWords = 9; // the label, six options, the path, an offset
    const bool ofChunk = words.size() >= kLeastWords - 1 && words[kLeastWords - 2].starts_with(ManifestWorldMap::kChunk);
    if (ofChunk ? words.size() != kLeastWords - 1 : words.size() < kLeastWords) // a chunk takes no offset
        return std::nullopt;
    const auto option = [&](std::size_t k, std::string_view key) -> std::optional<std::string> {
        return words[k].starts_with(key) ? std::optional(words[k].substr(key.size())) : std::nullopt;
    };
    const auto axis = [](const std::string& text, char& name, int& sign) {
        constexpr std::size_t kAxisLength = 2; // "+Y"
        if (text.size() != kAxisLength || (text[0] != '+' && text[0] != '-') || (text[1] != 'X' && text[1] != 'Y'))
            return false;
        sign = text[0] == '+' ? 1 : -1;
        name = text[1];
        return true;
    };
    const auto grid = option(1, "grid="), tile = option(2, "tile="), right = option(3, "right="), up = option(4, "up=");
    const auto origin = option(5, "origin="), scale = option(6, "scale=");
    const std::size_t x = grid ? grid->find('x') : std::string::npos, comma = origin ? origin->find(',') : std::string::npos;
    if (x == std::string::npos || comma == std::string::npos || !tile || !right || !up || !scale ||
        !readNumber(std::string_view(*grid).substr(0, x), map.columns) || !readNumber(std::string_view(*grid).substr(x + 1), map.rows) ||
        !readNumber(*tile, map.tile) || !axis(*right, map.rightAxis, map.rightSign) || !axis(*up, map.upAxis, map.upSign) ||
        map.rightAxis == map.upAxis || !readNumber(std::string_view(*origin).substr(0, comma), map.left) ||
        !readNumber(std::string_view(*origin).substr(comma + 1), map.bottom) || !readNumber(*scale, map.scale) || map.columns <= 0 ||
        map.rows <= 0 || map.tile <= 0 || map.scale <= 0 || (!ofChunk && !parseOffsets(words, kLeastWords - 1, map.offsets)))
        return std::nullopt;
    map.path = words[kLeastWords - 2];
    if (map.path.contains(ManifestWorldMap::kFloor) == map.floors.empty() || (ofChunk && !map.floors.empty()))
        return std::nullopt; // floors and no picture each, or the other way round
    const std::string_view id = ofChunk ? std::string_view(map.path).substr(ManifestWorldMap::kChunk.size()) : std::string_view();
    if (ofChunk && (!hexId(id, ManifestWorldMap::kChunkDigits) || map.tile % ManifestWorldMap::kChunkTile != 0))
        return std::nullopt;
    return map;
}

std::string offsetsText(const std::vector<std::int32_t>& offsets)
{
    std::string text;
    for (const std::int32_t offset : offsets)
        text += std::format(" 0x{:X}", offset);
    return text;
}

bool inventoryKey(const std::string& key)
{
    static constexpr const char* kKeys[] = {"inventory", "itemdefinition", "itemcount", "catalog", "exclude", "items", "create", "handle",
                                            "locked", "gold", "give", "remove", "consume", "rows", "slots", "icon", "carried", "section", "unique"};
    return std::ranges::find(kKeys, key) != std::end(kKeys);
}

// The words an inventory line takes, at least, and whether exactly that many. A call names its function, after a class
// for the ones not called on the owner; a section's carried and icon lines name one thing.
std::pair<std::size_t, bool> inventoryWords(const std::string& key, bool ofSection, bool isCall, bool hasClass)
{
    if (key == "items")
        return {4, true};
    if (key == "catalog")
        return {3, false};
    if (key == "carried")
        return {ofSection ? 1 : 3, true};
    if (key == "unique")
        return {2, false};
    if (key == "icon")
        return {ofSection ? 1 : 2, false};
    if (key == "exclude")
        return {1, true};
    if (key == "inventory" || key == "slots")
        return {1, false};
    if (isCall)
        return {hasClass ? 2 : 1, false};
    return {2, true};
}

// The listed model's ids: what follows "catalog +kind": <kind> <id>[:<texts' id>][=<picture's row>],... Lines of one kind
// add up.
bool parseKind(std::string_view remaining, int number, ManifestInventory& inventory, std::string& error)
{
    ManifestKind kind;
    std::string list, extra;
    bool good = inventory.listed() && takeWord(remaining, kind.category) && takeWord(remaining, list) && !takeWord(remaining, extra);
    for (const auto part : std::views::split(list, ',')) {
        const auto item = nameAndPicture(std::string(std::string_view(part)));
        good = good && item.has_value();
        if (!good)
            break;
        const std::size_t colon = item->first.find(':');
        const std::string id = item->first.substr(0, colon);
        const std::string textsOf = colon == std::string::npos ? "" : item->first.substr(colon + 1);
        good = !id.empty() && (colon == std::string::npos || !textsOf.empty()) && !textsOf.contains(':');
        kind.items.push_back({id, item->second.empty() ? id : item->second, textsOf});
    }
    if (!good) {
        error = std::format("line {}: catalog +kind <kind> <id>[:<texts' id>][=<picture's row>],..., after a catalog line with title=", number);
        return false;
    }
    inventory.kinds.push_back(std::move(kind));
    return true;
}

// A listed catalog's detail line, after its label: <id>=<number>,... into `values`; false when it is not one, or gives an
// item twice.
bool parseDetailValues(std::string_view list, std::map<std::string, double>& values)
{
    for (const auto part : std::views::split(list, ',')) {
        const std::string_view item(part);
        const std::size_t equal = item.find('=');
        double value = 0;
        if (equal == std::string_view::npos || equal == 0 || !readNumber(item.substr(equal + 1), value) || !std::isfinite(value) ||
            !values.emplace(item.substr(0, equal), value).second)
            return false;
    }
    return true;
}

// A listed catalog's detail line (its one word the items' numbers), added to its label's; false when it is not one, or
// the label's other line reads a field.
bool addListedDetail(const ManifestDetail& line, ManifestInventory& inventory)
{
    if (!inventory.listed() || line.fields.size() != 1)
        return false;
    auto same = std::ranges::find(inventory.details, line.label, &ManifestDetail::label);
    if (same == inventory.details.end())
        same = inventory.details.insert(same, ManifestDetail{line.label, {}, {}});
    return same->fields.empty() && parseDetailValues(line.fields.front(), same->values);
}

// A listed model's catalog line: <row structure of the pictures, or -> - title=<class>.<function> or
// title=<namespace>:<key with {}> [describe=<suffix, or a key with {}>] [pictures=<path>]. Without a row structure, the
// pictures are given by path. Several keys, separated by |: an item without a text under one takes the next one's.
bool parseListed(const std::vector<std::string>& words, int number, ManifestInventory& inventory, std::string& error)
{
    std::string title, described, pictures;
    bool good = words[1] == "-";
    for (std::size_t i = 2; good && i < words.size(); ++i) {
        // Each option once, with a value.
        const auto take = [&](std::string_view name, std::string& into) {
            if (!words[i].starts_with(name) || !into.empty())
                return false;
            into = words[i].substr(name.size());
            return !into.empty();
        };
        good = take("title=", title) || take("describe=", described) || take("pictures=", pictures);
    }
    const std::size_t colon = title.find(':'), dot = title.find('.');
    const bool keyed = colon != std::string::npos;
    const auto eachKeyed = [](std::string_view keys) {
        return !keys.empty() && std::ranges::all_of(std::views::split(keys, '|'), [](auto key) { return std::string_view(key).contains("{}"); });
    };
    good = good && (keyed ? colon > 0 && eachKeyed(std::string_view(title).substr(colon + 1))
                          : dot != std::string::npos && dot > 0 && dot + 1 < title.size()) &&
           (!keyed || described.empty() || eachKeyed(described)) && (words[0] != "-" || !pictures.empty());
    if (!good) {
        error = std::format("line {}: catalog <row structure, or -> - title=<class>.<function> or title=<namespace>:<key with {{}}> "
                            "[describe=<suffix or key>] [pictures=<path>] (pictures= without a row structure)", number);
        return false;
    }
    inventory.catalogClass = words[0], inventory.tagField = words[1];
    if (keyed)
        inventory.titleSpace = title.substr(0, colon), inventory.titleKey = title.substr(colon + 1);
    else
        inventory.titled = {title.substr(0, dot), title.substr(dot + 1), {}};
    inventory.describeSuffix = described;
    inventory.picturesPath = pictures;
    return true;
}

// An inventory line ("inventory", "catalog", "create"...) into `inventory`; false and `error` set if it is malformed.
bool parseInventoryLine(const std::string& key, const std::string& rest, int number, ManifestInventory& whole, std::string& error)
{
    if (key == "catalog" && rest.starts_with("+kind "))
        return parseKind(std::string_view(rest).substr(6), number, whole, error);
    std::istringstream parts(rest);
    std::vector<std::string> w;
    for (std::string word; parts >> word;)
        w.push_back(word);
    if (key == "section") {
        if (!w.empty() || !whole.names()) {
            error = std::format("line {}: section takes no words, after a names model's carried line", number);
            return false;
        }
        whole.sections.emplace_back();
        return true;
    }
    if (key == "unique" && !whole.names()) {
        error = std::format("line {}: unique is for items by name (after a carried line)", number);
        return false;
    }
    // After a section line, its own lines; the others stay the inventory's.
    const bool ofSection = !whole.sections.empty() &&
                           (key == "catalog" || key == "icon" || key == "give" || key == "remove" || key == "carried" ||
                            key == "unique");
    ManifestInventory& inventory = ofSection ? whole.sections.back() : whole;
    // Words each line takes: a call names its function, after a class for the ones not called on the owner.
    const bool hasClass = key == "create" || key == "handle" || key == "locked" || key == "gold";
    const bool isCall = hasClass || key == "give" || key == "remove" || key == "consume";
    if (key == "carried" && inventory.listed()) { // a call giving how many of an id are carried
        if (w.size() < 3) {
            error = std::format("line {}: carried <class> <function> <arguments>, {{tag}} or {{id}} among them", number);
            return false;
        }
        inventory.counted = {w[0], w[1], {w.begin() + 2, w.end()}};
        return true;
    }
    const auto [needed, exact] = inventoryWords(key, ofSection, isCall, hasClass);
    if (w.size() < needed || (exact && w.size() != needed) || (key == "inventory" && w.size() > 2) || (key == "catalog" && w.size() > 5)) {
        error = key == "inventory" ? std::format("line {}: inventory takes 1 or 2 words", number)
                : key == "catalog"   ? std::format("line {}: catalog takes 3 to 5 words", number)
                                     : std::format("line {}: {} takes {}{} words", number, key, exact ? "" : "at least ", needed);
        return false;
    }
    if (key == "catalog" && !ofSection && w[2].starts_with("title="))
        return parseListed(w, number, inventory, error);
    if (key == "inventory") {
        inventory.owner = w[0];
        inventory.array = w.size() > 1 ? w[1] : "";
    } else if (key == "items") {
        int* numbers[] = {&inventory.itemSize, &inventory.itemDefinitionOffset, &inventory.itemCountOffset};
        inventory.itemsFunction = w[0];
        for (int i = 0; i < 3; ++i) {
            if (!readNumber(w[i + 1], *numbers[i]) || *numbers[i] < 0) {
                error = std::format("line {}: items <function> <entry size> <definition offset> <quantity offset>", number);
                return false;
            }
        }
    } else if (key == "rows") {
        inventory.rowDefinition = w[0], inventory.rowCount = w[1];
    } else if (key == "slots") {
        inventory.slots = w;
    } else if (key == "carried" && ofSection) {
        inventory.carriedFunction = w[0];
    } else if (key == "carried") {
        inventory.carriedClass = w[0], inventory.carriedId = w[1], inventory.carriedCount = w[2];
    } else if (key == "icon") {
        inventory.iconField = w[0];
        if (!ofSection && !parseOffsets(w, 1, inventory.iconPath)) {
            error = std::format("line {}: icon <field> <hex offsets 0x...>", number);
            return false;
        }
    } else if (key == "itemdefinition")
        inventory.definitionClass = w[0], inventory.definitionField = w[1];
    else if (key == "itemcount")
        inventory.countClass = w[0], inventory.countField = w[1];
    else if (key == "catalog")
        inventory.catalogClass = w[0], inventory.tagField = w[1], inventory.titleField = w[2],
        inventory.descriptionField = w.size() > 3 ? w[3] : "", inventory.categoryField = w.size() > 4 ? w[4] : "";
    else if (key == "exclude")
        inventory.excluded.push_back(w[0]);
    else if (key == "unique")
        inventory.unique.emplace_back(w[0], std::vector<std::string>(w.begin() + 1, w.end()));
    else if (hasClass)
        (key == "create" ? inventory.create : key == "handle" ? inventory.handle : key == "locked" ? inventory.locked : inventory.gold) =
            {w[0], w[1], {w.begin() + 2, w.end()}};
    else
        (key == "give" ? inventory.give : key == "remove" ? inventory.remove : inventory.consume) = {{}, w[0], {w.begin() + 1, w.end()}};    return true;
}

// unavailable "<label>" "<reason>" <class> <function or field>; nullopt and `error` set if malformed.
std::optional<ManifestCondition> parseCondition(const std::string& rest, int number, std::string& error)
{
    ManifestCondition condition;
    std::string_view remaining = rest;
    std::istringstream parts;
    if (takeQuoted(remaining, condition.label) && takeQuoted(remaining, condition.reason))
        parts.str(std::string(remaining));
    if (!(parts >> condition.objectClass >> condition.function)) {
        error = std::format("line {}: unavailable \"<label>\" \"<reason>\" <class> <function or field>", number);
        return std::nullopt;
    }
    return condition;
}

// show <label> <class> <function>, button <label> <class> <function> [args]; nullopt and `error` set if malformed.
std::optional<ManifestCommand> parseCommand(const std::string& key, const std::string& rest, int number, std::string& error)
{
    ManifestCommand command;
    std::string_view remaining = rest;
    if (remaining.starts_with('"')) {
        const auto close = remaining.find('"', 1);
        if (close == std::string_view::npos) {
            error = std::format("line {}: {} \"<label>\" <class> <function>", number, key);
            return std::nullopt;
        }
        command.label = std::string(remaining.substr(1, close - 1));
        remaining.remove_prefix(close + 1);
    }
    std::istringstream parts{std::string(remaining)};
    if (command.label.empty())
        parts >> command.label;
    if (!(parts >> command.objectClass >> command.function) || command.label.empty()) {
        error = std::format("line {}: {} <label> <class> <function>{}", number, key, key == "button" ? " [arguments]" : "");
        return std::nullopt;
    }
    for (std::string arg; parts >> arg;)
        command.args.push_back(arg);
    if (key == "show" && !command.args.empty()) {
        error = std::format("line {}: show takes no arguments", number);
        return std::nullopt;
    }
    return command;
}

// Whether 1 (the game's own) lies in [lowest, highest] and is whole steps from either end: its factors (from
// the lowest by step) hold 1.
bool oneInSteps(double lowest, double highest, double step)
{
    constexpr double kRounding = 1e-6; // of a step: what decimal steps (0.1) leave of a whole count
    const auto whole = [&](double span) { return std::abs(span / step - std::round(span / step)) < kRounding; };
    return step > 0 && lowest <= 1 && highest >= 1 && whole(1 - lowest) && whole(highest - 1);
}

// Whether a range shown as a choice of its factors has at most syntax::kMostFactors of them.
bool fewFactors(double lowest, double highest, double step)
{
    return syntax::rangeCount(lowest, highest, step) <= static_cast<double>(syntax::kMostFactors);
}

// weights <label> <owner> <path> tilt <lowest> <highest> <step> | unlock <key>=<chance>...; nullopt and `error` set if
// malformed.
std::optional<ManifestWeights> parseWeights(const std::string& rest, int number, std::string& error)
{
    std::string_view remaining = rest;
    ManifestWeights weights;
    weights.whole = takeQuoted(remaining, weights.label);
    std::istringstream parts{std::string(remaining)};
    std::string mode;
    const auto bad = [&](std::string_view why) {
        error = std::format("line {}: weights <label> <owner> <path> tilt <lowest> <highest> <step> | unlock <key>=<chance>...: {}", number, why);
        return std::nullopt;
    };
    if (!(weights.whole || parts >> weights.label) || !(parts >> weights.owner >> weights.path >> mode))
        return bad("a word missing");
    if (mode == "tilt") {
        weights.tilt = true;
        if (!(parts >> weights.lowest >> weights.highest >> weights.step) || !oneInSteps(weights.lowest, weights.highest, weights.step))
            return bad("1 within its range, whole steps from either end");
        if (!fewFactors(weights.lowest, weights.highest, weights.step))
            return bad(std::format("at most {} factors", syntax::kMostFactors));
    } else if (mode == "unlock") {
        for (std::string word; parts >> word;) {
            const std::size_t equal = word.find('=');
            int seedKey = -1;
            double chance = -1;
            const char* end = word.data() + word.size();
            if (equal == std::string::npos || std::from_chars(word.data(), word.data() + equal, seedKey).ptr != word.data() + equal ||
                std::from_chars(word.data() + equal + 1, end, chance).ptr != end || seedKey < 0 || chance < 0 || chance > 1)
                return bad(word);
            if (std::ranges::any_of(weights.seeds, [&](const auto& seed) { return seed.first == seedKey; }))
                return bad(std::format("key {} given twice", seedKey));
            weights.seeds.emplace_back(seedKey, chance);
        }
        if (weights.seeds.empty())
            return bad("no chance given");
    } else {
        return bad("tilt or unlock, not " + mode);
    }
    if (std::string more; parts >> more)
        return bad("more than expected: " + more);
    return weights;
}

// hold <label> <owner class> <field> <kind> [max field | =number]; nullopt and `error` set if malformed.

constexpr std::string_view kKinds[] = {"float", "int32", "gas", "flag"}; // a value's, in ValueKind's order

// What hold and scale lines start with: the label (one word, or a quoted phrase that is the switch's whole text), the
// owner, the field and the kind; `parts` left at what follows.
bool readValueHead(const std::string& rest, ManifestValue& value, std::string& kind, std::istringstream& parts)
{
    std::string_view remaining = rest;
    value.whole = takeQuoted(remaining, value.label);
    parts.str(std::string(remaining));
    return (value.whole || parts >> value.label) && (parts >> value.owner >> value.field >> kind);
}

// Whether a value's number names bits to hold: a whole one, not 0, within the 31 lowest.
bool namesBits(const ManifestValue& value)
{
    constexpr double kMostBits = 0x7FFFFFFF;
    const double bits = value.constant.value_or(0);
    return bits >= 1 && bits <= kMostBits && bits == std::floor(bits);
}

// A hold line's value: `rest` its label and payload, `regen` its regen= option's list ("" without).
std::optional<ManifestValue> parseValue(const std::string& rest, std::string regenList, int number, std::string& error)
{
    ManifestValue value;
    std::istringstream parts;
    std::string kind;
    if (!readValueHead(rest, value, kind, parts)) {
        error = std::format("line {}: hold <label> <owner class> <field> <kind> [max field]", number);
        return std::nullopt;
    }
    const auto named = std::ranges::find(kKinds, std::string_view(kind));
    if (named == std::end(kKinds)) {
        error = std::format("line {}: kind is float, int32, gas or flag, not {}", number, kind);
        return std::nullopt;
    }
    value.kind = static_cast<ValueKind>(named - std::begin(kKinds));
    std::string hold;
    parts >> hold;
    if (hold.starts_with('=')) {
        double held = 0;
        const bool read = readNumber(std::string_view(hold).substr(1), held) && std::isfinite(held);
        if (!read || (value.kind == ValueKind::Int32 && held != std::floor(held))) {
            error = std::format("line {}: {} is not a {}number", number, hold, read ? "whole " : "");
            return std::nullopt;
        }
        value.constant = held;
    } else {
        value.maxField = hold;
        // "A*B": the max is A times B (a count of segments times each one's size), float or gas.
        if (const auto star = hold.find('*'); star != std::string::npos) {
            value.maxField = hold.substr(0, star);
            value.maxTimes = hold.substr(star + 1);
            if (value.maxField.empty() || value.maxTimes.empty() || value.maxTimes.contains('*') ||
                value.kind == ValueKind::Int32) {
                error = std::format("line {}: a max of two fields is <field>*<field>, float or gas, not {}", number, hold);
                return std::nullopt;
            }
        }
    }
    if (value.kind == ValueKind::Flag && !namesBits(value)) {
        error = std::format("line {}: a flag is held at its bits: hold <label> <owner class> <field> flag =<whole number>", number);
        return std::nullopt;
    }
    // regen=<percent>,...: the field raised toward its max field by that much of it per second (several: the player's
    // choice, from the slowest up).
    constexpr double kMostRegen = 100;     // percent of the max per second: all of it back in a second
    constexpr std::size_t kMostRates = 8;  // a choice's options beside Off
    const auto badRegen = [&] {
        error = std::format("line {}: hold <label> regen=<percents per second, above 0, {} at most, up to {} rising> <owner> <field> "
                            "<float|gas> <max field> [by <function> <arguments>]", number, kMostRegen, kMostRates);
        return std::nullopt;
    };
    if (!regenList.empty()) {
        const auto rates = syntax::commaParts(regenList);
        if (!rates || value.maxField.empty() || value.kind == ValueKind::Int32)
            return badRegen();
        for (const std::string_view word : *rates) {
            double percent = 0;
            if (!readNumber(word, percent) || !std::isfinite(percent) || percent <= 0 ||
                percent > kMostRegen || (!value.regen.empty() && percent <= value.regen.back()) ||
                value.regen.size() == kMostRates)
                return badRegen();
            value.regen.push_back(percent);
        }
    }
    if (std::string word; parts >> word) {
        // After the max field, only `by <function> <arguments>`, one of them {amount}, with regen=: the game's own
        // function gives the health.
        if (word != "by" || value.regen.empty()) {
            error = std::format("line {}: a hold ends with its max field (and, with regen=, maybe by <function> <arguments>)", number);
            return std::nullopt;
        }
        if (!(parts >> value.regenBy)) {
            error = std::format("line {}: after regen=, only by <function> <arguments with {{amount}}>", number);
            return std::nullopt;
        }
        for (std::string argument; parts >> argument;)
            value.regenArgs.push_back(argument);
        if (std::ranges::count(value.regenArgs, std::string(kRegenAmount)) != 1) {
            error = std::format("line {}: regen= ... by {}: one argument must be {}", number, value.regenBy, kRegenAmount);
            return std::nullopt;
        }
    }
    return value;
}

// A list of factors' range as a scale's: its lowest, its highest, and as its step the distance from 1 to the nearest other
// factor (what offOne takes for leaving 1).
void listRange(ManifestValue::Scale& scale)
{
    const auto [lowest, highest] = std::ranges::minmax(scale.factors);
    scale.lowest = lowest;
    scale.highest = highest;
    scale.step = std::numeric_limits<double>::max();
    for (const float factor : scale.factors)
        if (factor != 1.0f)
            scale.step = std::min(scale.step, static_cast<double>(std::abs(factor - 1.0f)));
}

// A held value's options beside regen=, and where it is held: "" once taken, else the form the line should have.
std::string_view takeHeldOptions(const std::optional<syntax::Row>& row, ManifestValue& value)
{
    if (value.inExe() && (!value.constant || !exePath(value.field) || (value.scale && value.kind != ValueKind::Float)))
        return "hold <label> exe +0xTABLE>+0xSTEP...>+0xPLACE <kind> =<number>, or scale <label> exe +0xTABLE>...>+0xPLACE float <factors>";
    if (!row)
        return {};
    value.clear = row->flags.contains("clear");
    if (value.clear && !value.constant)
        return "hold <label> +clear <owner> <field> <kind> =<number>";
    value.saved = row->flags.contains("saved");
    if (value.saved && (value.kind != ValueKind::Float || value.inExe() || !value.scale->times || value.scale->own))
        return "scale <label> +saved <owner> <field> float <factors> times";
    if (!row->options.contains("off"))
        return {};
    if (value.kind != ValueKind::Float || !value.constant || value.clear || !readNumber(row->option("off"), value.off.emplace()) ||
        !std::isfinite(*value.off))
        return "hold <label> off=<number> <owner> <field> float =<number>";
    return {};
}

// scale <label> <owner> <field> <kind> <lowest> <highest> <step> | <factors> [offset]: a value held at a factor chosen.
std::optional<ManifestValue> parseScale(const std::string& rest, int number, std::string& error)
{
    ManifestValue value;
    std::istringstream parts;
    std::string kind, first;
    ManifestValue::Scale scale;
    const bool head = readValueHead(rest, value, kind, parts) && parts >> first;
    const bool listed = head && first.contains(',');
    if (listed) {
        const auto factors = syntax::factors(first);
        if (!factors) {
            error = std::format("line {}: a scale's factors are comma-separated, the first 1, each above 0 and different, at most {}: {}",
                                number, syntax::kMostFactors, first);
            return std::nullopt;
        }
        scale.factors = *factors;
        listRange(scale);
    }
    const bool rangeRead = head && !listed && readNumber(first, scale.lowest) && parts >> scale.highest >> scale.step;
    if (!head || (!listed && !rangeRead)) {
        error = std::format("line {}: scale <label> <owner class> <field> <kind> <lowest> <highest> <step> | <factors 1,1.5,2> [offset | times | less] [slider], 1 within", number);
        return std::nullopt;
    }
    if (!listed && !oneInSteps(scale.lowest, scale.highest, scale.step)) {
        error = std::format("line {}: a scale's 1 must lie within it, whole steps from its lowest and its highest", number);
        return std::nullopt;
    }
    // What may follow the range: an offset, `times` or `less`, then `slider` (shown as a slider rather than a choice).
    std::vector<std::string> words;
    for (std::string word; parts >> word;)
        words.push_back(word);
    if (!words.empty() && words.back() == "slider") {
        scale.slider = true;
        words.pop_back();
    }
    constexpr std::string_view kOwn = "own=";
    if (words.size() == 2 && words[0] == "times" && words[1].starts_with(kOwn) && kind == "float") {
        const std::string text = words[1].substr(kOwn.size());
        float own = 0;
        if (!readNumber(text, own) || !std::isfinite(own) || own == 0) {
            error = std::format("line {}: a scale's own= is the field's normal value, a number other than 0, not {}", number, text);
            return std::nullopt;
        }
        scale.own = own;
        words.pop_back();
    }
    if (words.size() > 1) {
        error = std::format("line {}: a scale ends with an offset, times or less, then slider, not {}", number, words[1]);
        return std::nullopt;
    }
    if (!words.empty() && words[0] == "times") {
        scale.times = true;
    } else if (!words.empty() && words[0] == "less") {
        scale.less = true;
        if (scale.highest > 1) {
            error = std::format("line {}: a less scale's highest factor is 1 at most (1 less it: a reduction), not {}", number, scale.highest);
            return std::nullopt;
        }
    } else if (!words.empty()) {
        const std::string& word = words[0];
        if (!readNumber(word, scale.offset)) {
            error = std::format("line {}: a scale's offset is one number, not {}", number, word);
            return std::nullopt;
        }
    }
    // An offset makes the field the factor plus it (a damage amplification: the factor less 1): its lowest factor may
    // not give a number below 0, which the game would take as less than its own (×0.75 dealing a quarter less).
    if (!scale.times && scale.lowest + scale.offset < 0) {
        error = std::format("line {}: a scale's lowest factor plus its offset is {}, below 0: its lowest factor must be {} at least",
                            number, scale.lowest + scale.offset, -scale.offset);
        return std::nullopt;
    }
    if (listed && scale.slider) {
        error = std::format("line {}: a slider takes a range (lowest highest step), not a list of factors", number);
        return std::nullopt;
    }
    if (!scale.slider && !listed && !fewFactors(scale.lowest, scale.highest, scale.step)) {
        error = std::format("line {}: a scale's choice has at most {} factors (a slider, ending in slider, has no limit)", number,
                            syntax::kMostFactors);
        return std::nullopt;
    }
    if (kind != "float" && kind != "gas") {
        error = std::format("line {}: a scale's kind is float or gas, not {}", number, kind);
        return std::nullopt;
    }
    value.kind = kind == "gas" ? ValueKind::Gas : ValueKind::Float;
    value.constant = scale.less ? 0 : 1 + scale.offset; // the number at rest: what the holder saves and gives back works as for a value's
    value.scale = scale;
    return value;
}

// Whether an inventory has the lines every model needs, and those of its model: objects, handles or rows.
bool complete(const ManifestInventory& i)
{
    // A listed catalog may have no remove line: its items are then added only (a game that cannot take one back).
    const bool common = !i.owner.empty() && !i.catalogClass.empty() && !i.give.function.empty() && (i.listed() || !i.remove.function.empty());
    const bool model = i.listed()    ? !i.kinds.empty() && (i.counts() || i.remove.function.empty())
                       : i.names()   ? true
                       : i.rows()    ? !i.rowDefinition.empty()
                       : i.handles() ? !i.handle.function.empty()
                                     : !i.array.empty() && !i.definitionClass.empty() && !i.countClass.empty() && !i.create.function.empty();
    return common && model; // the sections' own lines are checked apart, to say which one lacks them
}

// A raw field's size in bytes by its name; 0 for another word.
std::size_t rawSize(std::string_view name)
{
    return name == "i8" ? 1 : name == "i32" ? 4 : name == "i64" ? 8 : 0;
}

} // namespace

std::optional<DrawnValue> parseDrawn(std::string_view text)
{
    constexpr int kLargest = 255; // a byte
    const std::size_t dot = text.find('.'), colon = text.find(':'), dash = text.find('-', colon == text.npos ? 0 : colon);
    if (dot == text.npos || colon == text.npos || dash == text.npos || dot == 0 || dot > colon)
        return std::nullopt;
    DrawnValue drawn{.objectClass = std::string(text.substr(0, dot))};
    std::string_view field = text.substr(dot + 1, colon - dot - 1);
    if (const std::size_t plus = field.find('+'); plus != field.npos) {
        if (!readNumber(field.substr(plus + 1), drawn.byte) || drawn.byte < 0 || drawn.byte > kLargest)
            return std::nullopt;
        field = field.substr(0, plus);
    }
    drawn.field = field;
    if (field.empty() || !readNumber(text.substr(colon + 1, dash - colon - 1), drawn.first) || !readNumber(text.substr(dash + 1), drawn.last) ||
        drawn.first < 0 || drawn.last < drawn.first || drawn.last > kLargest)
        return std::nullopt;
    return drawn;
}

std::optional<RawField> rawField(std::string_view field)
{
    constexpr std::int32_t kObjectHeader = 0x28; // past UObject's own fields
    // A table's entry: "<table>[<name>/<stride>].<offset>:<size>".
    if (const std::size_t open = field.find('['); open != std::string_view::npos) {
        constexpr std::int32_t kSmallestEntry = 8; // bytes: more than its name
        const std::size_t slash = field.find('/', open), close = field.find("].", open);
        const std::size_t colon = field.find(':');
        std::vector<std::int32_t> table, offset;
        RawField found;
        if (slash == std::string_view::npos || close == std::string_view::npos || colon == std::string_view::npos || slash > close || colon < close ||
            slash == open + 1 || !parseOffsets({std::string(field.substr(0, open))}, 0, table) ||
            !parseOffsets({std::string(field.substr(close + 2, colon - close - 2))}, 0, offset) || table[0] < kObjectHeader || table[0] % 8)
            return std::nullopt;
        const std::string_view stride = field.substr(slash + 1, close - slash - 1);
        found.size = rawSize(field.substr(colon + 1));
        if (!readNumber(stride, found.stride) || found.stride <= kSmallestEntry || found.stride > kLargestEntry || !found.size ||
            offset[0] < kSmallestEntry || offset[0] % static_cast<std::int32_t>(found.size) || offset[0] + static_cast<std::int32_t>(found.size) > found.stride)
            return std::nullopt;
        found.table = table[0], found.offset = offset[0];
        for (const auto part : std::views::split(field.substr(open + 1, slash - open - 1), ',')) {
            found.entries.emplace_back(std::string_view(part));
            if (found.entries.back().empty())
                return std::nullopt;
        }
        return found;
    }
    const std::size_t colon = field.find(':');
    if (!field.starts_with("0x") || colon == std::string_view::npos)
        return std::nullopt;
    const std::size_t bytes = rawSize(field.substr(colon + 1));
    std::vector<std::int32_t> offset;
    if (!bytes || !parseOffsets({std::string(field.substr(0, colon))}, 0, offset) || offset[0] < kObjectHeader ||
        offset[0] % static_cast<std::int32_t>(bytes))
        return std::nullopt;
    return RawField{.offset = offset[0], .size = bytes};
}

std::optional<std::vector<std::int32_t>> offsetSteps(std::string_view word)
{
    std::vector<std::string> steps;
    for (const auto part : std::views::split(word, '>')) {
        const std::string_view step(part);
        if (!step.starts_with('+'))
            return std::nullopt;
        steps.emplace_back(step.substr(1));
    }
    std::vector<std::int32_t> offsets;
    return !steps.empty() && parseOffsets(steps, 0, offsets) ? std::optional(offsets) : std::nullopt;
}

std::optional<std::vector<std::int32_t>> exePath(std::string_view field)
{
    const std::size_t arrow = field.find('>');
    std::int32_t base = 0;
    if (arrow == std::string_view::npos || !field.starts_with("+0x") || !readNumber(field.substr(3, arrow - 3), base, 16) || base <= 0 ||
        base % kPointer)
        return std::nullopt;
    auto steps = offsetSteps(field.substr(arrow + 1));
    if (steps)
        steps->insert(steps->begin(), base);
    return steps;
}

// The offsets of a word "<start>+0x..>+0x..}".
static std::optional<std::vector<std::int32_t>> pathFrom(std::string_view start, std::string_view word)
{
    if (!word.starts_with(start) || !word.ends_with('}'))
        return std::nullopt;
    word.remove_prefix(start.size());
    word.remove_suffix(1);
    return offsetSteps(word);
}

std::optional<std::vector<std::int32_t>> pawnPath(std::string_view word)
{
    return pathFrom(ManifestEach::kPawnPath, word);
}

std::optional<std::vector<std::int32_t>> thisPath(std::string_view word)
{
    return pathFrom(ManifestEach::kThisPath, word);
}

std::optional<std::uint32_t> exeAddress(std::string_view word)
{
    std::uint32_t address = 0;
    if (!word.starts_with(ManifestEach::kExe) || !readNumber(word.substr(ManifestEach::kExe.size()), address, 16) || !address)
        return std::nullopt;
    return address;
}

std::optional<NativeBits> nativeBits(std::string_view word)
{
    const std::size_t sign = word.rfind('&');
    if (sign == std::string_view::npos)
        return std::nullopt;
    auto path = thisPath(word.substr(0, sign));
    NativeBits bits;
    if (!path || !readNumber(word.substr(sign + 1), bits.mask) || bits.mask <= 0)
        return std::nullopt;
    bits.path = std::move(*path);
    return bits;
}

std::optional<NumberedText> numberedText(std::string_view word)
{
    constexpr std::int32_t kText = 16; // bytes: its pointer, its count
    const std::size_t at = word.find(NumberedText::kTable), slash = word.rfind('/');
    if (at == std::string_view::npos || slash == std::string_view::npos || slash < at)
        return std::nullopt;
    auto path = offsetSteps(word.substr(0, at));
    NumberedText found;
    const std::string_view table = word.substr(at, slash - at).substr(NumberedText::kTable.size());
    if (!path || !readNumber(table, found.table, 16) || found.table <= 0 || found.table % kPointer ||
        !readNumber(word.substr(slash + 1), found.stride) || found.stride < kText || found.stride > kLargestEntry || found.stride % kPointer)
        return std::nullopt;
    found.path = std::move(*path);
    return found;
}

std::optional<TextKey> textKey(std::string_view word)
{
    TextKey text;
    return syntax::halves(std::string(word), text.space, text.key) ? std::optional(std::move(text)) : std::nullopt;
}

std::optional<KeyedTitle> keyedTitle(std::string_view word)
{
    const std::size_t at = word.find('@');
    auto text = at == word.npos || at == 0 ? std::nullopt : textKey(word.substr(at + 1));
    if (!text || !text->numbered())
        return std::nullopt;
    return KeyedTitle{std::string(word.substr(0, at)), std::move(*text)};
}

bool needsExe(const ManifestDetect& line)
{
    return numberedText(line.titlePath) || std::ranges::any_of(line.conditions, [](const auto& c) { return numberedText(c.path).has_value(); });
}

namespace {

// The entries of "35,84-149", each a first and a last; none written: every one. nullopt when not so written.
std::optional<ExeField::Runs> entryRuns(std::string_view list)
{
    ExeField::Runs runs;
    if (list.empty())
        return runs;
    for (const auto part : std::views::split(list, ',')) {
        const std::string_view run(part);
        const std::size_t dash = run.find('-');
        std::int32_t first = 0, last = 0;
        if (!readNumber(run.substr(0, dash), first) || !readNumber(dash == std::string_view::npos ? run : run.substr(dash + 1), last) ||
            first < 0 || last < first)
            return std::nullopt;
        runs.emplace_back(first, last);
    }
    return runs;
}

// The number `text` starts with, up to `end`, both taken off it; -1 when not so written (hex: "0x8").
std::int32_t takeNumber(std::string_view& text, std::string_view end, bool hex)
{
    const std::size_t at = text.find(end);
    const std::string_view digits = text.substr(0, at);
    std::int32_t number = -1;
    if (at == std::string_view::npos || (hex && !digits.starts_with("0x")) || !readNumber(digits.substr(hex ? 2 : 0), number, hex ? 16 : 10))
        return -1;
    text.remove_prefix(at + end.size());
    return number;
}

// Whether `size` bytes at `offset`, aligned to their size, end within `within` bytes (never added up: a huge offset
// would overflow and pass).
bool fits(std::int32_t offset, std::int32_t size, std::int32_t within)
{
    return offset >= 0 && offset % size == 0 && offset <= within - size;
}

// The list `field` starts with ("0x18[0x4=1,5/96]."), taken off it, its place in something of `within` bytes; nullopt when
// not so written.
std::optional<ExeField::List> takeList(std::string_view& field, std::int32_t within)
{
    constexpr std::int32_t kCount = 8; // after the pointer, its padding included
    ExeField::List list{.at = takeNumber(field, "[", true)};
    const std::size_t kindsEnd = field.find('/');
    if (kindsEnd == std::string_view::npos)
        return std::nullopt;
    if (std::string_view kinds = field.substr(0, kindsEnd); !kinds.empty()) {
        list.kindAt = takeNumber(kinds, "=", true);
        auto runs = entryRuns(kinds);
        if (!runs || runs->empty() || list.kindAt < 0)
            return std::nullopt;
        list.kinds = std::move(*runs);
    }
    field.remove_prefix(kindsEnd + 1);
    list.stride = takeNumber(field, "].", false);
    const bool kindFits = list.kindAt < 0 || fits(list.kindAt, kInt, list.stride);
    if (!fits(list.at, kPointer, within - kCount) || list.stride < kInt || list.stride > kLargestEntry || !kindFits)
        return std::nullopt;
    return list;
}

} // namespace

std::optional<MarkerRecord> markerRecord(std::string_view text)
{
    const std::string whole = std::string(text) + ";"; // the last number's end
    std::string_view rest = whole;
    MarkerRecord found;
    found.ids = takeNumber(rest, "[/", true);
    found.idStride = takeNumber(rest, "].", false);
    found.id = takeNumber(rest, "=", true);
    found.places = takeNumber(rest, "[/", true);
    found.placeStride = takeNumber(rest, "].", false);
    found.pointer = takeNumber(rest, ">", true);
    found.recordId = takeNumber(rest, ":", true);
    found.at = takeNumber(rest, ";", true);
    if (!rest.empty() || !fits(found.ids, kPointer, kLargestOffset) || !fits(found.places, kPointer, kLargestOffset) ||
        found.idStride > kLargestOffset || found.placeStride > kLargestOffset || !fits(found.id, kInt, found.idStride) || !fits(found.pointer, kPointer, found.placeStride) ||
        !fits(found.recordId, kInt, kLargestOffset) || !fits(found.at, kInt, kLargestOffset))
        return std::nullopt;
    return found;
}

std::optional<ExeField> exeField(std::string_view field)
{
    ExeField found;
    found.table = takeNumber(field, "[", true);
    const std::size_t listed = field.find('/');
    auto entries = listed == std::string_view::npos ? std::nullopt : entryRuns(field.substr(0, listed));
    if (!entries)
        return std::nullopt;
    found.entries = std::move(*entries);
    field.remove_prefix(listed + 1);
    found.stride = takeNumber(field, "].", false);
    std::int32_t within = found.stride; // the size of what holds the next place
    do {
        found.pointers.push_back(takeNumber(field, ">", true));
        if (!fits(found.pointers.back(), kPointer, within))
            return std::nullopt;
        within = kLargestOffset;
    } while (field.contains('>'));
    while (field.contains('[')) {
        auto list = takeList(field, within);
        if (!list)
            return std::nullopt;
        within = list->stride;
        found.lists.push_back(std::move(*list));
    }
    found.inner = takeNumber(field, ":", true);
    static constexpr std::pair<std::string_view, ExeField::Number> kNumbers[] = {
        {"half", ExeField::Number::Half}, {"i32", ExeField::Number::Int}, {"float", ExeField::Number::Float}, {"1/float", ExeField::Number::Divisor}};
    const auto* const named = std::ranges::find(kNumbers, field, &std::pair<std::string_view, ExeField::Number>::first);
    if (named == std::end(kNumbers))
        return std::nullopt;
    found.number = named->second;
    const std::int32_t size = found.number == ExeField::Number::Half ? kHalf : kInt; // a float is as long as an int
    if (found.table <= 0 || found.table % kPointer || found.stride < kPointer || found.stride > kLargestEntry || !fits(found.inner, size, within))
        return std::nullopt;
    return found;
}

// ---- The map's lines: "map <aspect> <what> name=value...". Each is turned into an inner line ("mapplaces ...",
// "mapregions ...": the map's older form, proved to read the same with pwcheck --canonical) and read by that line's
// code below. A manifest writing an inner line itself is refused, and their code's errors are said in the map line's
// words (MapLineError).

// Each map aspect's form, as the error says it.
std::string mapUsage(std::string_view aspect)
{
    static const std::map<std::string, std::string, std::less<>> kUsage = {
        {"places", "map places <DataTable path> field=<a row's place field> [names=<its name's text field>], or map places <namespace>:<key with {}>"},
        {"place", "map place <row name> \"<label>\", or map place \"<label>\" (its number, for places named by a key) at=<x>,<y>,<z> [type=<a map pin line's type> [id=<its 32 hex digits>]]"},
        {"travel", "map travel <actor class> field=<its string field taking the row's name>, or for places named by a key "
                   "map travel <class>.<function> field=<its field taking the place's number>"},
        {"project", "map project <object class>.<function> maps=<map id>[,<map id>...]"},
        {"label", "map label <DataTable path> row=<row> text=<its text field>, or map label <namespace>:<key>"},
        {"regions", "map regions <object class>.<function> table=<DataTable path> text=<its text field> [visited=<function>], or map regions outlines:<actor class> key=<its name's key field> names=<class>.<function>"},
        {"pins", "map pins <DataTable path> place=<field> type=<field> system=<object class> map=<hex offset> stride=<element size> "
                 "library=<class> placeof=<function> stateof=<function> done=<state> known=<state>[,<state>...], or map pins same, or map pins inline [state=saves:<folder>]"},
        {"pin", "map pin \"<label>\" types=<type>[,<type>...] icon=<icon>, or after map pins sqlite:<path> [state=<class>.<function>|sqlite:<save's property>/<table> [slots=<class>.<function>[,...]] done=<state> known=<state>[,...]] types=<table>[:<prefix>][?<column>][,...] "
                "icon=<icon> [names=<class>.<function>] [travel=<class>.<function>] [state=none]"},
        {"marker", "map marker <class> at=<hex offset> [check=<class>.<function> [arguments]], or map marker <class> "
                   "at=<ids>[/<stride>].<id>=<places>[/<stride>].<pointer>><id>:<place> [check=...]"},
    };
    const auto found = kUsage.find(aspect);
    return found != kUsage.end() ? found->second : "map <places|place|travel|project|label|regions|pins|pin|marker> ...";
}

// "<Class>.<Function>", its halves; false, both left as they were, when one is missing.
bool classFunction(const std::string& word, std::string& ofClass, std::string& function)
{
    const std::size_t dot = word.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == word.size())
        return false;
    ofClass = word.substr(0, dot), function = word.substr(dot + 1);
    return true;
}

// A map line's rest ("regions ZonesSubsystem.GetRegion table=/Game/... text=Name") as the older line it replaces
// ({"mapregions", "ZonesSubsystem GetRegion /Game/... Name"}); none, with why, when it is not one.
std::optional<std::pair<std::string, std::string>> olderMapLine(std::string_view rest, std::string& why)
{
    std::string error;
    const auto parsed = syntax::setting(rest, error);
    if (!parsed || parsed->words.empty() || !parsed->flags.empty()) {
        const std::string_view first = rest.substr(0, rest.find(' '));
        why = mapUsage(first) + (parsed ? "" : " (" + error + ")");
        return std::nullopt;
    }
    const std::string& aspect = parsed->words[0];
    const std::vector<std::string> positional(parsed->words.begin() + 1, parsed->words.end());
    std::map<std::string, std::string> named = parsed->options;
    // Only a label (map place's second word, map pin's first) and map travel's field may hold spaces: the inner lines
    // split the rest at spaces, so a spaced word elsewhere would be read as two.
    const auto spaced = [&](std::size_t position, const std::string& word) {
        return word.contains(' ') && !(aspect == "place" && position == (named.contains("at") ? 0 : 1)) && !(aspect == "pin" && position == 0);
    };
    // The form's words: `positions` positional words (more when `more`), the names it needs, those it may have; none
    // holding a space where the inner line cannot.
    const auto fits = [&](std::size_t positions, bool more, std::initializer_list<std::string_view> needed,
                          std::initializer_list<std::string_view> optional) {
        if (positional.size() < positions || (!more && positional.size() > positions))
            return false;
        for (std::size_t i = 0; i < positional.size(); ++i)
            if (spaced(i, positional[i]))
                return false;
        for (const std::string_view name : needed)
            if (!named.contains(std::string(name)))
                return false;
        for (const auto& [name, value] : named)
            if (value.contains(' ') && !(aspect == "travel" && name == "field"))
                return false;
        std::vector<std::string_view> known(needed);
        known.insert(known.end(), optional);
        return std::ranges::all_of(named, [&](const auto& option) { return std::ranges::contains(known, option.first); });
    };
    // "Class.Function" as "Class Function"; "" when it is not one.
    const auto classAndFunction = [](const std::string& word) {
        std::string ofClass, function;
        return classFunction(word, ofClass, function) ? ofClass + " " + function : std::string();
    };
    std::optional<std::pair<std::string, std::string>> older;
    if (aspect == "places" && fits(1, false, {"field"}, {"names"}))
        older = {{"mapplaces", positional[0] + " " + named["field"] + (named.contains("names") ? " " + named["names"] : "")}};
    else if (aspect == "places" && fits(1, false, {}, {}) && positional[0].contains("{}"))
        older = {{"mapplaces", positional[0]}};
    else if (aspect == "place" && fits(2, false, {}, {}))
        older = {{"mapplace", positional[0] + " " + positional[1]}};
    else if (aspect == "place" && fits(1, false, {"at"}, {"type", "id"}) && (!named.contains("id") || named.contains("type")))
        older = {{"mapplace", std::string(ManifestWorldMap::kSpotRow) + named["at"] + (named.contains("type") ? ManifestWorldMap::kSpotType + named["type"] : "") +
                                  (named.contains("id") ? ManifestWorldMap::kSpotId + named["id"] : "") + " " + positional[0]}};
    else if (aspect == "travel" && fits(1, false, {"field"}, {}))
        older = {{"maptravel", positional[0] + " " + named["field"]}};
    else if (aspect == "project" && fits(1, false, {"maps"}, {}) && !classAndFunction(positional[0]).empty())
        older = {{"mapproject", classAndFunction(positional[0]) + " " + named["maps"]}};
    else if (aspect == "label" && fits(1, false, {"row", "text"}, {}))
        older = {{"maplabel", positional[0] + " " + named["row"] + " " + named["text"]}};
    else if (aspect == "label" && fits(1, false, {}, {}) && textKey(positional[0]))
        older = {{"maplabel", positional[0]}};
    else if (aspect == "regions" && fits(1, false, {"key", "names"}, {}) && positional[0].starts_with(ManifestWorldMap::kOutlines) &&
             positional[0].size() > ManifestWorldMap::kOutlines.size() && !classAndFunction(named["names"]).empty())
        older = {{"mapregions", positional[0] + " " + named["key"] + " " + classAndFunction(named["names"])}};
    else if (aspect == "regions" && fits(1, false, {"table", "text"}, {"visited"}) && !classAndFunction(positional[0]).empty())
        older = {{"mapregions", classAndFunction(positional[0]) + " " + named["table"] + " " + named["text"] +
                                    (named.contains("visited") ? " visited=" + named["visited"] : "")}};
    else if (aspect == "pins" &&
             fits(1, false, {"place", "type", "system", "map", "stride", "library", "placeof", "stateof", "done", "known"}, {}))
        older = {{"mappins", std::format("{} {} {} {}@{}/{} {} {} {} done={} known={}", positional[0], named["place"], named["type"],
                                         named["system"], named["map"], named["stride"], named["library"], named["placeof"],
                                         named["stateof"], named["done"], named["known"])}};
    else if (aspect == "pins" && fits(1, false, {}, {}) && (positional[0] == "same" || positional[0] == ManifestWorldMap::kInline))
        older = {{"mappins", positional[0]}};
    else if (aspect == "pins" && fits(1, false, {"state"}, {}) && positional[0] == ManifestWorldMap::kInline &&
             named["state"].starts_with(ManifestWorldMap::kSaves) && named["state"].size() > ManifestWorldMap::kSaves.size())
        older = {{"mappins", positional[0] + " " + named["state"]}};
    else if (aspect == "pins" && fits(1, false, {}, {}) && positional[0].starts_with(ManifestWorldMap::kDatabase))
        older = {{"mappins", positional[0]}};
    else if (aspect == "pins" && fits(1, false, {"state", "slots", "done", "known"}, {}) && positional[0].starts_with(ManifestWorldMap::kDatabase) &&
             named["state"].starts_with(ManifestWorldMap::kDatabase) && !classAndFunction(named["slots"]).empty()) {
        const std::string image = named["state"].substr(ManifestWorldMap::kDatabase.size()); // "Property/Table"
        if (const std::size_t slash = image.find('/'); slash != std::string::npos && slash > 0 && slash + 1 < image.size())
            older = {{"mappins", std::format("{} {} {} {} done={} known={}", positional[0], image.substr(0, slash), image.substr(slash + 1),
                                             classAndFunction(named["slots"]), named["done"], named["known"])}};
    } else if (aspect == "pins" && fits(1, false, {"state", "done", "known"}, {}) && positional[0].starts_with(ManifestWorldMap::kDatabase) &&
             !classAndFunction(named["state"]).empty())
        older = {{"mappins", std::format("{} {} done={} known={}", positional[0], classAndFunction(named["state"]), named["done"], named["known"])}};
    else if (aspect == "pin" && fits(1, false, {"types", "icon"}, {"names", "travel", "state"}) &&
             (!named.contains("state") || named["state"] == "none") &&
             (!named.contains("names") || !classAndFunction(named["names"]).empty()) &&
             (!named.contains("travel") || !classAndFunction(named["travel"]).empty())) {
        std::string line = named["types"] + " " + named["icon"];
        for (const std::string option : {"names", "travel", "state"})
            if (named.contains(option))
                line += " " + option + "=" + named[option];
        older = {{"mappin", line + " " + positional[0]}};
    }
    else if (aspect == "marker" && fits(1, named.contains("check"), {"at"}, {"check"}) &&
             (!named.contains("check") || !classAndFunction(named["check"]).empty())) {
        std::string line = positional[0] + " " + named["at"];
        if (named.contains("check")) {
            line += " " + classAndFunction(named["check"]);
            for (std::size_t i = 1; i < positional.size(); ++i)
                line += " " + positional[i];
        }
        older = {{"marker", line}};
    }
    if (!older)
        why = mapUsage(aspect);
    return older;
}

// The rows that may go on the World page with "world" after their kind (a button reads it itself: syntax::row).
const std::set<std::string, std::less<>> kPageableKinds = {"set",    "each", "choice",  "scale", "show",    "block", "hold",
                                                           "answer", "tag",  "literal", "stop",  "weights", "tablescale"};

// A map line that the inner line's code refused: its usage, with the line it follows.
std::string mapRefusal(std::string_view aspect)
{
    const std::string_view after = aspect == "place" || aspect == "travel" ? ", after the map places line"
                                   : aspect == "pin"                       ? ", after the map pins line"
                                   : aspect == "marker"                    ? ""
                                                                           : ", after the worldmap line";
    return std::format("{}{}", mapUsage(aspect), after);
}

namespace {

bool patternMatches(std::string_view pattern, std::string_view name)
{
    const std::size_t star = pattern.find('*');
    if (star == std::string_view::npos)
        return pattern == name;
    if (!name.starts_with(pattern.substr(0, star)))
        return false;
    const bool any = pattern.substr(star).starts_with("**");
    const std::string_view after = pattern.substr(star + (any ? 2 : 1));
    for (std::size_t end = star; end <= name.size(); ++end) {
        if (patternMatches(after, name.substr(end)))
            return true;
        if (end < name.size() && !any && name[end] == '_')
            return false;
    }
    return false;
}

} // namespace

bool nameMatches(std::string_view patterns, std::string_view name)
{
    for (std::size_t from = 0; from <= patterns.size();) {
        const std::size_t comma = std::min(patterns.find(',', from), patterns.size());
        if (patternMatches(patterns.substr(from, comma - from), name))
            return true;
        from = comma + 1;
    }
    return false;
}

// A map place of its own, by its inner row word ("@x,y,z[/type[#id]]") and its label: a travel place, or a pin of
// a map pin line's type under map pins inline; false when it is not one.
bool readSpot(std::string_view row, const std::string& label, ManifestWorldMap& map)
{
    ManifestWorldMap::Spot spot{label};
    std::istringstream numbers(std::string(row.substr(ManifestWorldMap::kSpotRow.size())));
    char comma1 = 0, comma2 = 0, slash = 0;
    if (!(numbers >> spot.at[0] >> comma1 >> spot.at[1] >> comma2 >> spot.at[2]) || comma1 != ',' || comma2 != ',')
        return false;
    if (numbers >> slash && (slash != ManifestWorldMap::kSpotType || !(numbers >> spot.type) || spot.type < 0))
        return false;
    if (char hash = 0; numbers >> hash) { // #<id>: the spawn's id, its taken state read in the saves
        std::getline(numbers, spot.id);
        if (hash != ManifestWorldMap::kSpotId || !hexId(spot.id, ManifestWorldMap::kIdDigits))
            return false;
    }
    if (!numbers.eof() && !(numbers >> std::ws).eof())
        return false;
    int number = 0; // what a key names
    if (!spot.pin() && map.placesNumbered() && !readNumber(std::string_view(label), number))
        return false;
    // A pin: of a map pin line's type, under map pins inline (map pins same has those of the map before, no others).
    if (spot.pin() && (!map.pinsInline() || map.pinsSame || map.kindOf(spot.type) == map.pinKinds.end()))
        return false;
    map.spots.push_back(std::move(spot));
    return true;
}

// A map line's inner form (olderMapLine's) read into the manifest: its marker, else what the last worldmap line's map
// shows; false when it does not read.
bool readMapLine(const std::string& key, const std::string& rest, Manifest& manifest)
{
    if (key == "marker") {
        std::vector<std::string> fields = syntax::wordsOf(rest);
        if (fields.size() < 2 || fields.size() == 3)
            return false;
        ManifestMarker marker{.objectClass = fields[0], .record = markerRecord(fields[1])};
        if (!marker.record) {
            std::vector<std::int32_t> offset;
            if (!parseOffsets({fields[1]}, 0, offset))
                return false;
            marker.offset = offset[0];
        }
        if (fields.size() > 3) {
            marker.isSetClass = fields[2];
            marker.isSetFunction = fields[3];
            marker.isSetArgs.assign(fields.begin() + 4, fields.end());
        }
        manifest.marker = std::move(marker);
        return true;
    }
    // Before the first map, of every one: what has no table's row nor field, the same words for each.
    if (manifest.worldMaps.empty() &&
        !((key == "maplabel" || key == "mapplaces") && !rest.contains(' ') && textKey(rest)) && !(key == "maptravel" && manifest.everyMap.placesNumbered()))
        return false;
    ManifestWorldMap& map = manifest.worldMaps.empty() ? manifest.everyMap : manifest.worldMaps.back();
    if (key == "mapplaces") {
        std::istringstream parts(rest);
        std::string table, field, names, extra;
        const auto named = parts >> table ? textKey(table) : std::nullopt;
        const bool keyed = named && named->numbered();
        if (parts.fail() || (parts >> field ? keyed : !keyed) || (parts >> names && parts >> extra))
            return false;
        map.placesTable = table;
        map.placesField = field;
        map.placesNames = names;
    } else if (key == "mapplace") {
        const std::size_t space = rest.find(' ');
        const std::string label = space == std::string::npos ? std::string() : rest.substr(space + 1);
        if (label.empty())
            return false;
        if (rest.starts_with(ManifestWorldMap::kSpotRow)) // map place "<label>" at=x,y,z [type=n [id=...]]: a place of its own
            return readSpot(rest.substr(0, space), label, map);
        if (map.placesTable.empty() || map.placesNumbered())
            return false;
        map.places.emplace_back(rest.substr(0, space), label);
    } else if (key == "mapproject") {
        std::istringstream parts(rest);
        std::string objectClass, function, mapIds, extra;
        if (!(parts >> objectClass >> function >> mapIds) || parts >> extra || mapIds.front() == ',' ||
            mapIds.back() == ',' || mapIds.contains(",,")) { // no empty map id
            return false;
        }
        map.projectClass = objectClass;
        map.projectFunction = function;
        map.projectMap = mapIds;
    } else if (key == "mappins") {
        const std::string inlineSaves = std::format("{} {}", ManifestWorldMap::kInline, ManifestWorldMap::kSaves);
        if (rest == ManifestWorldMap::kInline || rest.starts_with(inlineSaves)) {
            // Its pins are its own map place ... type= lines; with saves:<folder>, a pin with an id is taken once the newest
            // save there no longer holds that id.
            if (!map.pinsTable.empty())
                return false;
            map.pinsTable = ManifestWorldMap::kInline;
            if (rest.size() > ManifestWorldMap::kInline.size()) {
                map.pinsSaveFolder = rest.substr(inlineSaves.size());
                map.pinsDone = ManifestWorldMap::kGone, map.pinsKnown = {ManifestWorldMap::kGone, ManifestWorldMap::kThere, ManifestWorldMap::kUnread};
            }
        } else if (rest == "same") { // another map of the same world: its pins written once
            const std::size_t maps = manifest.worldMaps.size();
            if (maps < 2 || manifest.worldMaps[maps - 2].pinKinds.empty() || !map.pinsTable.empty())
                return false;
            const ManifestWorldMap& before = manifest.worldMaps[maps - 2];
            map.pinsSaveImage = before.pinsSaveImage, map.pinsSaveTable = before.pinsSaveTable;
            map.pinsSlotsClass = before.pinsSlotsClass, map.pinsSlotsFunctions = before.pinsSlotsFunctions;
            map.pinsTable = before.pinsTable, map.pinsPlace = before.pinsPlace, map.pinsType = before.pinsType;
            map.pinsClass = before.pinsClass, map.pinsLibrary = before.pinsLibrary;
            map.pinsPlaceFunction = before.pinsPlaceFunction, map.pinsStateFunction = before.pinsStateFunction;
            map.pinsMap = before.pinsMap, map.pinsStride = before.pinsStride;
            map.pinsDone = before.pinsDone, map.pinsKnown = before.pinsKnown;
            map.pinKinds = before.pinKinds, map.pinsSame = true, map.pinsSaveFolder = before.pinsSaveFolder;
            std::ranges::copy_if(before.spots, std::back_inserter(map.spots), &ManifestWorldMap::Spot::pin); // map pins inline
        } else if (!parseMapPins(rest, map))
            return false;
    } else if (key == "mappin") {
        std::istringstream parts(rest);
        std::string types, icon, label;
        parts >> types >> icon;
        std::getline(parts >> std::ws, label);
        ManifestWorldMap::PinKind kind;
        const std::tuple<std::string_view, std::string*, std::string*> calls[] = {{"names=", &kind.namesClass, &kind.namesFunction},
                                                                                  {"travel=", &kind.travelClass, &kind.travelFunction}};
        for (const auto& [option, ofClass, function] : calls)
            if (label.starts_with(option)) {
                const std::size_t space = std::min(label.find(' '), label.size());
                classFunction(label.substr(option.size(), space - option.size()), *ofClass, *function); // one: olderMapLine's check
                label = label.substr(std::min(space + 1, label.size()));
            }
        constexpr std::string_view kStateless = "state=none ";
        if ((kind.stateless = label.starts_with(kStateless)))
            label = label.substr(kStateless.size());
        const bool database = map.pinsDatabase();
        auto numbers = database ? std::optional(std::vector<int>{}) : byteList(types);
        if (database)
            kind.tables = pinTables(types);
        if (map.pinsTable.empty() || map.pinsSame || !numbers || icon.empty() || label.empty() ||
            (database ? kind.tables.empty() : !kind.namesClass.empty() || !kind.travelClass.empty() || (kind.stateless && !map.pinsInline())))
            return false;
        kind.types = std::move(*numbers), kind.icon = icon, kind.label = label;
        map.pinKinds.push_back(std::move(kind));
    } else if (key == "mapregions") {
        std::istringstream parts(rest);
        std::string objectClass, function, table, field, visited, extra;
        parts >> objectClass >> function >> table >> field;
        if (objectClass.starts_with(ManifestWorldMap::kOutlines)) { // olderMapLine checked its words
            map.regionClass = objectClass.substr(ManifestWorldMap::kOutlines.size()), map.regionField = function;
            map.regionNamesClass = table, map.regionNamesFunction = field;
            return true;
        }
        if (parts >> visited && !visited.starts_with("visited="))
            visited.clear(), extra = "?";
        if (field.empty() || parts >> extra || !extra.empty() || !table.starts_with('/') || visited == "visited=")
            return false;
        map.regionClass = objectClass, map.regionFunction = function, map.regionTable = table, map.regionField = field;
        map.regionVisited = visited.empty() ? "" : visited.substr(std::string_view("visited=").size());
    } else if (key == "maplabel") {
        std::istringstream parts(rest);
        std::string table, labelRow, field, extra;
        if (!(parts >> table) || (parts >> labelRow ? !(parts >> field) || parts >> extra : !textKey(table)))
            return false;
        map.labelTable = table;
        map.labelRow = labelRow;
        map.labelField = field;
    } else if (key == "maptravel") {
        const std::size_t space = rest.find(' ');
        const std::string field = space == std::string::npos ? std::string() : rest.substr(space + 1);
        if (map.placesTable.empty() || field.empty())
            return false;
        map.travelClass = rest.substr(0, space);
        map.travelField = field;
        if (map.placesNumbered() && !classFunction(rest.substr(0, space), map.travelClass, map.travelFunction))
            return false;
    }
    return true;
}

// Lines of one label make one row: all of the factors= form with the same factors, or none of it. The label of lines that
// do not agree, "" when all do.
template <typename Lines, typename LabelOf>
std::string labelOfUnlikeFactors(const Lines& lines, LabelOf labelOf)
{
    for (const auto& a : lines)
        for (const auto& b : lines)
            if (labelOf(a) == labelOf(b) && a.factors != b.factors)
                return labelOf(a);
    return {};
}

// What lines say together that they cannot: "" when nothing.
std::string crossLineError(const Manifest& manifest)
{
    if (std::string wrong = memory::startPatchesError(manifest.startPatches); !wrong.empty())
        return wrong;
    // Weights lines of one owner and path work on the same chances: one choice of factors (tilt) and one switch (unlock) at most.
    for (std::size_t i = 0; i < manifest.weights.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            if (const ManifestWeights &a = manifest.weights[i], &b = manifest.weights[j]; a.owner == b.owner && a.path == b.path && a.tilt == b.tilt)
                return std::format("weights {}: a second {} line for {} {}", a.label, a.tilt ? "tilt" : "unlock", a.owner, a.path);
    // Tablescale lines of one label share one choice: one range. Two on one table's field would each read the other's
    // writes as the game's own, rewriting them at each pass.
    for (std::size_t i = 0; i < manifest.tableScales.size(); ++i)
        for (std::size_t j = 0; j < i; ++j) {
            const ManifestTableScale &a = manifest.tableScales[i], &b = manifest.tableScales[j];
            if (a.label == b.label && (a.lowest != b.lowest || a.highest != b.highest || a.step != b.step))
                return std::format("tablescale {}: its lines give different ranges", a.label);
            if (a.table == b.table && a.field == b.field)
                return std::format("tablescale {}: a second line for {} {}", a.label, a.table, a.field);
        }
    constexpr std::string_view kUnlikeFactors = "its lines give different factors, or some are factors= lines and others not";
    if (const auto label = labelOfUnlikeFactors(manifest.choices, [](const ManifestChoice& c) { return c.set.label; }); !label.empty())
        return std::format("choice {}: {}", label, kUnlikeFactors);
    if (const auto label = labelOfUnlikeFactors(manifest.literals, [](const ManifestLiteral& l) { return l.label; }); !label.empty())
        return std::format("literal {}: {}", label, kUnlikeFactors);
    // Each lines of one label share one row. A factor chosen there is given to them all, any number typed too: the same
    // amounts for all. (Amounts added go by their place in each line's own list.)
    for (const ManifestEach& a : manifest.eaches)
        for (const ManifestEach& b : manifest.eaches)
            if (a.label == b.label && a.multiplies() && !b.amounts.empty() && a.amounts != b.amounts)
                return std::format("each {}: its lines give different amounts, the first 1 (factors)", a.label);
            else if (a.label == b.label && a.loot && !b.loot) // no switch of their own: the Auto loot page's
                return std::format("each {}: a line without loot= has the auto loot lines' label", a.label);
    // An address in the executable holds for one build of the game.
    if (manifest.build.empty() && std::ranges::any_of(manifest.choices, [](const ManifestChoice& c) { return c.set.inExe(); }))
        return "choice lines in the executable (exe) need a build line";
    if (manifest.build.empty() && std::ranges::any_of(manifest.values, &ManifestValue::inExe))
        return "hold and scale lines in the executable (exe) need a build line";
    if (manifest.build.empty() && std::ranges::any_of(manifest.eaches, &ManifestEach::native))
        return "each lines calling the executable (exe:0x...) need a build line";
    if (manifest.build.empty() && manifest.attitude)
        return "a hostiles line calling the executable (exe:0x...) needs a build line";
    if (manifest.build.empty() && std::ranges::any_of(manifest.detects, needsExe))
        return "mark lines reading a table of the executable (@0x...) need a build line";
    // Scale lines of one label share one slider: one range. A slider's label is no switch's text (their settings would
    // be kept under one name).
    for (const ManifestValue& scaled : manifest.values) {
        if (!scaled.scale)
            continue;
        for (const ManifestValue& other : manifest.values)
            if (other.scale ? other.label == scaled.label && (other.scale->lowest != scaled.scale->lowest || other.scale->highest != scaled.scale->highest ||
                                                                other.scale->step != scaled.scale->step || other.scale->slider != scaled.scale->slider ||
                                                                other.scale->factors != scaled.scale->factors)
                            : other.switchText() == scaled.label)
                return std::format("scale {}: {}", scaled.label, other.scale ? "its lines give different ranges, or not all end in slider" : "a switch has the same text");
        for (const ManifestEffect& effect : manifest.effects)
            if (effect.switchText() == scaled.label)
                return std::format("scale {}: a switch has the same text", scaled.label);
    }
    // Regen lines of one label share one row: one list of rates (a choice, or one rate).
    for (const ManifestValue& a : manifest.values)
        for (const ManifestValue& b : manifest.values)
            if (!a.regen.empty() && a.label == b.label && b.regen != a.regen)
                return std::format("hold {}: its regen lines give different rates, or not all are regen", a.label);
    if (!manifest.summons.empty() && !manifest.summoner)
        return "summon lines need a summoner line";
    // A row names a picture in the table, or is the id the summoner's function is given.
    const bool givesRow = manifest.summoner && std::ranges::contains(manifest.summoner->args, ManifestSummon::kRowWord);
    if (!manifest.summonTable && !givesRow && std::ranges::any_of(manifest.summons, [](const ManifestSummon& s) { return !s.row.empty(); }))
        return "summon lines with a row need a summontable line, or text:{row} among the summoner's words";
    if (manifest.inventory) // a section lacking its own lines, said as such
        for (std::size_t s = 0; s < manifest.inventory->sections.size(); ++s)
            if (const ManifestInventory& section = manifest.inventory->sections[s]; section.catalogClass.empty() || section.give.function.empty())
                return std::format("section {} needs its own catalog and give lines", s + 1);
    if (manifest.inventory && !complete(*manifest.inventory))
        return "inventory needs inventory, catalog, give and remove lines, then either inventory's array field, itemdefinition, "
                "itemcount and create (items as objects), items and handle (items as handles), rows and slots (items as rows), "
                "or carried (items by their row's name)";
    return {};
}

namespace {

// The words that start an each line's condition.
bool isCondition(const std::string& word)
{
    return word == "if" || word == "unless";
}

// A condition's last word taken off its arguments when it makes it a count: "<n", held while below n, or "m<n", and above
// m. Another word with a "<" in it is an argument. False for a count that reads wrong.
bool takeCount(ManifestEach::Condition& condition)
{
    if (condition.args.empty())
        return true;
    const std::string_view last = condition.args.back();
    const std::size_t sign = last.find('<');
    double above = 0, below = 0;
    if (sign == std::string_view::npos || (sign && !readNumber(last.substr(0, sign), above)))
        return true;
    if (!readNumber(last.substr(sign + 1), below) || !std::isfinite(below) || (sign && !(above < below)))
        return false;
    condition.below = below;
    if (sign)
        condition.above = above;
    condition.args.pop_back();
    return true;
}

// Whether a word written "Class>Function" lacks one of the two.
bool halfCall(std::string_view word)
{
    return word.starts_with('>') || word.ends_with('>');
}

// One of an each line's conditions, its words after "if" or "unless", into `condition`; "", or what the line should be.
std::string readCondition(std::span<const std::string> words, ManifestEach::Condition& condition)
{
    if (words.empty() || std::ranges::contains(words, std::string("/")))
        return "each ... if|unless <function of the object> [arguments]";
    condition.asked = words.front();
    if (auto call = libraryCall(words.front())) {
        condition.asked = call->objectClass + ">" + call->function;
        condition.args = std::move(call->args);
    }
    condition.args.insert(condition.args.end(), words.begin() + 1, words.end());
    if (!takeCount(condition))
        return "each ... if|unless <function> [arguments] [<number, or number<number]";
    if (condition.asksBits())
        return nativeBits(condition.asked) && condition.args.empty() && !condition.below
                   ? ""
                   : "each ... if|unless {this>+0x2B8>+0x29}&<bits, 1 or more>: a number of the object's";
    if (halfCall(condition.asked))
        return "each ... if|unless <Class>Function> [arguments]: a class and a function";
    return {};
}

// An each line's conditions, taken off the end of its arguments into `each`; "", or what the line should be.
std::string takeConditions(std::vector<std::string>& args, ManifestEach& each)
{
    const auto first = std::ranges::find_if(args, isCondition);
    for (auto word = first; word != args.end();) {
        const auto next = std::find_if(word + 1, args.end(), isCondition);
        ManifestEach::Condition condition{.negated = *word == "unless"};
        if (std::string why = readCondition({word + 1, next}, condition); !why.empty())
            return why;
        each.conditions.push_back(std::move(condition));
        word = next;
    }
    args.erase(first, args.end());
    return {};
}

// "near <metres> [ahead]", after the arguments and before its conditions: only the objects that close to the character (in
// front of them), the others once it comes. "", or what the line should be.
std::string takeNear(std::vector<std::string>& args, ManifestEach& each)
{
    constexpr double kMostNear = 1000; // metres: farther, the world around is not loaded anyway
    const auto whenWord = std::ranges::find_if(args, isCondition);
    const auto nearWord = std::find(args.begin(), whenWord, std::string("near"));
    if (nearWord == whenWord)
        return {};
    double metres = 0;
    const auto metresWord = nearWord + 1 != whenWord ? *(nearWord + 1) : std::string();
    each.nearAhead = whenWord - nearWord > 2 && *(whenWord - 1) == "ahead";
    if (!readNumber(metresWord, metres) || !std::isfinite(metres) || metres <= 0 || metres > kMostNear || nearWord + (each.nearAhead ? 3 : 2) != whenWord)
        return std::format("each ... near <metres, above 0, {} at most> [ahead] [if|unless ...], after the arguments", kMostNear);
    each.nearMetres = metres;
    args.erase(nearWord, whenWord);
    return {};
}

// Whether one of a line's arguments is {add*<unit>}.
bool adds(const std::vector<std::string>& args)
{
    return std::ranges::any_of(args, [](const std::string& word) { return ManifestEach::addedUnit(word).has_value(); });
}

// "amounts=<the game's own>,<another>...", among the arguments: a choice of those, {amount} the one chosen, the first
// given back when the switch goes off. "", or what the line should be.
std::string takeAmounts(std::vector<std::string>& args, ManifestEach& each)
{
    const auto amounts = syntax::takeOption(args, "amounts");
    const bool added = adds(args);
    if (added && (!each.conditions.empty() || std::ranges::contains(args, std::string("/"))))
        return "each ... {add*<unit>}: no condition, nothing after a / (given once, then taken back)";
    if (added && !each.objectClass.contains('>')) // what was given is known for one object, not for each of a class
        return "each <label> <Class>> <function> ... {add*<unit>}: one object (a class with a >)";
    if (!amounts) {
        each.restores = added;
        if (added)
            each.offArgs = args;
        return {};
    }
    const auto numbers = syntax::numbers(*amounts);
    if (!numbers || numbers->size() < 2 || (!added && !std::ranges::contains(args, ManifestEach::kAmount)) || std::ranges::contains(args, std::string("/")))
        return "each <label> <class> <function> <arguments, {amount} or {add*<unit>} among them> amounts=<the game's own>,<another>...";
    for (const float amount : *numbers)
        each.amounts.push_back(std::format("{}", amount));
    if (added && !each.multiplies())
        return "each ... {add*<unit>} amounts=1,<factor>...: factors, the game's own first";
    each.restores = true;
    each.offArgs = args;
    return {};
}

// off=<function>, the arguments' last word: another function when the switch goes off, given the arguments after "/", else
// the same ones. "", or what the line should be.
std::string takeOff(std::vector<std::string>& args, ManifestEach& each)
{
    constexpr std::string_view kOff = "off=";
    const auto off = std::ranges::find_if(args, [&](const std::string& w) { return w.starts_with(kOff); });
    if (off == args.end())
        return {};
    each.offFunction = off->substr(kOff.size());
    if (each.offFunction.empty() || halfCall(each.offFunction) || off + 1 != args.end() || !each.amounts.empty())
        return "each <label> <class> <function> [arguments] [/ arguments] off=<function> [near ...] [if|unless ...]";
    args.erase(off);
    return {};
}

// The table of items an entries= option tells: "0x<table>&0x<mask>[<entries a block>/<bytes each>].0x<the first one's place>".
std::optional<EachLoot::Entries> itemEntries(std::string_view word)
{
    constexpr std::int32_t kLargestBlock = 0x100000; // entries: more is no block's count
    const std::size_t sign = word.find('&'), open = word.find('['), slash = word.find('/'), close = word.find("].0x");
    const bool ordered = sign < open && open < slash && slash < close && close != std::string_view::npos;
    if (!ordered || !word.starts_with("0x") || !word.substr(sign + 1).starts_with("0x"))
        return std::nullopt;
    EachLoot::Entries found;
    const bool read = readNumber(word.substr(2, sign - 2), found.table, 16) && readNumber(word.substr(sign + 3, open - sign - 3), found.mask, 16) &&
                      readNumber(word.substr(open + 1, slash - open - 1), found.block) && readNumber(word.substr(slash + 1, close - slash - 1), found.stride) &&
                      readNumber(word.substr(close + 4), found.first, 16);
    const bool sound = found.table > 0 && found.table % kPointer == 0 && found.mask > 0 && found.block > 0 && found.block <= kLargestBlock &&
                       found.stride > 0 && found.stride <= kLargestEntry && found.first >= 0 && found.first <= kLargestEntry;
    return read && sound ? std::optional(found) : std::nullopt;
}

// What a word holds between its commas, as written.
std::vector<std::string> pieces(std::string_view text)
{
    std::vector<std::string> parts;
    for (const auto part : std::views::split(text, ','))
        parts.emplace_back(std::string_view(part));
    return parts;
}

// "<field>:<value of a byte>"; none when it does not read.
std::optional<EachLoot::ByteIs> byteIs(std::string_view word)
{
    const std::size_t colon = word.find(':');
    EachLoot::ByteIs asked{.field = std::string(word.substr(0, colon))};
    const bool read = colon != std::string_view::npos && colon > 0 && readNumber(word.substr(colon + 1), asked.value) && asked.value >= 0 &&
                      asked.value <= std::numeric_limits<std::uint8_t>::max();
    return read ? std::optional(std::move(asked)) : std::nullopt;
}

// full=, load= and limit=: "{pawn>+0x..}", "{exe>+0x..>+0x..}", or a field of the character's; none when it does not read.
std::optional<EachLoot::Number> lootNumber(std::string_view value)
{
    if (!value.starts_with('{'))
        return value.empty() ? std::nullopt : std::optional(EachLoot::Number{.field = std::string(value)});
    const bool exe = value.starts_with(ManifestEach::kExePath) && value.ends_with('}');
    const auto path = exe ? exePath(value.substr(ManifestEach::kExePath.size(), value.size() - ManifestEach::kExePath.size() - 1)) : pawnPath(value);
    return path ? std::optional(EachLoot::Number{.exe = exe, .path = *path}) : std::nullopt;
}

// One word of an each line's loot (EachLoot), into `loot`; false when it does not read.
bool lootWord(std::string_view name, std::string_view value, EachLoot& loot)
{
    const auto bitsInto = [&](std::optional<NativeBits>& bits) {
        const std::size_t sign = value.rfind('&'); // a condition's, from the item's entry
        if (sign != std::string_view::npos)
            bits = nativeBits(std::format("{}{}}}{}", ManifestEach::kThisPath, value.substr(0, sign), value.substr(sign)));
        return bits && bits->path.size() == 1;
    };
    if (name == "loot") {
        const auto source = loot::sourceNamed(value);
        loot.source = source.value_or(0);
        return source.has_value();
    }
    const auto listed = [](std::string_view list) { // names with a comma between, '_' for a space; none when one is empty
        std::vector<std::string> names = pieces(list);
        if (std::ranges::any_of(names, &std::string::empty))
            names.clear();
        for (std::string& name : names)
            std::ranges::replace(name, '_', ' ');
        return names;
    };
    if (name == "item" || name == "owned" || name == "combat" || name == "at") {
        (name == "item" ? loot.item : name == "owned" ? loot.owned : name == "at" ? loot.at : loot.combat) = value;
        const std::size_t arrow = name == "combat" ? value.find('>') : std::string_view::npos; // "Class>field"
        return !value.empty() && arrow != 0 && arrow != value.size() - 1;
    }
    if (name == "type") {
        const auto one = listed(value);
        loot.type = one.empty() ? "" : one.front();
        return one.size() == 1;
    }
    if (name == "money")
        return (loot.money = byteIs(value)).has_value();
    if (name == "open" || name == "leave") { // names as written: a '_' is maybe the game's own
        auto& words = name == "open" ? loot.open : loot.leave;
        words = pieces(value);
        return !words.empty() && std::ranges::none_of(words, &std::string::empty);
    }
    if (name == "types") {
        loot.types = listed(value);
        return !loot.types.empty();
    }
    if (name == "grades") {
        const std::size_t colon = value.find(':');
        loot.gradeField = value.substr(0, colon);
        loot.grades = colon == std::string_view::npos ? std::vector<std::string>{} : listed(value.substr(colon + 1));
        return !loot.gradeField.empty() && !loot.grades.empty();
    }
    if (name == "items" && !value.starts_with(ManifestEach::kThisPath)) {
        loot.rows = value; // an object's field, then its list's
        return EachLoot::held(value).whole();
    }
    if (name == "items") {
        const std::size_t slash = value.rfind('/');
        const auto path = slash == std::string_view::npos ? std::nullopt : thisPath(value.substr(0, slash));
        loot.items = path.value_or(std::vector<std::int32_t>{});
        return path && readNumber(value.substr(slash + 1), loot.stride) && loot.stride >= 4 && loot.stride <= kLargestEntry;
    }
    if (name == "entries") {
        const auto entries = itemEntries(value);
        loot.entries = entries.value_or(EachLoot::Entries{});
        return entries.has_value();
    }
    if (name == "id") {
        const auto id = numberedText(value);
        loot.id = id.value_or(NumberedText{});
        return id && id->path.size() == 1;
    }
    if (name == "needs")
        return bitsInto(loot.needs);
    if (name == "load" || name == "limit") {
        const EachLoot::Held held = EachLoot::held(value); // a function is an object of theirs', which the path names
        return (!held.answered || held.whole()) && ((name == "load" ? loot.load : loot.limit) = lootNumber(value)).has_value();
    }
    if (name == "count") {
        const auto path = offsetSteps(value);
        loot.count = path ? EachLoot::Number{.path = *path} : EachLoot::Number{.field = std::string(value)};
        return path ? path->size() == 1 : !value.empty() && !value.starts_with('+');
    }
    if (name == "quest")
        return (loot.allQuest = value == EachLoot::kAlways) || (loot.questIs = byteIs(value)) || bitsInto(loot.quest);
    loot.full = lootNumber(value); // full=
    return loot.full && !loot.full->exe;
}

// The words of a line with loot=, taken from its arguments. "", or what the line should be.
std::string takeLoot(std::vector<std::string>& args, ManifestEach& each)
{
    constexpr std::string_view kWords[] = {"loot", "item", "type", "types", "owned", "grades", "combat", "items", "entries", "id", "needs", "quest", "full",
                                             "money", "leave", "at", "open", "count", "load", "limit"};
    if (std::ranges::none_of(args, [](const std::string& w) { return w.starts_with("loot="); }))
        return {};
    EachLoot loot;
    std::set<std::string_view> given;
    bool good = true;
    std::erase_if(args, [&](const std::string& word) {
        const std::size_t equal = word.find('=');
        const auto name = std::ranges::find(kWords, std::string_view(word).substr(0, equal));
        if (equal == std::string::npos || name == std::end(kWords))
            return false;
        good = good && given.insert(*name).second && lootWord(*name, std::string_view(word).substr(equal + 1), loot);
        loot.words.push_back(word);
        return true;
    });
    const auto any = [&](std::initializer_list<std::string_view> names) { return std::ranges::any_of(names, [&](auto n) { return given.contains(n); }); };
    good = good && loot.load.has_value() == loot.limit.has_value() && (!loot.load || loot.full) &&
           (!loot.count || loot.count->native() == !loot.items.empty()); // from a native entry, or a field
    const bool one = given.contains("item") + given.contains("type") + loot.allQuest == 1; // what tells the item
    const bool item = one && !any({"items", "entries", "id", "needs", "money", "leave", "at", "open"}) && !loot.quest && !(loot.questIs && !given.contains("item")) &&
                      (given.contains("item") || !any({"types", "grades"})) && !each.function.starts_with("exe:");
    const std::size_t arrow = each.function.find('>'); // "Bag>Take": a function of the character's, or of a class's
    // The arguments in one word, "with=<a>,<b>": as if written apart. Native code's are takeNative's.
    std::vector<std::string> with;
    if (!loot.rows.empty() && !args.empty() && args.front().starts_with(ManifestEach::kWith)) {
        with = pieces(std::string_view(args.front()).substr(ManifestEach::kWith.size()));
        args.erase(args.begin());
        args.insert(args.begin(), with.begin(), with.end());
    }
    const auto itemWord = [](const std::string& word) { return word == ManifestEach::kItem || ManifestEach::inWord(word, ManifestEach::kItemAsked); };
    const auto cut = [](const std::string& word) { // begun as one of a row's words, and not one
        return std::ranges::any_of(std::initializer_list<std::string_view>{ManifestEach::kItemAsked, ManifestEach::kItemField, ManifestEach::kPawnField},
                                   [&](auto opening) { return word.starts_with(opening) && !ManifestEach::inWord(word, opening); });
    };
    const bool rows = !loot.rows.empty() && std::ranges::none_of(args, cut) && given.contains("item") && !any({"type", "entries", "id", "needs"}) && !loot.allQuest && !loot.quest &&
                      !(loot.full && loot.full->native()) && arrow > 0 && arrow != std::string::npos && arrow + 1 < each.function.size() &&
                      std::ranges::count_if(args, itemWord) == 1;
    const bool bag = !loot.items.empty() && given.contains("entries") && given.contains("id") && !loot.allQuest && !loot.questIs && !(loot.full && !loot.full->native()) &&
                     !any({"item", "type", "types", "owned", "grades", "money", "leave", "at", "open"}) &&
                     each.function.starts_with(ManifestEach::kExe);
    if (!good || (!item && !rows && !bag))
        return "each <label> <class> <function> [arguments] loot=<ground|bodies|plants|chests> item=<field> [types=<group>,...] "
               "[grades=<field>:<name>,...] [quest=<field>:<value>] or type=<group>, or quest=always, [owned=<field>] [combat=<field of the "
               "character>] [full=<field of the character> [load=<number> limit=<number>]] [count=<field>] near <metres>; or "
               "each <label> <class> <field of the character, or class>><function> <arguments, or with=<a>,<b>, {item} or {item><function>} among them, {bag}, "
               "{item/<field>}, {pawn/<field>}> loot=<ground|bodies|plants|chests> items=<field>/<list, or function()> item=<field of a row> "
               "[open=<function>,<argument>...] [types=...] [grades=...] [money=<field>:<value>] [quest=<field>:<value>] [owned=...] "
               "[leave=<field>,...] [at=<field>] [combat=...] [full=<field of the character> [load=... limit=...]] [count=<field of a row>] near <metres>; or "
               "each <label> <class> exe:0x<address> with=<..., {item} among them> loot=<ground|bodies|plants|chests> items={this>+0x..}/<bytes apart> "
               "entries=0x<table>&0x<mask>[<entries a block>/<bytes each>].0x<first> id=+0x<at>@0x<table>/<bytes each> "
               "[needs=+0x<at>&<bits>] [quest=+0x<at>&<bits>] [full={pawn>+0x..} [load=... limit=...]] [count=+0x<at>] near <metres>, "
               "a number: {pawn>+0x..}, {exe>+0x..>+0x..} or a field of the character";
    each.withWord = !with.empty();
    each.loot = std::move(loot);
    return {};
}

// Whether a word can be given to native code (ManifestEach::kExe).
bool nativeWord(const std::string& word)
{
    std::int64_t number = 0;
    return word == ManifestEach::kPawn || word == ManifestEach::kOut || word == "true" || word == "false" || pawnPath(word) || thisPath(word) ||
           exeAddress(word) || readNumber(word, number);
}

// The arguments of a line calling native code, one word "with=<a>,<b>", into `each`; "", or what the line should be.
std::string takeNative(const std::vector<std::string>& args, ManifestEach& each)
{
    if (args.size() == 1 && args[0].starts_with(ManifestEach::kWith))
        each.onArgs = pieces(std::string_view(args[0]).substr(ManifestEach::kWith.size()));
    const bool read = args.empty() || !each.onArgs.empty();
    const auto item = std::ranges::count(each.onArgs, ManifestEach::kItem);
    if (each.loot && item != 1)
        return "each ... loot=<source>: {item} once among the call's words";
    if (exeAddress(each.function) && read && each.onArgs.size() <= ManifestEach::kMostNative &&
        std::ranges::all_of(each.onArgs, [&](const std::string& word) { return nativeWord(word) || (each.loot && word == ManifestEach::kItem); }))
        return {};
    return std::format("each <label> <class> exe:0x<address> [with=<{} at most, a comma between: a whole number, true, false, {{pawn}}, "
                       "{{pawn>+0x..}}, {{this>+0x..}}, exe:0x<address> or out>]",
                       ManifestEach::kMostNative);
}

// What follows an each line's function: its arguments, those for off, its options and its condition, into `each`. "", or
// what the line should be.
std::string readEach(std::vector<std::string> args, ManifestEach& each)
{
    // A condition asked of a library, in one word: unless=Class>Function(<word>,<word>...).
    for (const std::string option : {"if=", "unless="})
        if (const auto at = std::ranges::find_if(args, [&](const std::string& w) { return w.starts_with(option); }); at != args.end()) {
            const std::string call = at->substr(option.size());
            if (!libraryCall(call))
                return "each ... " + option + "<Class>><Function>(<word>,<word>...)";
            *at = option.substr(0, option.size() - 1);
            args.insert(at + 1, call);
        }
    // "when" was this line's condition word: read as an argument now, it would call the game with it.
    if (std::ranges::contains(args, std::string("when")))
        return "each ... if|unless <function of the object>: \"when\" is no longer read";
    if (const std::size_t plus = each.objectClass.find('+'); plus != std::string::npos && (plus == 0 || plus + 1 != each.objectClass.size()))
        return "each <label> <class>+: the + last, for every class deriving from it";
    if (std::ranges::any_of(args, [](const std::string& w) { return w.starts_with(ManifestEach::kPawnPath) && !pawnPath(w); }))
        return "each ...: a number of the character's is written {pawn>+0x230>+0x90>+0x44}";
    if (std::ranges::any_of(args, [](const std::string& w) { return w.starts_with(ManifestEach::kThisPath) && w.ends_with('}') && !thisPath(w); }))
        return "each ...: a number of the object's is written {this>+0x230>+0x90>+0x44}";
    if (std::string why = takeLoot(args, each); !why.empty())
        return why;
    if (halfCall(each.function))
        return "each <label> <class> <Class>><Function> [arguments]: a class and a function, in one word";
    if (std::string why = takeNear(args, each); !why.empty())
        return why;
    if (each.loot && each.nearMetres <= 0)
        return "each ... loot=<source>: near <metres> after the call and its words";
    if (std::string why = takeConditions(args, each); !why.empty())
        return why;
    if (each.function.starts_with("exe:")) // and not kExe: one badly written is refused, not taken for a function's name
        return takeNative(args, each);
    if (std::string why = takeAmounts(args, each); !why.empty())
        return why;
    if (std::string why = takeOff(args, each); !why.empty())
        return why;
    const auto slash = std::ranges::find(args, std::string("/"));
    each.onArgs.assign(args.begin(), slash);
    if (slash != args.end()) {
        each.restores = true;
        each.offArgs.assign(slash + 1, args.end());
    } else if (!each.offFunction.empty()) {
        each.restores = true;
        each.offArgs = each.onArgs;
    }
    return {};
}

// Whether a path that looks like a library's function (an opening parenthesis: no field has one) reads as such a call.
bool pathReads(const std::string& path)
{
    return !path.contains('(') || libraryCall(path);
}

// A mark line's row: what it shows, and which objects it shows; none when a word of it does not read.
std::optional<ManifestDetect> detectOf(const syntax::Row& row)
{
    std::string ignored; // the row was read with its flags checked
    ManifestDetect detect{syntax::markSide(row, ignored).value_or(syntax::MarkSide{})};
    detect.label = row.label;
    detect.treasure = row.flags.contains("treasure");
    detect.onMap = row.flags.contains("map");
    detect.held = row.flags.contains("held");
    detect.icon = row.option("icon");
    std::istringstream parts{row.payload};
    bool good = parts >> detect.objectClass && !detect.objectClass.starts_with('|') &&
                !detect.objectClass.ends_with('|') && !detect.objectClass.contains("||"); // no empty class name
    const auto byte = [](int value) { return 0 <= value && value <= 255; }; // a state or rarity is a byte's value
    for (std::string word; good && parts >> word;) {
        std::string range;
        ManifestDetect::Condition condition;
        const auto path = std::ranges::find(kDetectPaths, word, [](const auto& option) { return std::string_view(option.first); });
        if (path != std::end(kDetectPaths)) {
            good = static_cast<bool>(parts >> detect.*(path->second));
        } else if (word == "state" && parts >> condition.path >> range) {
            const std::size_t dash = range.find('-');
            // Each bound a whole number, nothing after it: "2-4x" is refused.
            const std::string_view bounds = range;
            const bool flag = range == "true" || range == "false"; // a bool's state is written 1-1 or 0-0: no object has that name
            const bool named = dash == std::string::npos && !flag && !('0' <= range.front() && range.front() <= '9');
            if (named)
                condition.still = range;
            good = named || (dash != std::string::npos && readNumber(bounds.substr(0, dash), condition.min) &&
                   readNumber(bounds.substr(dash + 1), condition.max) && byte(condition.min) &&
                   byte(condition.max) && condition.min <= condition.max);
            detect.conditions.push_back(std::move(condition));
        } else if (word == "loot") {
            good = parts >> detect.lootPath >> detect.lootTable && detect.lootTable.starts_with('/');
        } else if (word == "lootmoney") {
            good = static_cast<bool>(parts >> detect.lootMoneyPath >> detect.lootMoneyName);
        } else if (word == "lootitem") {
            std::string item;
            good = static_cast<bool>(parts >> item);
            detect.lootItems.push_back(std::move(item));
        } else if (word == "named" && parts >> condition.path >> condition.name) {
            detect.conditions.push_back(std::move(condition));
        } else if (word == "tagged" && parts >> condition.path >> condition.tag) {
            detect.conditions.push_back(std::move(condition));
        } else if (word == "own" && parts >> condition.path) {
            condition.own = true;
            detect.conditions.push_back(std::move(condition));
        } else if (word == "quest") {
            good = static_cast<bool>(parts >> detect.rarityQuest) && byte(detect.rarityQuest);
        } else if (word == "lowest") {
            good = static_cast<bool>(parts >> detect.rarityLowest) && byte(detect.rarityLowest);
        } else if (word == "highest") {
            good = static_cast<bool>(parts >> detect.rarityHighest) && byte(detect.rarityHighest);
        } else if (word == "bar" && parts >> detect.barPath >> detect.barMaxPath) {
            good = pathReads(detect.barPath) && pathReads(detect.barMaxPath);
        } else if (word == "posture" && parts >> detect.posturePath >> detect.postureMaxPath) {
            good = pathReads(detect.posturePath) && pathReads(detect.postureMaxPath);
        } else {
            good = false;
        }
    }
    if (!detect.posturePath.empty() && detect.barPath.empty()) // drawn under the bar
        good = false;
    // the overlay's drawings: another name (a typo) would silently show a ring
    if (!detect.icon.empty() && !knownIcon(detect.icon))
        good = false;
    if (detect.lootPath.empty() != detect.lootItems.empty() || (!detect.lootMoneyPath.empty() && detect.lootPath.empty()))
        good = false; // loot and its items go together; lootmoney with them
    // A title by its number in the game's table of texts, or by a key; what is held is known by that number, or by the loot
    if (detect.held && detect.lootPath.empty() && !numberedText(detect.titlePath))
        good = false;
    if (detect.titlePath.contains('@') && !numberedText(detect.titlePath) && !keyedTitle(detect.titlePath))
        good = false;
    if (std::ranges::any_of(detect.conditions, [](const auto& c) { return c.own && c.path == ManifestDetect::kTitle; }) && !keyedTitle(detect.titlePath))
        good = false; // only a text by its key is there or not
    for (const ManifestDetect::Condition& condition : detect.conditions)
        if (condition.path.contains(NumberedText::kTable) && (condition.name.empty() || !numberedText(condition.path)))
            good = false; // names only are compared there
    return good ? std::optional(std::move(detect)) : std::nullopt;
}

// choice <label> <option> <class> <field, or 0xOFFSET:i8|i32|i64> <number>, or
// choice <label> factors=<factors> <class> <field> [where ...]: the field's own value times the factor chosen. None: `why`.
std::optional<ManifestChoice> choiceOf(std::string_view remaining, std::string& why)
{
    const auto refuse = [&](std::string_view usage) {
        why = usage;
        return std::nullopt;
    };
    ManifestChoice choice;
    std::string extra;
    bool parsed = takeWord(remaining, choice.set.label) && takeWord(remaining, choice.option);
    const bool byFactors = parsed && choice.option.starts_with(kFactorsPrefix);
    if (byFactors) {
        choice.option.erase(0, kFactorsPrefix.size());
        choice.set.value = kTimesChoice;
    }
    parsed = parsed && takeWord(remaining, choice.set.objectClass) && takeWord(remaining, choice.set.field) &&
             (byFactors || (takeWord(remaining, choice.set.value) && choice.set.value != kTimesChoice));
    // A factors line may choose among a container's elements (where ...); an option's line takes no where.
    parsed = parsed && (!byFactors || takeWhere(remaining, choice.set)) && !takeWord(remaining, extra);
    // A field by offset: well formed, and given a whole number (the bytes written).
    const std::string& value = choice.set.value;
    std::int64_t given = 0;
    const bool numeric = readNumber(value, given);
    // The times form: its option the factors, its field by name, or in a table of the executable (class exe).
    const bool times = parsed && value == kTimesChoice;
    if (times) {
        const auto factors = syntax::factorsDownToZero(choice.option);
        if (!factors || (choice.set.inExe() ? !exeField(choice.set.field) : choice.set.field.starts_with("0x")))
            return refuse("choice <label> factors=<1,1.5,2> <class> <field by name>, or exe 0xTABLE[/STRIDE].0xPOINTER>0xPLACE:half (or :i32, :float, :1/float)");
        choice.factors = *factors;
    }
    if (!parsed || (!times && (choice.set.inExe() || (choice.set.field.starts_with("0x") && (!rawField(choice.set.field) || !numeric)))))
        return refuse("choice <label> <option> <class> <field, or 0xOFFSET:i8|i32|i64> <number>, or "
                            "choice <label> factors=<factors> <class> <field> [where <field>=<names>]");
    return choice;
}

// A hostiles line of the native form: <+0x offsets> exe:0x<address> enemies=<most> [friends=<least>].
std::optional<ManifestAttitude> attitudeOf(std::string_view rest)
{
    std::string ignored; // the caller says how the line is written
    const auto line = syntax::setting(rest, ignored);
    if (!line || line->words.size() != 2 || !line->flags.empty())
        return std::nullopt;
    const auto path = offsetSteps(line->words[0]);
    const auto function = exeAddress(line->words[1]);
    ManifestAttitude read;
    if (!path || !function || !readNumber(line->option("enemies"), read.enemies))
        return std::nullopt;
    if (line->options.contains("friends") && (!readNumber(line->option("friends"), read.friends.emplace()) || *read.friends <= read.enemies))
        return std::nullopt;
    if (line->options.size() != (read.friends ? 2u : 1u)) // another option
        return std::nullopt;
    read.path = *path, read.function = *function;
    return read;
}

// Names with '|' between them.
std::vector<std::string> apart(std::string_view word)
{
    std::vector<std::string> names;
    for (const auto name : std::views::split(word, '|'))
        names.emplace_back(name.begin(), name.end());
    return names;
}

// bends=: the most degrees, then bones.
bool readBends(const std::vector<std::string>& words, ManifestEyes::Bends& bends)
{
    constexpr double kMost = 90; // degrees: more, the back would be folded again
    if (words.size() != 5 || !readNumber(words[0], bends.most) || !(bends.most > 0 && bends.most <= kMost))
        return false;
    bends.eyes = words[1], bends.back = apart(words[2]), bends.head = words[3], bends.carried = apart(words[4]);
    return !bends.eyes.empty() && !bends.back.empty() && !bends.head.empty() && !bends.carried.empty() &&
           std::ranges::none_of(bends.back, &std::string::empty) && std::ranges::none_of(bends.carried, &std::string::empty);
}

// Options of a hold line with behind= (ManifestEyes::Behind): the place, the materials' numbers, what the body wears, how it bends.
bool readBehind(const syntax::Setting& line, ManifestEyes& eyes)
{
    constexpr double kFurthest = 1000; // cm: further, the character is lost from sight
    const std::vector<std::string> place = syntax::listed(line, "behind"), shades = syntax::listed(line, "shades"), worn = syntax::listed(line, "wears");
    ManifestEyes::Behind& behind = eyes.behind.emplace();
    if (place.size() != 3 || !readNumber(place[0], behind.back) || !readNumber(place[1], behind.right) || !readNumber(place[2], behind.up) ||
        !(behind.back > 0 && behind.back <= kFurthest) || !(std::abs(behind.right) <= kFurthest) || !(std::abs(behind.up) <= kFurthest))
        return false;
    for (const std::string& word : shades) {
        ManifestEyes::Shade shade;
        std::string where, number;
        if (!syntax::halves(word, where, number) || !readNumber(number, shade.value) || !std::isfinite(shade.value))
            return false;
        const std::size_t dot = where.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == where.size())
            return false;
        shade.collection = where.substr(0, dot), shade.name = where.substr(dot + 1);
        eyes.shades.push_back(std::move(shade));
    }
    for (const std::string& word : worn) {
        const std::size_t from = word.find_first_not_of(" \t\n"); // one on each line of the manifest
        if (from == std::string::npos)
            return false;
        const std::string item = word.substr(from);
        ManifestEyes::Worn wears;
        std::string bodies;
        if (!syntax::halves(item, wears.asset, bodies))
            wears.asset = item;
        wears.bodies = apart(bodies);
        const std::size_t slash = wears.asset.rfind('/');
        if (!wears.asset.starts_with('/') || slash == 0 || slash + 1 == wears.asset.size() || wears.asset.find_first_of(".: ") != std::string::npos ||
            std::ranges::any_of(wears.bodies, &std::string::empty))
            return false;
        wears.asset += "." + wears.asset.substr(slash + 1);
        eyes.worn.push_back(std::move(wears));
    }
    for (const std::string& word : syntax::listed(line, "shrinks")) {
        ManifestEyes::Shrunk shrunk;
        std::string scale;
        if (!syntax::halves(word, shrunk.widget, scale) || !readNumber(scale, shrunk.scale) || !(shrunk.scale > 0 && shrunk.scale <= 1))
            return false;
        eyes.shrunk.push_back(std::move(shrunk));
    }
    if (line.options.contains("shrinks") && eyes.shrunk.empty())
        return false;
    if (line.options.contains("bends") && !readBends(syntax::listed(line, "bends"), eyes.bends))
        return false;
    return !(line.options.contains("shades") && shades.empty()) && !(line.options.contains("wears") && worn.empty());
}

// A hold line with eyes= or behind= (ManifestEyes), after its page; none, `why` maybe saying more, when it does not read.
std::optional<ManifestEyes> eyesOf(std::string_view words, std::string& why)
{
    constexpr int kMostSlots = 400;      // more functions than any player's class has
    constexpr double kFurthest = 50;     // cm: further from the head, no longer its eyes
    static constexpr std::initializer_list<std::string_view> kInside{"view", "eyes", "hide", "facing", "with", "unless"};
    static constexpr std::initializer_list<std::string_view> kOutside{"view", "behind", "shades", "wears", "bends", "shrinks", "with", "unless"};
    const auto line = syntax::setting(words, why);
    const bool outside = line && line->options.contains("behind");
    if (!line || line->words.size() != 1 ||
        std::ranges::any_of(line->flags, [&](const std::string& flag) { return flag != kProjection && (outside || flag != kHeadless); }))
        return std::nullopt;
    for (const auto& [name, value] : line->options)
        if (!std::ranges::contains(outside ? kOutside : kInside, name))
            return std::nullopt;
    ManifestEyes eyes{.label = line->words[0], .projection = line->flags.contains(std::string(kProjection)),
                      .headless = line->flags.contains(std::string(kHeadless))};
    if (!readNumber(line->option("view"), eyes.slot) || eyes.slot < 0 || eyes.slot > kMostSlots)
        return std::nullopt;
    if (const std::vector<std::string> place = syntax::listed(*line, "eyes"); outside) {
        if (!readBehind(*line, eyes))
            return std::nullopt;
    } else if (place.size() != 3 || !readNumber(place[1], eyes.ahead) || !readNumber(place[2], eyes.up) || !(std::abs(eyes.ahead) <= kFurthest) ||
               !(std::abs(eyes.up) <= kFurthest)) {
        return std::nullopt;
    } else {
        eyes.bone = place[0];
    }
    eyes.hidden = syntax::listed(*line, "hide");
    eyes.filmed = syntax::listed(*line, "unless");
    if ((line->options.contains("hide") && eyes.hidden.empty()) || (line->options.contains("unless") && eyes.filmed.empty()))
        return std::nullopt;
    if (line->options.contains("facing")) {
        const std::vector<std::string> call = syntax::listed(*line, "facing");
        if (call.size() < 3)
            return std::nullopt;
        eyes.facing = {.part = call[0], .take = call[1], .giveBack = call.back(), .args = {call.begin() + 2, call.end() - 1}};
    }
    for (const std::string& word : syntax::listed(*line, "with")) {
        const bool value = !word.starts_with('!');
        eyes.held.push_back({value ? word : word.substr(1), value});
        if (eyes.held.back().path.empty())
            return std::nullopt;
    }
    if (line->options.contains("with") && eyes.held.empty())
        return std::nullopt;
    return eyes;
}

// What an enemies line says after kill: the character's own function and its arguments, or library calls.
std::vector<ManifestCall> killOf(std::istream& parts)
{
    const std::vector<std::string> words{std::istream_iterator<std::string>(parts), {}};
    if (words.empty() || !words[0].contains('('))
        return words.empty() ? std::vector<ManifestCall>{} : std::vector{ManifestCall{"", words[0], {words.begin() + 1, words.end()}}};
    std::vector<ManifestCall> calls;
    for (const std::string& word : words) {
        auto call = libraryCall(word);
        if (!call)
            return {};
        calls.push_back(std::move(*call));
    }
    return calls;
}

// enemies <class> <health path> [tagged ...] [only] [once] [kill <function> <arguments>]; none when a word does not read.
std::optional<ManifestEnemies> enemiesOf(const std::string& rest)
{
    std::istringstream parts(rest);
    ManifestEnemies enemies;
    bool good = static_cast<bool>(parts >> enemies.setClass >> enemies.health);
    for (std::string word; good && parts >> word;) {
        if (word == "tagged" && enemies.tag.empty())
            good = parts >> enemies.tagPath >> enemies.tag && !enemies.tag.empty();
        else if (word == "only")
            enemies.listOnly = true;
        else if (word == "once")
            enemies.killOnce = true;
        else if (word == "kill")
            good = !(enemies.kill = killOf(parts)).empty();
        else
            good = false;
    }
    // A health a function answers cannot be set to 0 by writing it: the line says how one dies.
    good = good && pathReads(enemies.health) && (!libraryCall(enemies.health) || !enemies.kill.empty());
    // once says how kill is called, for summons removed; it needs only, whose line has no Super damage (that hits
    // a dying enemy again each 300 ms, which would start the game's death over).
    good = good && !(enemies.killOnce && (enemies.kill.empty() || !enemies.listOnly));
    return good ? std::optional(std::move(enemies)) : std::nullopt;
}

constexpr std::string_view kHexDigits = "0123456789ABCDEFabcdef";
constexpr std::string_view kSpaces = " \t\r\n"; // a line may go on in the next one

// Whether the text ends with that word, one space or more after it.
bool endsWithWord(std::string_view text, std::string_view word)
{
    const std::string_view written = text.substr(0, text.find_last_not_of(kSpaces) + 1);
    return written.size() < text.size() && written.ends_with(word) &&
           (written.size() == word.size() || kSpaces.contains(written[written.size() - word.size() - 1]));
}

// Each address of the executable in words of the manifest, as every line writes one ("exe:0x..", "{exe>+0x..", "@0x..",
// "entries=0x..", "exe=0x..", the word exe then "0x.." or "+0x.."): `visit(where its digits start, how many, the address)`.
template <typename Visit>
void eachExeAddress(std::string_view words, Visit visit)
{
    constexpr std::array<std::string_view, 5> kBefore{"exe:", "exe>", "@", "entries=", "exe="};
    constexpr std::string_view kHex = "0x";
    for (std::size_t at = 0; (at = words.find(kHex, at)) != std::string_view::npos;) {
        std::string_view before = words.substr(0, at);
        const std::size_t digits = at + kHex.size();
        at = std::min(words.find_first_not_of(kHexDigits, digits), words.size());
        if (before.ends_with('+'))
            before.remove_suffix(1);
        const bool inExe = endsWithWord(before, kInExecutable) ||
                           std::ranges::any_of(kBefore, [&](std::string_view mark) { return before.ends_with(mark); });
        std::uint32_t address = 0;
        if (inExe && readNumber(words.substr(digits, at - digits), address, 16))
            visit(digits, at - digits, address);
    }
}

std::optional<ExeBase> exeBaseOf(const std::string& rest, const std::vector<ExeBase>& before, std::string& why)
{
    constexpr std::string_view kAddress = "exe=0x", kThen = "then=";
    constexpr int kFurthest = 255; // bytes into a function
    ExeBase line;
    std::string others; // a base line's own words
    for (const std::string& word : syntax::wordsOf(rest)) {
        if (word.starts_with(kAddress)) {
            if (!readNumber(std::string_view(word).substr(kAddress.size()), line.address, 16))
                return std::nullopt;
        } else if (word.starts_with(kThen)) {
            if (!readNumber(std::string_view(word).substr(kThen.size()), line.then.emplace()) || *line.then < 0 || *line.then > kFurthest) {
                why = "then= is a number of bytes, 0 to 255";
                return std::nullopt;
            }
        } else {
            others += (others.empty() ? "" : " ") + word;
        }
    }
    const auto base = memory::baseOf(others, {}, why);
    if (!base || !line.address)
        return std::nullopt;
    static_cast<memory::Base&>(line) = *base;
    if (std::ranges::any_of(before, [&](const ExeBase& other) { return other.name == line.name || other.address == line.address; })) {
        why = line.name + ": its name or its address given twice";
        return std::nullopt;
    }
    return line;
}

// What is wrong between the exe= bases and the addresses the other lines name (`used`): "" when nothing is.
std::string exeBasesError(const std::vector<ExeBase>& bases, std::set<std::uint32_t> used)
{
    for (const ExeBase& base : bases)
        if (!used.erase(base.address))
            return std::format("base {}: no line names exe=0x{:X}", base.name, base.address);
    if (!bases.empty() && !used.empty())
        return std::format("0x{:X}, an address of the executable, has no base line with exe= when others have", *used.begin());
    return {};
}

} // namespace

std::optional<double> ManifestEach::addedUnit(std::string_view word)
{
    constexpr std::string_view kAdd = "{add*";
    double unit = 0;
    if (!word.starts_with(kAdd) || !word.ends_with('}') || !readNumber(word.substr(kAdd.size(), word.size() - kAdd.size() - 1), unit) || !std::isfinite(unit) || unit == 0)
        return std::nullopt;
    return unit;
}

std::optional<ManifestCall> libraryCall(std::string_view text)
{
    const std::size_t open = text.find('('), arrow = text.substr(0, open).find('>');
    if (open == std::string_view::npos || arrow == std::string_view::npos || !text.ends_with(')'))
        return std::nullopt;
    ManifestCall call{std::string(text.substr(0, arrow)), std::string(text.substr(arrow + 1, open - arrow - 1)), {}};
    const std::string_view words = text.substr(open + 1, text.size() - open - 2);
    const auto parts = words.empty() ? std::vector<std::string_view>{} : syntax::commaParts(words);
    if (call.objectClass.empty() || call.function.empty() || !parts)
        return std::nullopt;
    call.args.assign(parts->begin(), parts->end());
    return call;
}

std::string movedTo(std::string_view text, const std::map<std::uint32_t, std::uint32_t>& found)
{
    std::string moved; // one buffer, the caller's to wipe: none freed with a sealed manifest's text in it
    moved.reserve(text.size() * 2);
    std::size_t copied = 0;
    eachExeAddress(text, [&](std::size_t at, std::size_t digits, std::uint32_t address) {
        const auto there = found.find(address);
        if (there == found.end())
            return;
        moved += text.substr(copied, at - copied);
        moved += std::format("{:X}", there->second);
        copied = at + digits;
    });
    moved += text.substr(copied);
    return moved;
}

bool namesLost(const Manifest& manifest, std::string_view words)
{
    bool lost = false;
    eachExeAddress(words, [&](std::size_t, std::size_t, std::uint32_t address) { lost = lost || std::ranges::contains(manifest.lost, address); });
    return lost;
}

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    const auto read = syntax::lines(text, error);
    if (!read)
        return std::nullopt;
    Manifest manifest;
    std::set<std::uint32_t> exeAddresses; // those the lines name, but for the base lines
    for (const syntax::Line& line : *read) {
        const int number = line.number;
        const auto bad = [&](std::string_view why) {
            error = syntax::at(number, why);
            return std::nullopt;
        };
        const bool catalogSection = line.kind == "section" && line.rest.empty(); // alone, it opens an inventory's catalog section
        if (!catalogSection && syntax::headerLine(line, manifest, error)) {
            if (!error.empty())
                return std::nullopt;
            if (line.kind == "build") { // build <id> [the version its publisher gives it]
                std::string id;
                syntax::firstWord(line.rest, id, manifest.buildVersion);
                manifest.build = id;
            }
            continue;
        }
        std::string key = line.kind;
        std::string rest = line.rest;
        if (key != "base")
            eachExeAddress(rest, [&](std::size_t, std::size_t, std::uint32_t address) { exeAddresses.insert(address); });
        // The older map keys are only this reader's inner names now: a manifest says "map <aspect>".
        static const std::set<std::string, std::less<>> kInnerMapKeys = {"mapplaces", "mapplace", "maptravel", "mapproject", "maplabel",
                                                                         "mapregions", "mappins", "mappin", "marker"};
        if (kInnerMapKeys.contains(key))
            return bad(std::format("unknown line kind \"{}\" (the map's lines are \"map <aspect> ...\")", key));
        // A row on the World page: "world" right after its kind (a button reads it itself: syntax::row). Taken off here,
        // and the row's label (its first word) kept in the World page's list once the line is read.
        std::string worldLabel;
        if (kPageableKinds.contains(key) && rest.starts_with("world ")) {
            rest.erase(0, std::string_view("world ").size());
            // Its row is named by its text: "Infinite <label>" for a bare one, which the page's list would not find.
            if (key == "hold" && !rest.starts_with('"'))
                return bad("hold world \"<label>\" ...: the label quoted, the switch's whole text");
            std::string after;
            syntax::firstWord(rest, worldLabel, after);
        }
        // The summoner's aspects: "summoner table|remove ...", read by the code of their inner kinds (summontable,
        // unsummon), which a manifest may not write itself.
        if (key == "summontable" || key == "unsummon")
            return bad(std::format("unknown line kind \"{}\" (now \"summoner table|remove ...\")", key));
        if (std::string aspect, after; key == "summoner" && syntax::firstWord(rest, aspect, after) && (aspect == "table" || aspect == "remove"))
            key = aspect == "table" ? "summontable" : "unsummon", rest = after;
        if (key == "map") { // read as the older line, its errors in the map line's words
            std::string why;
            const auto older = olderMapLine(rest, why);
            if (!older)
                return bad(why);
            if (!readMapLine(older->first, older->second, manifest))
                return bad(mapRefusal(rest.substr(0, rest.find(' ')))); // its first word: olderMapLine read it
            continue;
        }
        if (std::string_view words = rest; key == "hold" && syntax::takeMenuPage(words)) {
            std::string why;
            auto eyes = manifest.eyes ? std::nullopt : eyesOf(words, why);
            if (!eyes)
                return bad("hold pausewand <label> view=<slot> [+projection] eyes=<bone>,<cm ahead>,<cm up> [+headless] [hide=<part>,...] [facing=<part>,<function>,<arguments>,<function>] [with=<bool>,!<bool>,...] [unless=<bool or Function()>,...], or behind=<cm back>,<cm right>,<cm up> [shades=<collection>.<name>:<number>,...] [wears=<mesh>[:<body>|<body>...],...] [bends=<most degrees>,<the eyes' bone>,<back bone>|...,<head bone>,<carried bone>|...] [shrinks=<widget class>:<scale>,...] in place of eyes=, hide= and facing=, once" + (why.empty() ? why : ": " + why));
            manifest.eyes = std::move(eyes);
            continue;
        }
        // The rows of the grammar every engine shares (core/manifest_syntax): their page, label, options and flags read
        // here. A mark or an effect is read from the row; a button and a held value by parseCommand and parseValue, given
        // the label back first (quoted when it was: a quoted label is a switch's whole text) and the payload.
        std::optional<syntax::Row> row;
        if (key == "button" || key == "hold" || key == "scale" || key == "mark") {
            row = syntax::row(rest, key == "button" ? syntax::Pages::PlayerOrWorld : syntax::Pages::Player, error);
            if (row && !(key == "hold"   ? syntax::onlyKnown(*row, {"regen", "off"}, {"effect", "grant", "clear"}, error)
                         : key == "scale" ? syntax::onlyKnown(*row, {}, {"saved"}, error)
                         : key == "mark" ? syntax::onlyKnown(*row, {"icon"}, {"hostile", "neutral", "friend", "treasure", "map", "held"}, error) && syntax::markSide(*row, error)
                                         : syntax::onlyKnown(*row, {"pick", "drawn"}, {}, error)))
                row.reset();
            if (row && row->flags.contains("effect") && row->flags.contains("grant"))
                error = "+effect or +grant, not both", row.reset();
            if (row && row->options.contains("regen") && (row->flags.contains("effect") || row->flags.contains("grant")))
                error = "regen= is a held value's, not an effect's", row.reset();
            if (row && row->flags.contains("clear") && (row->flags.contains("effect") || row->flags.contains("grant")))
                error = "+clear is a held value's, not an effect's", row.reset();
            if (!row)
                return bad(error);
            if (const std::string pick = row->option("pick"); !pick.empty()) {
                if (!syntax::knownPick(pick))
                    return bad(syntax::kPickUsage);
                manifest.picks[row->label] = pick;
            }
            if (const std::string drawn = row->option("drawn"); !drawn.empty()) {
                manifest.drawn = parseDrawn(drawn);
                if (!manifest.drawn || row->option("pick") != "weather")
                    return bad("pick=weather drawn=<class>.<field>[+<byte>]:<first>-<last>");
            }
            rest = (row->quoted ? "\"" + row->label + "\"" : row->label) + " " + row->payload;
        }
        if (key == "currency") {
            if (!syntax::currencyWord(rest))
                return bad("currency <one word of letters>");
            manifest.currency = rest;
        } else if (key == "movekeys") {
            if (rest == "typed") {
                manifest.moveKeysTyped = true;
            } else if (rest == "inputsettings" || rest == "inputsettings +byplace") {
                manifest.moveKeysFromInputSettings = true;
                manifest.moveKeysByPlace = rest.ends_with("+byplace");
            } else {
                return bad("movekeys inputsettings [+byplace] | typed");
            }
        } else if (key == "processevent") {
            if (!readNumber(rest, manifest.processEventSlot) || manifest.processEventSlot < 0)
                return bad("processevent <slot number>");
        } else if (key == "unavailable") {
            auto condition = parseCondition(rest, number, error);
            if (!condition)
                return std::nullopt;
            manifest.conditions.push_back(std::move(*condition));
        } else if (key == "speed") {
            if (rest != "pin")
                return bad("speed pin");
            manifest.pinSpeed = true;
        } else if (key == "block") {
            ManifestBlock block;
            std::istringstream parts = afterLabel(rest, block.label);
            std::string path, extra;
            bool valid = static_cast<bool>(parts >> block.function >> block.parameter);
            if (valid && parts >> path) {
                for (std::size_t at = 0; at <= path.size();) {
                    const std::size_t end = std::min(path.find('.', at), path.size());
                    block.fromPlayer.push_back(path.substr(at, end - at));
                    valid &= !block.fromPlayer.back().empty();
                    at = end + 1;
                }
                valid &= !(parts >> extra);
            }
            if (!valid)
                return bad("block <label> <function> <parameter holding the player> [<field>.<field> from the player]");
            manifest.blocks.push_back(std::move(block));
        } else if (key == "order") {
            std::string why;
            if (!syntax::labels(rest, manifest.order, why))
                return bad("order <row text> [row text...]: " + why);
        } else if (key == "overlayhide") {
            constexpr std::string_view kCall = "()";
            const std::string function = rest.ends_with(kCall) ? rest.substr(0, rest.size() - kCall.size()) : "";
            if (rest == "cursor")
                manifest.overlayHidesWithCursor = true;
            else if (plainName(function))
                manifest.overlayHidesWhile.push_back(function);
            else
                return bad("overlayhide cursor, or overlayhide <Function>()");
        } else if (key == "mark") {
            auto detect = detectOf(*row);
            if (!detect)
                return bad("mark <label> [icon=<name>] [+hostile|+neutral|+friend] [+treasure] [+map] [+held] <class> [state <path> <min>-<max>]... [named <path> <name>]... "
                                    "[tagged <path> <name>]... [own <path>]... [value <path>] [title <path>] [loot <path> <table> lootitem <path>... [lootmoney <path> <name>]] [rarity <path>] [lowest <value>] [quest <value>] [highest <value>] [stolen <path>] [locked <path>] [bar <path> <max path> [posture <path> <max path>]]");
            manifest.detects.push_back(std::move(*detect));
        } else if (key == "recipes") {
            std::istringstream parts(rest);
            ManifestRecipes recipes;
            std::string extra;
            if (!(parts >> recipes.objectClass >> recipes.function >> recipes.table >> recipes.ingredients) || parts >> extra)
                return bad("recipes <class> <function> <table field> <ingredients field>");
            manifest.recipes = std::move(recipes);
        } else if (key == "summoner") {
            auto summoner = callLine(rest);
            if (!summoner)
                return bad("summoner <class> <function> <arguments>");
            // Each "then" starts a step: the object it calls and its function, then its words.
            for (std::size_t i = 0; i < summoner->args.size(); ++i)
                if (summoner->args[i] == "then" && i + 2 >= summoner->args.size())
                    return bad("summoner ... then <class or {made}> <function> <arguments>");
            manifest.summoner = std::move(*summoner);
        } else if (key == "unsummon") {
            manifest.unsummon = callLine(rest);
            if (!manifest.unsummon)
                return bad("summoner remove <path from the creature> <function> <arguments>");
        } else if (key == "summontable") {
            std::istringstream parts(rest);
            Manifest::SummonTable table;
            std::string extra;
            const auto patterns = [&table] {
                const auto name = textKey(table.name);
                return table.picture.starts_with('/') && table.picture.contains("{}") && name && name->numbered();
            };
            if (!(parts >> table.path >> table.picture >> table.name) || parts >> extra || !(table.byPattern() ? patterns() : table.path.starts_with('/')))
                return bad("summoner table </table/path.Table> <picture field> <name field>, or summoner table - </texture/path with {}> <namespace>:<key with {}>");
            manifest.summonTable = std::move(table);
        } else if (key == "summon") {
            ManifestSummon summon;
            std::istringstream parts = afterLabel(rest, summon.group);
            std::string after;
            const bool good = parts >> summon.path && summon.path.starts_with('/');
            std::getline(parts, after);
            if (!good || !summonOptions(after, summon))
                return bad("summon <group> </class/path.Class_C> [\"title\"] [row <name>]");
            manifest.summons.push_back(std::move(summon));
        } else if (key == "stop") {
            ManifestStop stop;
            std::istringstream parts = afterLabel(rest, stop.label);
            std::string offset, extra;
            std::vector<std::int32_t> parsed;
            if (!(parts >> stop.objectClass >> offset) || parts >> extra ||
                !parseOffsets({"", offset}, 1, parsed) || parsed.size() != 1 || parsed[0] < 0 || parsed[0] % 8)
                return bad("stop <label> <class> <hex offset in its virtual functions, 0x...>");
            stop.offset = parsed[0];
            manifest.stops.push_back(std::move(stop));
        } else if (key == "literal") {
            ManifestLiteral literal;
            std::istringstream parts = afterLabel(rest, literal.label);
            std::string value, word, extra;
            bool parsed = static_cast<bool>(parts >> literal.blueprintClass >> literal.callee >> literal.parameter >> value);
            if (const std::size_t dot = literal.blueprintClass.find('.'); dot != std::string::npos) { // one function of it
                literal.function = literal.blueprintClass.substr(dot + 1);
                literal.blueprintClass.resize(dot);
                parsed = parsed && !literal.function.empty() && !literal.blueprintClass.empty();
            }
            if (parts >> word) // with <text>
                parsed = parsed && word == "with" && literal.lets() == (value == ManifestLiteral::kNone) && parts >> literal.with;
            if (!parsed || !literalValue(value, literal) || !(literal.lets() || literal.callee.contains('.')) || parts >> extra)
                return bad("literal <label> <blueprint class>[.<function>] <Class.Function> <parameter>, or let <variable>, "
                           "<true, false, a number or factors=<factors>> [with <text>], or let <variable> none with <name>");
            manifest.literals.push_back(std::move(literal));
        } else if (key == "weights") {
            auto weights = parseWeights(rest, number, error);
            if (!weights)
                return std::nullopt;
            manifest.weights.push_back(std::move(*weights));
        } else if (key == "tablescale") {
            // tablescale <label> <table path> <field> <lowest> <highest> <step>
            ManifestTableScale scale;
            std::istringstream parts = afterLabel(rest, scale.label);
            std::string extra;
            if (!(parts >> scale.table >> scale.field >> scale.lowest >> scale.highest >> scale.step) ||
                !oneInSteps(scale.lowest, scale.highest, scale.step) || !fewFactors(scale.lowest, scale.highest, scale.step) ||
                parts >> extra)
                return bad(std::format("tablescale <label> <table path> <field> <lowest> <highest> <step>, 1 within its range, at most {} factors", syntax::kMostFactors));
            manifest.tableScales.push_back(std::move(scale));
        } else if (key == "set") {
            // set <label> <class> <field> <value> [where <field>=<names>] [watch]: label and field quoted when they have
            // spaces (a blueprint's "Perfect Window Frames")
            std::string_view remaining = rest;
            ManifestSet set;
            bool parsed = takeWord(remaining, set.label) && takeWord(remaining, set.objectClass) &&
                          takeWord(remaining, set.field) && takeWord(remaining, set.value);
            parsed = parsed && takeWhere(remaining, set) && !(set.nested() && set.field.starts_with("0x"));
            std::string option, extra;
            if (parsed && takeWord(remaining, option))
                set.watch = option == "watch";
            if (!parsed || (!option.empty() && !set.watch) || takeWord(remaining, extra))
                return bad("set <label> <class> <field> <true, false or a number> [where <field>=<names>] [watch]"
                                    " (where: for a field through [] or {})");
            manifest.sets.push_back(std::move(set));
        } else if (key == "refresh") {
            // refresh <label> <class> <function>: label and function quoted when they have spaces
            std::string_view remaining = rest;
            ManifestRefresh refresh;
            std::string extra;
            if (!takeWord(remaining, refresh.label) || !takeWord(remaining, refresh.objectClass) ||
                !takeWord(remaining, refresh.function) || takeWord(remaining, extra))
                return bad("refresh <label> <class> <function>");
            manifest.refreshes.push_back(std::move(refresh));
        } else if (key == "choice") {
            std::string why;
            auto choice = choiceOf(rest, why);
            if (!choice)
                return bad(why);
            manifest.choices.push_back(std::move(*choice));
        } else if (key == "fov") {
            std::istringstream parts(rest);
            ManifestSet fov{.label = "Field of view"};
            std::string extra;
            // A float by its offset: past UObject's own fields (vtable, flags, index, class, name, outer), and aligned.
            constexpr std::int32_t kObjectHeader = 0x28, kFloatAlignment = 4;
            std::vector<std::int32_t> offset;
            if (!(parts >> fov.objectClass >> fov.field) || parts >> extra ||
                (fov.field.starts_with("0x") &&
                 (!parseOffsets({fov.field}, 0, offset) || offset[0] < kObjectHeader || offset[0] % kFloatAlignment)))
                return bad("fov <class> <float field, or its hex offset 0x...>");
            manifest.fovs.push_back(std::move(fov));
        } else if (key == "answer") {
            ManifestBlock answer;
            std::istringstream parts = afterLabel(rest, answer.label);
            std::string extra;
            if (!(parts >> answer.function >> answer.answer) || parts >> extra)
                return bad("answer <label> <function> <true, false or a number>");
            manifest.blocks.push_back(std::move(answer));
        } else if (key == "each") {
            auto command = parseCommand(key, rest, number, error);
            if (!command)
                return std::nullopt;
            ManifestEach each{command->label, command->objectClass, command->function, {}, {}, false, {}};
            if (const std::string why = readEach(std::move(command->args), each); !why.empty())
                return bad(why);
            manifest.eaches.push_back(std::move(each));
        } else if (key == "tag") { // tag <label> <class> <gameplay tag>[,<tag>...]
            auto command = parseCommand(key, rest, number, error);
            if (!command)
                return std::nullopt;
            const std::string& tags = command->function;
            const bool emptyTag = tags.starts_with(',') || tags.ends_with(',') || tags.contains(",,");
            if (!command->args.empty() || emptyTag || tags.find_first_of("{}") != std::string::npos)
                return bad("tag <label> <class> <gameplay tag>[,<gameplay tag>...]");
            ManifestEach each{command->label, command->objectClass, {}, {}, {}, true, {}};
            each.tags = command->function;
            manifest.eaches.push_back(std::move(each));
        } else if (key == "show" || key == "button") {
            auto command = parseCommand(key, rest, number, error);
            if (!command)
                return std::nullopt;
            if (command->waits()) {
                int ms = 0;
                if (key == "show" || !readNumber(command->function, ms) || ms <= 0 ||
                    ms > ManifestCommand::kMostWaitMs || !command->args.empty())
                    return bad(std::format("button <label> wait <milliseconds, 1 to {}>", ManifestCommand::kMostWaitMs));
            }
            if (command->function.starts_with("0x")) { // a number written in named entries, instead of a call
                const auto field = rawField(command->function);
                std::int32_t value = 0;
                if (key == "show" || !field || field->entries.empty() || command->args.size() != 1 || !readNumber(command->args[0], value))
                    return bad("button <label> <class> <table>[<name>,.../<stride>].<offset>:<size> <number>");
            }
            if (row && row->page == syntax::Page::World && !std::ranges::contains(manifest.world, command->label))
                manifest.world.push_back(command->label); // a button of several lines: one name
            (key == "show" ? manifest.shows : manifest.calls).push_back(std::move(*command));
        } else if (key == "hold" && (row->flags.contains("effect") || row->flags.contains("grant"))) {
            ManifestEffect effect;
            effect.label = row->label;
            effect.whole = row->quoted; // a quoted label is the switch's whole text
            effect.grant = row->flags.contains("grant");
            std::istringstream parts{row->payload};
            if (!(parts >> effect.owner >> effect.effectClass))
                return bad(std::format("hold <label> +{} <owner> <gameplay effect class>", effect.grant ? "grant" : "effect"));
            manifest.effects.push_back(std::move(effect));
        } else if (key == "detail") {
            ManifestDetail detail;
            std::istringstream parts = afterLabel(rest, detail.label);
            for (std::string field; parts >> field;)
                detail.fields.push_back(field);
            if (detail.label.empty() || detail.fields.empty() || detail.fields.size() > 2)
                return bad("detail <label> <field> [<field>], or in a listed catalog detail <label> <id>=<number>,...");
            ManifestInventory& inventory = manifest.inventory ? *manifest.inventory : manifest.inventory.emplace();
            if (!detail.fields.front().contains('='))
                inventory.details.push_back(std::move(detail));
            else if (!addListedDetail(detail, inventory))
                return bad("detail <label> <id>=<number>,... (each item once), after a listed catalog's line");
        } else if (key == "title") {
            std::istringstream parts(rest);
            std::string extra;
            if (!(parts >> manifest.titleWorld) || parts >> extra)
                return bad("title <the title screen's world name>");
        } else if (key == "gameversion") {
            std::istringstream parts(rest);
            std::string objectClass, field, extra;
            if (!(parts >> objectClass >> field) || parts >> extra)
                return bad("gameversion <class>[:<object name>] <text or string field>");
            manifest.gameVersion = std::pair{objectClass, field};
        } else if (key == "artwork") {
            std::vector<std::string> fields = syntax::wordsOf(rest);
            ManifestArtwork artwork;
            if (fields.size() < 2 || !parseOffsets(fields, 1, artwork.offsets))
                return bad("artwork <texture path> <hex offsets 0x...>");
            artwork.path = fields[0];
            manifest.artwork = std::move(artwork);
        } else if (key == "base" && rest.contains("exe=")) {
            std::string why;
            auto base = exeBaseOf(rest, manifest.exeBases, why);
            if (!base)
                return bad("base <name> exe=0x<address> [then=<n>] [disp=<n>] [next=<n>] [+code] <signature>" + (why.empty() ? "" : ": " + why));
            manifest.exeBases.push_back(std::move(*base));
        } else if (memory::startPatchKey(key)) {
            std::string why;
            if (const std::string usage = memory::addStartPatch(key, rest, manifest.startPatches, why); !usage.empty())
                return bad(why.empty() ? usage : usage + ": " + why);
        } else if (key == "worldmap") {
            auto map = worldMapOf(rest, manifest.everyMap);
            if (map && std::ranges::contains(manifest.worldMaps, map->label, &ManifestWorldMap::label))
                return bad("worldmap " + map->label + ": a second one of this label (what was seen on it is kept by it)");
            if (!map)
                return bad("worldmap <label> grid=<columns>x<rows> tile=<pixels> right=<+|-><X|Y> up=<+|-><X|Y> "
                                    "origin=<left>,<bottom> scale=<pixels per unit> <texture path with {x} {y}> <hex offsets 0x...>, or chunk:<24 hex digits> "
                                    "alone at the end (tile= then a multiple of 128)");
            manifest.worldMaps.push_back(std::move(*map));
        } else if (key == "enemies") {
            auto enemies = enemiesOf(rest);
            if (!enemies)
                return bad("enemies <class> <health path> [tagged <path> <name>] [only] [once] [kill <function> <arguments>]");
            manifest.enemies = std::move(*enemies);
        } else if (key == "hostiles" && rest.contains("exe:")) { // and not kExe: one badly written is refused, not taken for names
            manifest.attitude = attitudeOf(rest);
            if (!manifest.attitude)
                return bad("hostiles <+0x offsets from a character> exe:0x<address> enemies=<most> [friends=<least>]");
        } else if (key == "hostiles") {
            std::istringstream parts(rest);
            ManifestHostiles hostiles;
            if (!(parts >> hostiles.fromCharacter >> hostiles.objectClass >> hostiles.function))
                return bad("hostiles <path from a character> <class> <function> [arguments]");
            for (std::string arg; parts >> arg;)
                hostiles.args.push_back(arg);
            if (hostiles.args.size() >= 2 && hostiles.args[hostiles.args.size() - 2] == "=") {
                hostiles.equals = hostiles.args.back();
                hostiles.args.resize(hostiles.args.size() - 2);
            }
            manifest.hostiles = std::move(hostiles);
        } else if (key == "hold" || key == "scale") {
            auto value = key == "hold" ? parseValue(rest, row ? row->option("regen") : std::string(), number, error)
                                       : parseScale(rest, number, error);
            if (!value)
                return std::nullopt;
            if (const std::string_view usage = takeHeldOptions(row, *value); !usage.empty())
                return bad(std::string(usage));
            manifest.values.push_back(std::move(*value));
        } else if (inventoryKey(key)) {
            if (!parseInventoryLine(key, rest, number, manifest.inventory ? *manifest.inventory : manifest.inventory.emplace(), error))
                return std::nullopt;
        } else {
            return bad(std::format("unknown key {}", key));
        }
        if (!worldLabel.empty() && !std::ranges::contains(manifest.world, worldLabel))
            manifest.world.push_back(worldLabel); // a row of several lines: one name
    }
    if (error = crossLineError(manifest); !error.empty())
        return std::nullopt;
    if (error = exeBasesError(manifest.exeBases, std::move(exeAddresses)); !error.empty())
        return std::nullopt;
    return manifest;
}

std::string ManifestSummon::shownTitle() const
{
    if (!title.empty())
        return title;
    std::string name = path.substr(path.find_last_of("/.") + 1);
    if (name.ends_with("_C"))
        name.resize(name.size() - 2);
    if (const std::size_t first = name.find('_'); first != std::string::npos && first + 1 < name.size()) {
        const std::string prefix = name.substr(0, first);
        if (prefix.ends_with("Def") || std::ranges::all_of(prefix, [](char c) { return c >= 'A' && c <= 'Z'; }))
            name.erase(0, first + 1);
    }
    std::ranges::replace(name, '_', ' ');
    return name;
}

// What a scale line does with its factor, as its end says it: times the field's own value, less it, or an offset added.
static std::string scaleUse(const ManifestValue::Scale& scale)
{
    if (scale.times)
        return scale.own ? std::format(" times own={}", *scale.own) : " times";
    return scale.less ? " less" : std::format(" {}", scale.offset);
}

std::string toLine(const ManifestValue& value)
{
    std::string regen = value.clear ? " +clear" : value.saved ? " +saved" : value.off ? std::format(" off={}", *value.off) : "";
    for (const double percent : value.regen)
        regen += std::format("{}{}", regen.empty() ? " regen=" : ",", percent);
    std::string line = std::format("{} {}{} {} {} {}", value.scale ? "scale" : "hold", value.whole ? std::format("\"{}\"", value.label) : value.label,
                                   regen, value.owner, value.field, kKinds[static_cast<int>(value.kind)]);
    if (value.scale) {
        line += value.scale->factors.empty() ? std::format(" {} {} {}", value.scale->lowest, value.scale->highest, value.scale->step)
                                             : " " + syntax::factorsText(value.scale->factors);
        line += scaleUse(*value.scale);
        if (value.scale->slider)
            line += " slider";
    } else if (value.constant)
        line += std::format(" ={}", *value.constant);
    else if (!value.maxField.empty())
        line += " " + value.maxField + (value.maxTimes.empty() ? "" : "*" + value.maxTimes);
    if (!value.regenBy.empty()) {
        line += " by " + value.regenBy;
        for (const std::string& argument : value.regenArgs)
            line += " " + argument;
    }
    return line;
}

std::string toLine(const ManifestEffect& effect)
{
    return std::format("hold {} +{} {} {}", effect.whole ? std::format("\"{}\"", effect.label) : effect.label,
                       effect.grant ? "grant" : "effect", effect.owner, effect.effectClass);
}

namespace {

// The inventory's lines, in the order a creator reads them: where the items are, the catalog, then the calls.
std::string inventoryLines(const ManifestInventory& i)
{
    std::string text;
    // A call line, or nothing for an optional call not given.
    const auto call = [](const char* key, const ManifestCall& c) {
        if (c.function.empty())
            return std::string{};
        std::string line = std::format("{} {}{}", key, c.objectClass.empty() ? "" : c.objectClass + " ", c.function);
        for (const std::string& arg : c.args)
            line += " " + arg;
        return line + "\n";
    };
    // The lines a catalog of the names model and its sections share.
    const auto catalogLine = [](const ManifestInventory& c) {
        if (c.listed()) {
            const std::string title = c.titleKey.empty() ? c.titled.objectClass + "." + c.titled.function : c.titleSpace + ":" + c.titleKey;
            std::string lines = std::format("catalog {} - title={}{}{}\n", c.catalogClass, title,
                                            c.describeSuffix.empty() ? "" : " describe=" + c.describeSuffix,
                                            c.picturesPath.empty() ? "" : " pictures=" + c.picturesPath);
            for (const ManifestKind& kind : c.kinds) {
                lines += "catalog +kind " + labelWord(kind.category);
                for (char before = ' '; const auto& [id, picture, textsOf] : kind.items)
                    lines += std::exchange(before, ',') + id + (textsOf.empty() ? "" : ":" + textsOf) + (picture == id ? "" : "=" + picture);
                lines += "\n";
            }
            return lines;
        }
        return std::format("catalog {} {} {}{}{}\n", c.catalogClass, c.tagField, c.titleField,
                           c.descriptionField.empty() && !c.categoryField.empty() ? " -" : c.descriptionField.empty() ? "" : " " + c.descriptionField,
                           c.categoryField.empty() ? "" : " " + c.categoryField);
    };
    const auto uniqueLines = [](const ManifestInventory& c) {
        std::string lines;
        for (const auto& [field, values] : c.unique) {
            lines += "unique " + field;
            for (const std::string& value : values)
                lines += " " + value;
            lines += "\n";
        }
        return lines;
    };
    if (i.listed()) {
        text += "inventory " + i.owner + "\n";
    } else if (i.names()) {
        text += std::format("inventory {}\ncarried {} {} {}\n", i.owner, i.carriedClass, i.carriedId, i.carriedCount);
    } else if (i.rows()) {
        text += std::format("inventory {}\nrows {} {}\nslots", i.owner, i.rowDefinition, i.rowCount);
        for (const std::string& slot : i.slots)
            text += " " + slot;
        text += "\n";
    } else if (i.handles())
        text += std::format("inventory {}\nitems {} {} {} {}\n", i.owner, i.itemsFunction, i.itemSize,
                            i.itemDefinitionOffset, i.itemCountOffset);
    else
        text += std::format("inventory {} {}\nitemdefinition {} {}\nitemcount {} {}\n", i.owner, i.array,
                            i.definitionClass, i.definitionField, i.countClass, i.countField);
    text += catalogLine(i);
    for (const std::string& prefix : i.excluded)
        text += "exclude " + prefix + "\n";
    text += uniqueLines(i);
    for (const ManifestDetail& detail : i.details) {
        text += "detail " + labelWord(detail.label);
        for (const std::string& field : detail.fields)
            text += " " + field;
        for (char before = ' '; const auto& [id, value] : detail.values)
            text += std::format("{}{}={}", std::exchange(before, ','), id, value);
        text += "\n";
    }
    if (!i.iconField.empty()) {
        text += "icon " + i.iconField + offsetsText(i.iconPath) + "\n";
    }
    text += call("create", i.create) + call("handle", i.handle) + call("give", i.give) + call("remove", i.remove) +
            call("consume", i.consume) + call("carried", i.counted) + call("locked", i.locked) + call("gold", i.gold);
    for (const ManifestInventory& s : i.sections) {
        text += "section\n" + catalogLine(s);
        if (!s.iconField.empty())
            text += "icon " + s.iconField + "\n";
        if (!s.carriedFunction.empty())
            text += "carried " + s.carriedFunction + "\n";
        text += uniqueLines(s) + call("give", s.give) + call("remove", s.remove);
    }
    return text;
}

} // namespace

std::string toText(const Manifest& manifest, const std::vector<std::string>& header)
{
    std::string text;
    for (const std::string& line : header)
        text += "# " + line + "\n";
    const std::pair<std::string_view, const std::string&> kept[] = {{"game", manifest.game}, {"exe", manifest.exe}, {"engine", manifest.engine},
                                                                    {"theme", manifest.theme}, {"translations", manifest.translations}};
    for (const auto& [key, value] : kept)
        if (!value.empty())
            text += std::format("{} {}\n", key, value);
    if (!manifest.build.empty())
        text += manifest.buildVersion.empty() ? std::format("build {}\n", manifest.build)
                                              : std::format("build {} {}\n", manifest.build, manifest.buildVersion);
    if (manifest.processEventSlot >= 0)
        text += std::format("processevent {}\n", manifest.processEventSlot);
    if (manifest.moveKeysFromInputSettings)
        text += manifest.moveKeysByPlace ? "movekeys inputsettings +byplace\n" : "movekeys inputsettings\n";
    if (manifest.moveKeysTyped)
        text += "movekeys typed\n";
    for (const ManifestValue& value : manifest.values)
        text += toLine(value) + "\n";
    for (const ManifestEffect& effect : manifest.effects)
        text += toLine(effect) + "\n";
    for (const ManifestBlock& block : manifest.blocks) {
        if (!block.answer.empty()) {
            text += std::format("answer {} {} {}\n", labelWord(block.label), block.function, block.answer);
            continue;
        }
        text += std::format("block {} {} {}", labelWord(block.label), block.function, block.parameter);
        for (std::size_t i = 0; i < block.fromPlayer.size(); ++i)
            text += (i ? "." : " ") + block.fromPlayer[i];
        text += "\n";
    }
    if (manifest.pinSpeed)
        text += "speed pin\n";
    for (const ManifestDetect& detect : manifest.detects) {
        text += std::format("mark \"{}\"", detect.label);
        if (!detect.icon.empty())
            text += " icon=" + detect.icon;
        if (detect.hostile)
            text += " +hostile";
        if (detect.neutral)
            text += " +neutral";
        if (detect.ally)
            text += " +friend";
        if (detect.treasure)
            text += " +treasure";
        if (detect.onMap)
            text += " +map";
        if (detect.held)
            text += " +held";
        text += " " + detect.objectClass;
        for (const ManifestDetect::Condition& condition : detect.conditions)
            text += condition.own              ? std::format(" own {}", condition.path)
                    : !condition.tag.empty()   ? std::format(" tagged {} {}", condition.path, condition.tag)
                    : !condition.name.empty()  ? std::format(" named {} {}", condition.path, condition.name)
                    : !condition.still.empty() ? std::format(" state {} {}", condition.path, condition.still)
                                               : std::format(" state {} {}-{}", condition.path, condition.min, condition.max);
        if (!detect.lootPath.empty())
            text += std::format(" loot {} {}", detect.lootPath, detect.lootTable);
        for (const std::string& item : detect.lootItems)
            text += " lootitem " + item;
        if (!detect.lootMoneyPath.empty())
            text += std::format(" lootmoney {} {}", detect.lootMoneyPath, detect.lootMoneyName);
        for (const auto& [word, path] : kDetectPaths)
            if (!(detect.*path).empty())
                text += std::format(" {} {}", word, detect.*path);
        if (detect.rarityLowest != 0)
            text += std::format(" lowest {}", detect.rarityLowest);
        if (detect.rarityQuest >= 0)
            text += std::format(" quest {}", detect.rarityQuest);
        if (detect.rarityHighest >= 0)
            text += std::format(" highest {}", detect.rarityHighest);
        if (!detect.barPath.empty())
            text += std::format(" bar {} {}", detect.barPath, detect.barMaxPath);
        if (!detect.posturePath.empty())
            text += std::format(" posture {} {}", detect.posturePath, detect.postureMaxPath);
        text += "\n";
    }
    if (manifest.recipes)
        text += std::format("recipes {} {} {} {}\n", manifest.recipes->objectClass, manifest.recipes->function, manifest.recipes->table,
                            manifest.recipes->ingredients);
    for (const auto& [key, call] : {std::pair{"summoner", &manifest.summoner}, std::pair{"summoner remove", &manifest.unsummon}})
        if (*call) {
            text += std::format("{} {} {}", key, (*call)->objectClass, (*call)->function);
            for (const std::string& arg : (*call)->args)
                text += " " + arg;
            text += "\n";
        }
    for (const ManifestSummon& summon : manifest.summons)
        text += std::format("summon {} {}{}{}\n", labelWord(summon.group), summon.path, summon.title.empty() ? "" : " \"" + summon.title + "\"",
                            summon.row.empty() ? "" : " row " + summon.row + (summon.picture.empty() ? "" : "=" + summon.picture));
    if (manifest.summonTable)
        text += std::format("summoner table {} {} {}\n", manifest.summonTable->path, manifest.summonTable->picture, manifest.summonTable->name);
    for (const ManifestStop& stop : manifest.stops)
        text += std::format("stop \"{}\" {} 0x{:X}\n", stop.label, stop.objectClass, stop.offset);
    for (const ManifestLiteral& literal : manifest.literals)
        text += std::format("literal \"{}\" {}{}{} {} {} {}{}\n", literal.label, literal.blueprintClass, literal.function.empty() ? "" : ".",
                            literal.function, literal.callee, literal.parameter,
                            !literal.factors.empty() ? "factors=" + syntax::factorsText(literal.factors)
                            : literal.unnames        ? std::string(ManifestLiteral::kNone)
                            : literal.number         ? std::format("{}", *literal.number)
                            : literal.value          ? "true"
                                                     : "false",
                            literal.with.empty() ? "" : " with " + literal.with);
    for (const std::string& label : manifest.order)
        text += std::format("order {}\n", labelWord(label));
    for (const syntax::Section& section : manifest.sections) {
        text += "section " + labelWord(section.title);
        for (const std::string& label : section.labels)
            text += " " + labelWord(label);
        text += "\n";
    }
    for (const auto& [label, line] : manifest.descriptions)
        text += std::format("describe {} \"{}\"\n", labelWord(label), line);
    for (const ManifestSet& set : manifest.sets)
        text += std::format("set {} {} {} {}{}{}\n", labelWord(set.label), set.objectClass,
                            labelWord(set.field), set.value, whereText(set), set.watch ? " watch" : "");
    for (const ManifestChoice& choice : manifest.choices)
        text += choice.factors.empty()
                    ? std::format("choice {} {} {} {} {}\n", labelWord(choice.set.label), labelWord(choice.option), choice.set.objectClass,
                                  labelWord(choice.set.field), choice.set.value)
                    : std::format("choice {} factors={} {} {}{}\n", labelWord(choice.set.label), syntax::factorsText(choice.factors),
                                  choice.set.objectClass, labelWord(choice.set.field), whereText(choice.set));
    for (const ManifestRefresh& refresh : manifest.refreshes)
        text += std::format("refresh {} {} {}\n", labelWord(refresh.label), refresh.objectClass, labelWord(refresh.function));
    for (const ManifestWeights& weights : manifest.weights) {
        text += std::format("weights {} {} {}", labelWord(weights.label), weights.owner, weights.path);
        if (weights.tilt)
            text += std::format(" tilt {} {} {}", weights.lowest, weights.highest, weights.step);
        else {
            text += " unlock";
            for (const auto& [seedKey, chance] : weights.seeds)
                text += std::format(" {}={}", seedKey, chance);
        }
        text += "\n";
    }
    for (const ManifestTableScale& scale : manifest.tableScales)
        text += std::format("tablescale {} {} {} {} {} {}\n", labelWord(scale.label), scale.table, scale.field, scale.lowest,
                            scale.highest, scale.step);
    for (const ManifestSet& fov : manifest.fovs)
        text += std::format("fov {} {}\n", fov.objectClass, fov.field);
    if (const auto& eyes = manifest.eyes) {
        text += std::format("hold pausewand {} view={} ", labelWord(eyes->label), eyes->slot);
        if (const auto& behind = eyes->behind)
            text += std::format("behind={},{},{}", behind->back, behind->right, behind->up);
        else
            text += std::format("eyes={},{},{}", eyes->bone, eyes->ahead, eyes->up);
        if (eyes->projection)
            text += std::format(" +{}", kProjection);
        std::vector<std::string> shades, worn;
        for (const auto& shade : eyes->shades)
            shades.push_back(std::format("{}.{}:{}", shade.collection, shade.name, shade.value));
        for (const auto& wears : eyes->worn) {
            std::string& item = worn.emplace_back(wears.asset.substr(0, wears.asset.rfind('.')));
            if (!wears.bodies.empty())
                item += ":" + joined(wears.bodies, "|");
        }
        if (!shades.empty())
            text += std::format(" shades=\"{}\"", withCommas(shades));
        if (!worn.empty())
            text += std::format(" wears=\"{}\"", withCommas(worn));
        std::vector<std::string> shrunk;
        for (const auto& widget : eyes->shrunk)
            shrunk.push_back(std::format("{}:{}", widget.widget, widget.scale));
        if (!shrunk.empty())
            text += std::format(" shrinks=\"{}\"", withCommas(shrunk));
        if (const auto& bends = eyes->bends; bends.most > 0) {
            text += std::format(" bends=\"{},{},{},{},{}\"", bends.most, bends.eyes, joined(bends.back, "|"), bends.head, joined(bends.carried, "|"));
        }
        if (eyes->headless)
            text += std::format(" +{}", kHeadless);
        if (!eyes->hidden.empty())
            text += std::format(" hide=\"{}\"", withCommas(eyes->hidden));
        if (const auto& facing = eyes->facing) {
            std::vector<std::string> words{facing->part, facing->take};
            words.insert(words.end(), facing->args.begin(), facing->args.end());
            words.push_back(facing->giveBack);
            text += std::format(" facing=\"{}\"", withCommas(words));
        }
        if (!eyes->held.empty()) {
            std::vector<std::string> words;
            for (const auto& held : eyes->held)
                words.push_back((held.value ? "" : "!") + held.path);
            text += std::format(" with=\"{}\"", withCommas(words));
        }
        if (!eyes->filmed.empty())
            text += std::format(" unless=\"{}\"", withCommas(eyes->filmed));
        text += "\n";
    }
    for (const ManifestEach& each : manifest.eaches) {
        if (!each.tags.empty()) {
            text += std::format("tag {} {} {}\n", labelWord(each.label), each.objectClass, each.tags);
            continue;
        }
        text += std::format("each {} {} {}", labelWord(each.label), each.objectClass, each.function);
        const bool one = each.native() || each.withWord; // in one word
        std::string before = one ? std::string(" ") + std::string(ManifestEach::kWith) : " "; // the first word's, then the others'
        for (const std::string& arg : each.onArgs)
            text += std::exchange(before, one ? "," : " ") + arg;
        if (each.loot)
            for (const std::string& word : each.loot->words)
                text += " " + word;
        if (!each.amounts.empty()) { // its off arguments are the same, the first amount in them
            text += " amounts=";
            for (std::size_t i = 0; i < each.amounts.size(); ++i)
                text += (i ? "," : "") + each.amounts[i];
        } else if (each.restores && (each.offFunction.empty() || each.offArgs != each.onArgs) && !adds(each.onArgs)) {
            text += " /";
            for (const std::string& arg : each.offArgs)
                text += " " + arg;
        }
        if (!each.offFunction.empty())
            text += " off=" + each.offFunction;
        if (each.nearMetres > 0)
            text += std::format(" near {}{}", each.nearMetres, each.nearAhead ? " ahead" : "");
        for (const ManifestEach::Condition& condition : each.conditions) {
            text += (condition.negated ? " unless " : " if ") + condition.asked;
            for (const std::string& arg : condition.args)
                text += " " + arg;
            if (condition.above)
                text += std::format(" {}<{}", *condition.above, *condition.below);
            else if (condition.below)
                text += std::format(" <{}", *condition.below);
        }
        text += "\n";
    }
    if (manifest.marker)
    {
        text += std::format("map marker {} at=", manifest.marker->objectClass);
        if (const auto& record = manifest.marker->record)
            text += std::format("0x{:X}[/{}].0x{:X}=0x{:X}[/{}].0x{:X}>0x{:X}:0x{:X}", record->ids, record->idStride, record->id, record->places,
                                record->placeStride, record->pointer, record->recordId, record->at);
        else
            text += std::format("0x{:X}", manifest.marker->offset);
        if (!manifest.marker->isSetFunction.empty())
            text += " check=" + manifest.marker->isSetClass + "." + manifest.marker->isSetFunction;
        for (const std::string& arg : manifest.marker->isSetArgs)
            text += " " + arg;
        text += "\n";
    }
    if (!manifest.supportVersion.empty())
        text += "version " + manifest.supportVersion + "\n";
    if (!manifest.requiredMenu.empty())
        text += "requires " + manifest.requiredMenu + "\n";
    if (manifest.overlayHidesWithCursor)
        text += "overlayhide cursor\n";
    for (const std::string& function : manifest.overlayHidesWhile)
        text += "overlayhide " + function + "()\n";
    if (manifest.gameVersion)
        text += std::format("gameversion {} {}\n", manifest.gameVersion->first, manifest.gameVersion->second);
    if (!manifest.titleWorld.empty())
        text += std::format("title {}\n", manifest.titleWorld);
    if (manifest.artwork)
        text += "artwork " + manifest.artwork->path + offsetsText(manifest.artwork->offsets) + "\n";
    for (const ManifestWorldMap& map : manifest.worldMaps) { // each with the lines after it that are its own
        std::string floorsText;
        for (const double height : map.floors)
            floorsText += std::format("{}{}", floorsText.empty() ? "floors=" : ",", height);
        floorsText += floorsText.empty() ? "" : " ";
        floorsText += map.world.empty() ? "" : "world=" + map.world + " ";
        floorsText += map.lowest != ManifestWorldMap{}.lowest ? std::format("heights={},{} ", map.lowest, map.highest) : "";
        text += std::format("worldmap {} grid={}x{} tile={} right={}{} up={}{} origin={},{} scale={} {}{}{}\n",
                            map.label.contains(' ') ? "\"" + map.label + "\"" : map.label, map.columns,
                            map.rows, map.tile, map.rightSign > 0 ? '+' : '-', map.rightAxis, map.upSign > 0 ? '+' : '-',
                            map.upAxis, map.left, map.bottom, map.scale, floorsText, map.path, offsetsText(map.offsets));
        if (!map.projectClass.empty())
            text += std::format("map project {}.{} maps={}\n", map.projectClass, map.projectFunction, map.projectMap);
        if (!map.labelTable.empty())
            text += map.labelRow.empty() ? std::format("map label {}\n", map.labelTable)
                                         : std::format("map label {} row={} text={}\n", map.labelTable, map.labelRow, map.labelField);
        const auto listText = [](const std::vector<int>& values) {
            std::string out;
            for (const int value : values)
                out += (out.empty() ? "" : ",") + std::to_string(value);
            return out;
        };
        if (map.pinsSame) {
            text += "map pins same\n";
        } else if (map.pinsInline()) {
            text += map.pinsSaveFolder.empty() ? "map pins inline\n" : std::format("map pins inline state={}{}\n", ManifestWorldMap::kSaves, map.pinsSaveFolder);
            for (const ManifestWorldMap::PinKind& kind : map.pinKinds)
                text += std::format("map pin \"{}\" types={} icon={}{}\n", kind.label, listText(kind.types), kind.icon, kind.stateless ? " state=none" : "");
        } else if (map.pinsDatabase()) {
            text += "map pins " + map.pinsTable;
            if (!map.pinsSaveTable.empty()) {
                text += std::format(" state=sqlite:{}/{} slots={}.", map.pinsSaveImage, map.pinsSaveTable, map.pinsSlotsClass);
                for (const std::string& function : map.pinsSlotsFunctions)
                    text += (&function == &map.pinsSlotsFunctions.front() ? "" : ",") + function;
            } else if (map.pinsHaveState()) {
                text += std::format(" state={}.{}", map.pinsClass, map.pinsStateFunction);
            }
            if (map.pinsHaveState())
                text += std::format(" done={} known={}", map.pinsDone, listText(map.pinsKnown));
            text += "\n";
            for (const ManifestWorldMap::PinKind& kind : map.pinKinds) {
                text += std::format("map pin \"{}\" types={} icon={}", kind.label, pinTablesText(kind.tables), kind.icon);
                if (!kind.namesClass.empty())
                    text += std::format(" names={}.{}", kind.namesClass, kind.namesFunction);
                if (!kind.travelClass.empty())
                    text += std::format(" travel={}.{}", kind.travelClass, kind.travelFunction);
                if (kind.stateless)
                    text += " state=none";
                text += "\n";
            }
        } else if (!map.pinsTable.empty()) {
            text += std::format("map pins {} place={} type={} system={} map=0x{:X} stride={} library={} placeof={} stateof={} done={} known={}\n",
                                map.pinsTable, map.pinsPlace, map.pinsType, map.pinsClass, map.pinsMap, map.pinsStride, map.pinsLibrary,
                                map.pinsPlaceFunction, map.pinsStateFunction, map.pinsDone, listText(map.pinsKnown));
            for (const ManifestWorldMap::PinKind& kind : map.pinKinds)
                text += std::format("map pin \"{}\" types={} icon={}\n", kind.label, listText(kind.types), kind.icon);
        }
        if (map.regionOutlines())
            text += std::format("map regions {}{} key={} names={}.{}\n", ManifestWorldMap::kOutlines, map.regionClass, map.regionField,
                                map.regionNamesClass, map.regionNamesFunction);
        else if (!map.regionClass.empty())
            text += std::format("map regions {}.{} table={} text={}{}\n", map.regionClass, map.regionFunction, map.regionTable, map.regionField,
                                map.regionVisited.empty() ? "" : " visited=" + map.regionVisited);
        if (map.placesNumbered()) {
            text += std::format("map places {}\n", map.placesTable);
            if (!map.travelClass.empty())
                text += std::format("map travel {}.{} field={}\n", map.travelClass, map.travelFunction, map.travelField);
        } else if (!map.placesTable.empty()) {
            text += std::format("map places {} field={}{}\n", map.placesTable, map.placesField, map.placesNames.empty() ? "" : " names=" + map.placesNames);
            for (const auto& [row, label] : map.places)
                text += std::format("map place {} \"{}\"\n", row, label);
            if (!map.travelClass.empty())
                text += std::format("map travel {} field={}\n", map.travelClass,
                                    map.travelField.contains(' ') ? "\"" + map.travelField + "\"" : map.travelField);
        }
        for (const auto& spot : map.spots) {
            if (spot.pin() && map.pinsSame)
                continue; // written once, by the map before
            text += std::format("map place \"{}\" at={},{},{}{}{}\n", spot.label, spot.at[0], spot.at[1], spot.at[2],
                                spot.pin() ? std::format(" type={}", spot.type) : "", spot.id.empty() ? "" : " id=" + spot.id);
        }
    }
    if (manifest.enemies) {
        const ManifestEnemies& e = *manifest.enemies;
        text += std::format("enemies {} {}", e.setClass, e.health);
        if (!e.tag.empty())
            text += std::format(" tagged {} {}", e.tagPath, e.tag);
        if (e.listOnly)
            text += " only";
        if (e.killOnce)
            text += " once";
        if (!e.kill.empty())
            text += " kill";
        for (const ManifestCall& call : e.kill) {
            std::string args;
            for (const std::string& arg : call.args)
                args += (args.empty() || call.objectClass.empty() ? "" : ",") + (call.objectClass.empty() ? " " + arg : arg);
            text += call.objectClass.empty() ? " " + call.function + args : std::format(" {}>{}({})", call.objectClass, call.function, args);
        }
        text += "\n";
    }
    if (manifest.hostiles) {
        text += std::format("hostiles {} {} {}", manifest.hostiles->fromCharacter, manifest.hostiles->objectClass, manifest.hostiles->function);
        for (const std::string& arg : manifest.hostiles->args)
            text += " " + arg;
        if (!manifest.hostiles->equals.empty())
            text += " = " + manifest.hostiles->equals;
        text += "\n";
    }
    if (manifest.attitude) {
        text += "hostiles ";
        for (std::size_t i = 0; i < manifest.attitude->path.size(); ++i)
            text += std::format("{}+0x{:X}", i ? ">" : "", manifest.attitude->path[i]);
        text += std::format(" {}{:X} enemies={}", ManifestEach::kExe, manifest.attitude->function, manifest.attitude->enemies);
        if (manifest.attitude->friends)
            text += std::format(" friends={}", *manifest.attitude->friends);
        text += "\n";
    }
    if (manifest.inventory)
        text += inventoryLines(*manifest.inventory);
    const auto command = [&](const char* key, const ManifestCommand& c) {
        text += std::format("{} {} {} {}", key, c.label.find(' ') == std::string::npos ? c.label : "\"" + c.label + "\"", c.objectClass, c.function);
        for (const std::string& arg : c.args)
            text += " " + arg;
        text += '\n';
    };
    for (const ManifestCommand& c : manifest.shows)
        command("show", c);
    for (const ManifestCommand& c : manifest.calls)
        command("button", c);
    for (const ManifestCondition& c : manifest.conditions)
        text += std::format("unavailable \"{}\" \"{}\" {} {}\n", c.label, c.reason, c.objectClass, c.function);
    // The World page's rows: "world" after the kind of each of their lines (written above without it).
    std::string paged;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        std::string kind, label, after;
        if (syntax::firstWord(line, kind, after) && (kind == "button" || kPageableKinds.contains(kind)) && !after.starts_with("world ") &&
            syntax::firstWord(after, label, after) && std::ranges::contains(manifest.world, label))
            line.insert(kind.size(), " world");
        paged += line + (end < text.size() ? "\n" : "");
        at = end + 1;
    }
    return paged;
}

} // namespace xm
