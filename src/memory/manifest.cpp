// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "memory/manifest.hpp"

#include "core/loot_rules.hpp"
#include "core/pattern.hpp"
#include "core/read_number.hpp"
#include "core/text_pieces.hpp"

#include <algorithm>
#include <bit>
#include <ranges>
#include <cmath>
#include <format>
#include <array>
#include <set>
#include <span>
#include <map>
#include <initializer_list>
#include <limits>
#include <utility>

namespace xm::memory {

std::optional<TableField> tableFieldOf(std::string_view word); // below, with the raise lines

namespace {

constexpr int kDisplacementBytes = 4;
constexpr int kMostAfter = 4; // bytes an instruction may have past its displacement: a number of its own

// The whole text as a number of that type, in that base ("C", "-3", "0.5"); nothing for anything else.
template <typename Number>
std::optional<Number> wholeNumber(std::string_view text, int base = 10)
{
    Number number{};
    if (!readNumber(text, number, base))
        return std::nullopt;
    if constexpr (std::is_floating_point_v<Number>)
        if (!std::isfinite(number)) // from_chars takes inf, nan
            return std::nullopt;
    return number;
}

std::optional<Kind> kindOf(std::string_view word)
{
    if (word == "byte")
        return Kind::Byte;
    if (word == "int")
        return Kind::Int;
    if (word == "float")
        return Kind::Float;
    return std::nullopt;
}

constexpr std::uint32_t kBitsInByte = 8;
constexpr std::string_view kBitValue = "bit:";    // one bit of a byte (hold and overlayhide lines)
constexpr std::string_view kIconField = "{icon";  // a pictures line's name: where an item's icon number goes

// A number of that kind, as its bits; none for anything else (a byte beyond 0..255 too).
std::optional<std::uint32_t> bitsOfNumber(Kind kind, std::string_view number)
{
    if (kind == Kind::Float) {
        const auto value = wholeNumber<float>(number);
        return value ? std::optional(std::bit_cast<std::uint32_t>(*value)) : std::nullopt;
    }
    const auto value = wholeNumber<std::int32_t>(number);
    if (!value || (kind == Kind::Byte && (*value < 0 || *value > std::numeric_limits<std::uint8_t>::max())))
        return std::nullopt;
    return static_cast<std::uint32_t>(*value);
}

// A hold line's value, "byte:1", "int:-5", "float:2.5": its kind and its bits; none for anything else.
std::optional<std::pair<Kind, std::uint32_t>> heldValue(std::string_view text)
{
    const std::size_t colon = text.find(':');
    const auto kind = colon == std::string_view::npos ? std::nullopt : kindOf(text.substr(0, colon));
    const auto bits = kind ? bitsOfNumber(*kind, text.substr(colon + 1)) : std::nullopt;
    return bits ? std::optional(std::pair{*kind, *bits}) : std::nullopt;
}

// Two words apart at `separator` ("a,b"), none without it or with an empty side.
std::optional<std::pair<std::string, std::string>> splitAt(const std::string& text, char separator)
{
    const std::size_t at = text.find(separator);
    if (at == std::string::npos || at == 0 || at + 1 == text.size())
        return std::nullopt;
    return std::pair(text.substr(0, at), text.substr(at + 1));
}

// A bit's number, 0 to 7; none past a byte's.
std::optional<std::uint8_t> bitNumber(std::string_view digits)
{
    const auto n = wholeNumber<std::uint32_t>(digits);
    return n && *n < kBitsInByte ? std::optional(static_cast<std::uint8_t>(*n)) : std::nullopt;
}

// The same as a byte's mask.
std::optional<std::uint8_t> bitMask(std::string_view digits)
{
    const auto bit = bitNumber(digits);
    return bit ? std::optional(static_cast<std::uint8_t>(1u << *bit)) : std::nullopt;
}

// A "bit:<n>" word's bit; none for another word, or a bit past a byte's.
std::optional<std::uint8_t> bitOf(std::string_view word)
{
    return word.starts_with(kBitValue) ? bitNumber(word.substr(kBitValue.size())) : std::nullopt;
}

// A "bit:<n>[,<n>...]" word's bits, as a byte's mask; none for another word, a bit past a byte's, or one given twice.
std::optional<std::uint8_t> bitsOf(std::string_view word)
{
    if (!word.starts_with(kBitValue))
        return std::nullopt;
    std::uint8_t mask = 0;
    for (const auto digits : std::views::split(word.substr(kBitValue.size()), ',')) {
        const auto bit = bitNumber(std::string_view(digits));
        if (!bit || (mask >> *bit & 1u))
            return std::nullopt;
        mask = static_cast<std::uint8_t>(mask | 1u << *bit);
    }
    return mask;
}

// What `read` makes of the last of `words`, taken off them; none, the words left as they are, when it is not that or is
// the only one.
template <typename Read>
auto takeLast(std::vector<std::string>& words, Read read) -> decltype(read(words.back()))
{
    auto taken = words.size() >= 2 ? read(words.back()) : std::nullopt;
    if (taken)
        words.pop_back();
    return taken;
}

} // namespace

// A place's words, "Flags+C" or "Data 8 6C"; nothing when a word is not a name or hexadecimal.
std::optional<Place> placeOf(const std::vector<std::string>& words)
{
    if (words.empty())
        return std::nullopt;
    Place place;
    const std::string& first = words.front();
    const std::size_t plus = first.find('+');
    place.base = first.substr(0, plus);
    if (place.base.empty())
        return std::nullopt;
    if (plus != std::string::npos) {
        const auto offset = wholeNumber<std::uint32_t>(std::string_view(first).substr(plus + 1), 16);
        if (!offset)
            return std::nullopt;
        place.offset = *offset;
    }
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto hop = wholeNumber<std::uint32_t>(words[i], 16);
        if (!hop)
            return std::nullopt;
        place.hops.push_back(*hop);
    }
    return place;
}

namespace {

constexpr std::string_view kPlaceUsage = "<base>[+<hex>] [<hex>]...";

// An items line's filter, "byte@3E=7,8", "u16@1A6=1", "id%10000=0", "digit2=0"; nothing for anything else.
std::optional<ItemFilter> filterOf(std::string_view text)
{
    const std::size_t equal = text.find('=');
    if (equal == std::string_view::npos)
        return std::nullopt;
    ItemFilter filter;
    filter.negated = equal > 0 && text[equal - 1] == '!';
    const std::string_view what = text.substr(0, filter.negated ? equal - 1 : equal);
    const auto field = [&](std::string_view prefix, ItemFilter::Field kind, int base) {
        if (!what.starts_with(prefix))
            return false;
        const auto at = wholeNumber<std::uint32_t>(what.substr(prefix.size()), base);
        if (!at)
            return false;
        filter.field = kind;
        filter.at = *at;
        return true;
    };
    constexpr int kHex = 16, kDecimal = 10;
    if (!field("byte@", ItemFilter::Field::Byte, kHex) && !field("u16@", ItemFilter::Field::U16, kHex) &&
        !field("id%", ItemFilter::Field::IdModulo, kDecimal) && !field("digit", ItemFilter::Field::Digit, kDecimal))
        return std::nullopt;
    constexpr std::uint32_t kIdDigits = 20; // a 64-bit id's decimal digits: ranks 0 to 19
    if ((filter.field == ItemFilter::Field::IdModulo && filter.at == 0) || (filter.field == ItemFilter::Field::Digit && filter.at >= kIdDigits))
        return std::nullopt;
    const auto parts = syntax::commaParts(text.substr(equal + 1));
    if (!parts)
        return std::nullopt;
    for (const std::string_view part : *parts) {
        const auto value = wholeNumber<std::int64_t>(part);
        if (!value)
            return std::nullopt;
        filter.values.push_back(*value);
    }
    return filter;
}

// Text categories, comma-separated, each a whole number from 0 ("11,310"); nothing for anything else.
std::optional<std::vector<int>> categoriesOf(const std::string& text)
{
    const auto parts = syntax::commaParts(text);
    if (!parts)
        return std::nullopt;
    std::vector<int> numbers;
    for (const std::string_view part : *parts) {
        const auto number = wholeNumber<int>(part);
        if (!number || *number < 0)
            return std::nullopt;
        numbers.push_back(*number);
    }
    return numbers;
}

constexpr std::string_view kItemsUsage = "items <Group> names=<n>[,<n>...] [captions=<n>[,<n>...]] kind=<hex> [icon=<hex>] [mapicon=<name>] [+nolevels] <Table> [filter]...";

// An items line's group, from its row (its options checked); nothing, with `why` for a filter, when a part is wrong.
std::optional<ItemGroup> itemGroupOf(const syntax::Row& row, std::string& why)
{
    ItemGroup group{.group = row.label, .noLevels = row.flags.contains("nolevels")};
    if (const std::string icon = row.option("icon"); !icon.empty()) {
        constexpr int kHexIcon = 16;
        group.icon = wholeNumber<std::uint32_t>(icon, kHexIcon);
        if (!group.icon)
            return std::nullopt;
    }
    group.mapIcon = row.option("mapicon");
    if (!group.mapIcon.empty() && !xm::knownIcon(group.mapIcon)) {
        why = "mapicon=<a drawn icon: bottle, drop, stone, rune, key, spirit, scroll, leaf, bag...>";
        return std::nullopt;
    }
    const auto names = categoriesOf(row.option("names"));
    constexpr int kHex = 16;
    const auto kind = wholeNumber<std::uint32_t>(row.option("kind"), kHex);
    if (!names || !kind)
        return std::nullopt;
    group.names = *names;
    group.kind = *kind;
    for (const auto& [option, field] : {std::pair{"weight", &group.weight}, std::pair{"value", &group.value}}) {
        if (const std::string text = row.option(option); !text.empty()) {
            *field = tableFieldOf(text);
            if (!*field) {
                why = std::string(option) + "=<byte|u16|int|float>@<hex>";
                return std::nullopt;
            }
        }
    }
    if (const std::string captions = row.option("captions"); !captions.empty()) {
        const auto found = categoriesOf(captions);
        if (!found)
            return std::nullopt;
        group.captions = *found;
    }
    const std::vector<std::string> words = syntax::wordsOf(row.payload);
    group.table = words.front(); // the payload is never empty
    for (std::size_t i = 1; i < words.size(); ++i) {
        auto filter = filterOf(words[i]);
        if (!filter) {
            why = "a filter is byte@<hex>, u16@<hex>, id%<m> or digit<k>, then =<values>";
            return std::nullopt;
        }
        group.filters.push_back(std::move(*filter));
    }
    return group;
}

} // namespace

bool Manifest::AddOn::has(std::uint32_t item, std::optional<std::uint32_t> icon) const
{
    const auto within = [](const std::vector<Range>& ranges, std::uint32_t n) {
        return std::ranges::any_of(ranges, [n](const Range& range) { return range.first <= n && n <= range.second; });
    };
    return within(items, item) || (icon && within(icons, *icon));
}

bool Manifest::drawsMap(std::uint32_t map) const
{
    return std::ranges::any_of(worldMaps, [map](const WorldMap& line) { return line.area == map || std::ranges::contains(line.only, map); });
}

bool Manifest::movesIn(std::uint32_t map) const
{
    return drawsMap(map) || std::ranges::contains(openMaps, map);
}

bool holdsAll(const std::vector<ItemFilter>& filters, std::uint64_t id, const std::function<std::optional<std::uint8_t>(std::uint32_t)>& byteAt,
              const std::function<std::optional<std::uint16_t>(std::uint32_t)>& u16At)
{
    for (const ItemFilter& filter : filters) {
        std::optional<std::int64_t> value;
        switch (filter.field) {
        case ItemFilter::Field::Byte:
            if (const auto byte = byteAt(filter.at))
                value = *byte;
            break;
        case ItemFilter::Field::U16:
            if (const auto word = u16At(filter.at))
                value = *word;
            break;
        case ItemFilter::Field::IdModulo:
            value = static_cast<std::int64_t>(id % filter.at);
            break;
        case ItemFilter::Field::Digit: {
            constexpr std::uint64_t kTen = 10;
            std::uint64_t rest = id;
            for (std::uint32_t k = 0; k < filter.at; ++k)
                rest /= kTen;
            value = static_cast<std::int64_t>(rest % kTen);
            break;
        }
        }
        if (!value || (std::ranges::find(filter.values, *value) == filter.values.end()) != filter.negated)
            return false;
    }
    return true;
}

std::string_view modelName(std::string_view name)
{
    return name.substr(name.rfind('-') + 1); // none: npos + 1, the whole name
}

std::optional<std::uint32_t> modelRow(std::string_view name)
{
    constexpr std::uint32_t kKinds = 1000; // a kind's models
    name = modelName(name);
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    name.remove_prefix(static_cast<std::size_t>(std::ranges::find_if(name, digit) - name.begin()));
    const std::size_t second = name.find('_');
    if (second == std::string_view::npos)
        return std::nullopt;
    const auto kind = wholeNumber<std::uint32_t>(name.substr(0, second));
    name.remove_prefix(second + 1);
    const auto model = wholeNumber<std::uint32_t>(name.substr(0, name.find('_')));
    return kind && model && *kind < kKinds && *model < kKinds ? std::optional(*kind * kKinds + *model) : std::nullopt;
}

std::string mapTileName(const std::string& pattern, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t mask)
{
    std::string name = pattern;
    const auto put = [&](std::string_view field, const std::string& value) {
        if (const std::size_t at = name.find(field); at != std::string::npos)
            name.replace(at, field.size(), value);
    };
    put("{level}", std::to_string(level));
    put("{x}", std::format("{:02}", x));
    put("{y}", std::format("{:02}", y));
    put("{mask}", std::format("{:08x}", mask));
    return name;
}

std::string pictureName(const std::string& pattern, std::uint32_t icon)
{
    const std::size_t open = pattern.find(kIconField);
    const std::size_t close = open == std::string::npos ? std::string::npos : pattern.find('}', open);
    if (close == std::string::npos)
        return pattern;
    std::string number = std::to_string(icon);
    constexpr std::size_t kIconWord = kIconField.size();
    if (pattern[open + kIconWord] == ':')
        if (const auto width = wholeNumber<std::size_t>(std::string_view(pattern).substr(open + kIconWord + 1, close - open - kIconWord - 1));
            width && *width > number.size())
            number.insert(0, *width - number.size(), '0');
    return pattern.substr(0, open) + number + pattern.substr(close + 1);
}

bool unnamed(std::u16string_view name)
{
    return name.empty() || name.front() == u'[' || std::ranges::all_of(name, [](char16_t c) { return c == u' ' || c == u'\n'; });
}

bool leveled(std::u16string_view name)
{
    std::size_t digits = 0;
    while (digits < name.size() && name[name.size() - 1 - digits] >= u'0' && name[name.size() - 1 - digits] <= u'9')
        ++digits;
    constexpr std::u16string_view kPlus = u" +";
    return digits > 0 && name.substr(0, name.size() - digits).ends_with(kPlus);
}

std::optional<std::uintptr_t> follow(std::uintptr_t start, const Place& place,
                                     const std::function<std::optional<std::uintptr_t>(std::uintptr_t)>& readPointer)
{
    std::uintptr_t at = start + place.offset;
    for (const std::uint32_t hop : place.hops) {
        const auto pointer = readPointer(at);
        if (!pointer || *pointer == 0)
            return std::nullopt;
        at = *pointer + hop;
    }
    return at;
}

// A base line's base; none with `why` when it does not read, or names one of `bases` again.
std::optional<Base> baseOf(const std::string& rest, const std::vector<Base>& bases, std::string& why)
{
    const auto row = syntax::row(rest, syntax::Pages::Player, {"disp", "next"}, {"code"}, why);
    if (!row)
        return std::nullopt;
    Base base{row->label, row->payload};
    base.code = row->flags.contains("code");
    for (auto [name, field] : {std::pair{"disp", &Base::displacement}, std::pair{"next", &Base::next}})
        if (const std::string option = row->option(name); !option.empty()) {
            const auto number = wholeNumber<int>(option);
            if (!number || *number < 0) {
                why = std::string(name) + " is a number of bytes";
                return std::nullopt;
            }
            base.*field = *number;
        }
    const std::vector<int> pattern = parsePattern(base.signature);
    const int after = base.next - base.displacement - kDisplacementBytes;
    if (pattern.empty())
        why = "the signature is hexadecimal bytes and ??";
    else if (!base.code && base.displacement + kDisplacementBytes > static_cast<int>(pattern.size()))
        why = "the displacement lies beyond the signature";
    else if (!base.code && (after < 0 || after > kMostAfter))
        why = "next is where the displacement's instruction ends, 4 to 8 bytes past disp";
    else if (std::ranges::any_of(bases, [&](const Base& other) { return other.name == base.name; }))
        why = base.name + " given twice";
    else
        return base;
    return std::nullopt;
}

// An option's whole number, 0 when the option is not given; none when it is no number.
std::optional<std::uint32_t> numberOr0(const std::string& text)
{
    return text.empty() ? std::optional<std::uint32_t>(0) : wholeNumber<std::uint32_t>(text);
}

constexpr std::string_view kInventoryUsage = "inventory size=<n> item=<hex> quantity=<hex> [levels=<n>] <place>";

// An inventory line's entry layout, and the words of its place (the caller's to read); none with `why` when it does not
// read.
std::optional<std::pair<Manifest::Inventory, std::string>> inventoryOf(const std::string& rest, std::string& why)
{
    const auto row = syntax::row("entries " + rest, syntax::Pages::Player, why); // the row's label: a word of its own
    if (!row || !syntax::onlyKnown(*row, {"size", "item", "quantity", "levels"}, {}, why))
        return std::nullopt;
    constexpr int kHex = 16;
    const auto size = wholeNumber<std::uint32_t>(row->option("size"));
    const auto item = wholeNumber<std::uint32_t>(row->option("item"), kHex);
    const auto quantity = wholeNumber<std::uint32_t>(row->option("quantity"), kHex);
    const auto levels = numberOr0(row->option("levels"));
    constexpr std::uint64_t kWord = 4;
    constexpr std::uint32_t kMostEntrySize = 0x1000; // larger is no inventory entry: a typo
    if (!size || !item || !quantity || !levels || *size > kMostEntrySize || *item + kWord > *size || *quantity + kWord > *size) {
        why = "the item and quantity lie in the entry, at most 4096 bytes";
        return std::nullopt;
    }
    return std::pair{Manifest::Inventory{{}, *size, *item, *quantity, *levels}, row->payload};
}

constexpr std::string_view kRaiseUsage = "raise <label> [above=<n>] <Table> <byte|u16>@<hex>=<n>...";

std::uint32_t TableField::size() const
{
    return width == Width::Byte ? sizeof(std::uint8_t) : width == Width::U16 ? sizeof(std::uint16_t) : sizeof(std::uint32_t);
}

bool below(const TableField& field, std::uint32_t a, std::uint32_t b)
{
    switch (field.width) {
    case TableField::Width::Int:
        return std::bit_cast<std::int32_t>(a) < std::bit_cast<std::int32_t>(b);
    case TableField::Width::Float:
        return std::bit_cast<float>(a) < std::bit_cast<float>(b);
    default:
        return a < b;
    }
}

std::uint32_t scaled(const TableField& field, std::uint32_t own, float factor)
{
    const auto within = [&](double value, double least, double most) { return std::clamp(std::round(value * factor), least, most); };
    switch (field.width) {
    case TableField::Width::Float:
        return std::bit_cast<std::uint32_t>(std::bit_cast<float>(own) * factor);
    case TableField::Width::Int:
        return std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(
            within(std::bit_cast<std::int32_t>(own), std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max())));
    case TableField::Width::U16:
        return static_cast<std::uint32_t>(within(own, 0, std::numeric_limits<std::uint16_t>::max()));
    default:
        return static_cast<std::uint32_t>(within(own, 0, std::numeric_limits<std::uint8_t>::max()));
    }
}

// A table's field, "<byte|u16|int|float>@<hex>"; none when it does not read.
std::optional<TableField> tableFieldOf(std::string_view word)
{
    using Width = TableField::Width;
    static constexpr std::pair<std::string_view, Width> kWidths[] = {
        {"byte", Width::Byte}, {"u16", Width::U16}, {"int", Width::Int}, {"float", Width::Float}};
    const std::size_t at = word.find('@');
    if (at == std::string_view::npos)
        return std::nullopt;
    const auto width = std::ranges::find(kWidths, word.substr(0, at), &std::pair<std::string_view, Width>::first);
    const auto offset = wholeNumber<std::uint32_t>(word.substr(at + 1), 16);
    if (width == std::ranges::end(kWidths) || !offset)
        return std::nullopt;
    return TableField{width->second, *offset, 0};
}

// A table and its fields, "<Table> <width>@<hex>..."; none unless every word after the table is a field.
std::optional<std::vector<TableField>> tableFieldsOf(const std::vector<std::string>& words)
{
    std::vector<TableField> fields;
    for (std::size_t k = 1; k < words.size(); ++k) {
        const auto field = tableFieldOf(words[k]);
        if (!field)
            return std::nullopt;
        fields.push_back(*field);
    }
    return fields.empty() ? std::nullopt : std::optional(std::move(fields));
}

// A raise line's field with its value ("u16@3A=999", "int@4=-1", "float@10=0.5"); none when it does not read, or
// its value does not fit the width.
std::optional<TableField> raisedFieldOf(std::string_view word)
{
    const std::size_t equal = word.find('=');
    if (equal != std::string_view::npos && word.starts_with(kBitValue)) { // bit:<n>@<hex>=<0|1>: one bit of a byte
        const std::size_t at = word.find('@');
        const auto mask = at < equal ? bitMask(word.substr(kBitValue.size(), at - kBitValue.size())) : std::nullopt;
        const auto offset = mask ? wholeNumber<std::uint32_t>(word.substr(at + 1, equal - at - 1), 16) : std::nullopt;
        const auto value = wholeNumber<std::uint32_t>(word.substr(equal + 1));
        if (!offset || !value || *value > 1)
            return std::nullopt;
        return TableField{TableField::Width::Byte, *offset, *value, *mask};
    }
    auto field = equal == std::string_view::npos ? std::nullopt : tableFieldOf(word.substr(0, equal));
    if (!field)
        return std::nullopt;
    const std::string_view text = word.substr(equal + 1);
    using Width = TableField::Width;
    if (field->width == Width::Float) {
        const auto number = wholeNumber<float>(text);
        if (!number)
            return std::nullopt;
        field->value = std::bit_cast<std::uint32_t>(*number);
        return field;
    }
    if (field->width == Width::Int) {
        const auto number = wholeNumber<std::int32_t>(text);
        if (!number)
            return std::nullopt;
        field->value = std::bit_cast<std::uint32_t>(*number);
        return field;
    }
    const std::uint32_t most = field->width == Width::U16 ? std::numeric_limits<std::uint16_t>::max() : std::numeric_limits<std::uint8_t>::max();
    const auto number = wholeNumber<std::uint32_t>(text);
    if (!number || *number > most)
        return std::nullopt;
    field->value = *number;
    return field;
}

// A raise line's switch; none with `why` when it does not read.
std::optional<Raise> raiseOf(const std::string& rest, std::string& why)
{
    const auto row = syntax::row(rest, syntax::Pages::Player, {"above"}, {"lower", "all"}, why);
    if (!row)
        return std::nullopt;
    const auto above = numberOr0(row->option("above"));
    if (!above) {
        why = "above is a whole number";
        return std::nullopt;
    }
    const bool lower = row->flags.contains("lower");
    if (lower && !row->option("above").empty()) {
        why = "+lower takes no above=";
        return std::nullopt;
    }
    const std::vector<std::string> words = syntax::wordsOf(row->payload);
    if (words.size() < 2) {
        why = "a table and at least one field";
        return std::nullopt;
    }
    const bool all = row->flags.contains("all");
    if (all && (lower || !row->option("above").empty())) {
        why = "+all takes no +lower or above=";
        return std::nullopt;
    }
    Raise raise{row->label, words.front(), {}, *above, lower, all};
    for (std::size_t k = 1; k < words.size(); ++k) {
        const auto field = raisedFieldOf(words[k]);
        if (!field) {
            why = words[k] + ": bit:<0 to 7>@<hex>=<0|1>, byte@<hex>=<0 to 255>, u16@<hex>=<0 to 65535>, int@<hex>=<n> or float@<hex>=<x>";
            return std::nullopt;
        }
        raise.fields.push_back(*field);
    }
    return raise;
}

// Two raised fields over the same bytes of a table: the second's own would be the first's raise, never given back; ""
// when none.
std::string raiseOverlap(const std::vector<Raise>& raises)
{
    struct Span {
        std::string_view table;
        std::uint32_t begin, end;
    };
    std::vector<Span> spans;
    for (const Raise& raise : raises)
        for (const TableField& field : raise.fields) {
            const Span span{raise.table, field.at, field.at + field.size()};
            if (std::ranges::any_of(spans, [&](const Span& other) { return other.table == span.table && span.begin < other.end && other.begin < span.end; }))
                return std::format("raise {}: a field of {} another raise already changes", raise.label, raise.table);
            spans.push_back(span);
        }
    return {};
}

constexpr std::string_view kSummonUsage = "summoner <Group> <place> <hex>=<byte|int|float>:<number|{id}|{row@<hex>}>|position[+<x>,<y>,<z>]...";
constexpr std::string_view kSummonKeepUsage = "summoner keep <function> <hex>=<kind>:<value>... if <hex>=<kind>:<value>...";
constexpr std::string_view kUnsummonUsage = "summoner remove <place> <hex>=<kind>:<value>...";

// A summon line's field, "E0=int:{id}", "20=int:{row@4}", "28=byte:1" or "A0=position+1.5,0,1.5"; none when it does
// not read.
std::optional<SummonField> summonFieldOf(std::string_view word)
{
    const std::size_t equal = word.find('=');
    if (equal == std::string_view::npos)
        return std::nullopt;
    const auto at = wholeNumber<std::uint32_t>(word.substr(0, equal), 16);
    if (!at)
        return std::nullopt;
    SummonField field{.at = *at};
    std::string_view value = word.substr(equal + 1);
    constexpr std::string_view kPosition = "position";
    if (value.starts_with(kPosition)) {
        field.source = SummonField::Source::Position;
        field.kind = Kind::Float;
        value.remove_prefix(kPosition.size());
        if (value.empty())
            return field;
        if (value.front() != '+')
            return std::nullopt;
        const auto parts = syntax::commaParts(value.substr(1)); // x, y, z: any finite numbers, alike or not
        constexpr std::size_t kAxes = 3;
        if (!parts || parts->size() != kAxes)
            return std::nullopt;
        for (std::size_t axis = 0; axis < kAxes; ++axis) {
            const auto number = wholeNumber<float>((*parts)[axis]);
            if (!number || !std::isfinite(*number))
                return std::nullopt;
            field.moved[axis] = *number;
        }
        return field;
    }
    const std::size_t colon = value.find(':');
    const auto kind = colon == std::string_view::npos ? std::nullopt : kindOf(value.substr(0, colon));
    if (!kind)
        return std::nullopt;
    field.kind = *kind;
    const std::string_view what = value.substr(colon + 1);
    constexpr std::string_view kId = "{id}", kRow = "{row@";
    if (what == kId || what.starts_with(kRow)) {
        if (*kind == Kind::Float)
            return std::nullopt; // an id is whole
        if (what == kId) {
            field.source = SummonField::Source::Id;
            return field;
        }
        if (!what.ends_with('}'))
            return std::nullopt;
        const auto rowAt = wholeNumber<std::uint32_t>(what.substr(kRow.size(), what.size() - kRow.size() - 1), 16);
        if (!rowAt)
            return std::nullopt;
        field.source = SummonField::Source::RowInt;
        field.rowAt = *rowAt;
        return field;
    }
    const auto held = heldValue(value);
    if (!held)
        return std::nullopt;
    field.number = held->second;
    return field;
}

// Words read as fields from `from` on; false with `why` at the first that does not read.
bool summonFieldsOf(const std::vector<std::string>& words, std::size_t from, std::vector<SummonField>& fields, std::string& why)
{
    for (std::size_t k = from; k < words.size(); ++k) {
        const auto field = summonFieldOf(words[k]);
        if (!field) {
            why = words[k] + ": not a field";
            return false;
        }
        fields.push_back(*field);
    }
    if (fields.empty())
        why = "at least one field";
    return !fields.empty();
}

// The words before the first field (a place), the rest fields.
std::size_t firstField(const std::vector<std::string>& words)
{
    const auto found = std::ranges::find_if(words, [](const std::string& word) { return word.find('=') != std::string::npos; });
    return static_cast<std::size_t>(found - words.begin());
}

bool usesPosition(const std::vector<SummonField>& fields)
{
    return std::ranges::any_of(fields, [](const SummonField& field) { return field.source == SummonField::Source::Position; });
}

// What the camera, characters, mark and kill lines need of each other and the rest; "" when they hold.
std::string overlayError(const Manifest& manifest)
{
    // +table marks read a params table, not the assets line
    const bool assetMarks = std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return !mark.assets.empty() || mark.treasure; });
    if (assetMarks != manifest.assets.has_value())
        return "mark +asset (or +treasure) and the assets line go together";
    const bool treasureMarks = std::ranges::any_of(manifest.marks, &MarkLine::treasure);
    if (treasureMarks != (manifest.treasures && manifest.eventFlags))
        return "mark +treasure, the treasures and the eventflags lines go together";
    if (manifest.treasures && !manifest.params)
        return "treasures: needs a params line (the lots' table)";
    if (manifest.treasures && manifest.treasures->itemAt && !manifest.messages)
        return "treasures names=: needs a messages line (the game's texts naming the lots' items)";
    if (std::ranges::any_of(manifest.marks, &MarkLine::gather) &&
        !(manifest.assets && !manifest.assets->gatherTable.empty() && manifest.treasures && manifest.treasures->itemAt))
        return "mark +gather: needs the assets line's gather= and the treasures line's names= (what each gives)";
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.table.has_value(); }) &&
        !(manifest.params && manifest.tile && manifest.located && manifest.position))
        return "mark +table: needs params, position, area with tile= and located lines (each row's map turned into the character's)";
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.table && (mark.table->nameAt || mark.table->regionAt); }) &&
        !manifest.messages)
        return "mark +table name= or region=: needs a messages line (the game's texts)";
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.table && mark.table->listed(); }) &&
        !(manifest.messages && manifest.eventFlags))
        return "mark +table rows=: needs messages and eventflags lines (the rows' names, and whether each is done with)";
    if (manifest.assets && !(manifest.tile && manifest.located && manifest.position))
        return "assets: needs position, area with tile= and located lines (each map's frame turned into the character's)";
    // A camera line alone serves the free camera (the view it turns as).
    if ((manifest.characters || !manifest.marks.empty() || (manifest.camera && !manifest.freeCamera)) &&
        !(manifest.camera && manifest.characters && !manifest.marks.empty()))
        return "camera, characters and mark lines go together: the view, what is around, and the page's switches";
    if (!manifest.overlayHides.empty() && !manifest.characters) // the Overlay page: a camera line alone is the free camera's
        return "overlayhide lines need the Overlay page's lines (camera, characters, mark)";
    if (!manifest.kill.empty()) {
        const auto mark = std::ranges::find(manifest.marks, manifest.kill, &MarkLine::label);
        if (mark == manifest.marks.end() || !mark->hostile)
            return std::format("kill: no +hostile mark line {}", manifest.kill);
        if (manifest.characters->health.hops.empty() || !manifest.position)
            return "kill: needs the characters line's health and a position line";
    }
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.named != MarkLine::Named::Any; }) &&
        !(manifest.characters && manifest.characters->name))
        return "mark: +named and +unnamed need the characters line's name=";
    if (manifest.characters && manifest.characters->name && (!manifest.messages || !manifest.params))
        return "characters: name= needs messages and params lines (the table and texts naming them)";
    return {};
}

// Whether that base is one of data, where a function (+code) is wanted; one no line gives is told apart (placeBases).
bool notCode(const Manifest& manifest, const std::string& name)
{
    const auto function = std::ranges::find(manifest.bases, name, &Base::name);
    return function != manifest.bases.end() && !function->code;
}

// What the hold lines with loot= need of the others; "" when they hold.
std::string lootError(const Manifest& manifest)
{
    for (const Loot& loot : manifest.loots) {
        for (const std::string& name : {loot.function, loot.button})
            if (!name.empty() && notCode(manifest, name))
                return std::format("hold {} loot=: base {} is no function (+code)", loot.label, name);
        for (const std::string& group : loot.quest)
            if (!std::ranges::contains(manifest.items, group, &ItemGroup::group))
                return std::format("hold {} quest=: no items line {}", loot.label, group);
        if (manifest.tick.empty() || !manifest.catalog() || !manifest.tile || !manifest.located || !manifest.position)
            return "hold loot=: needs the tick and items lines, an area line with tile=, position and located lines";
        if (!loot.manager && std::ranges::none_of(manifest.marks, &MarkLine::gather))
            return "hold loot=plants: needs the +gather marks (the plants not gathered yet)";
    }
    return {};
}

// What the summon, summonkeep and unsummon lines need of the others; "" when they hold.
std::string summonError(const Manifest& manifest)
{
    if (!manifest.summons.empty() && !manifest.catalog())
        return "summon lines need the Add items page's lines (their items)";
    if (!manifest.summons.empty() && manifest.tick.empty())
        return "summon lines need a tick line (the request written on the game's thread, never beside it)";
    for (const Summon& summon : manifest.summons) {
        if (std::ranges::none_of(manifest.items, [&](const ItemGroup& group) { return group.group == summon.group; }))
            return std::format("summon {}: no items line of that group", summon.group);
        if (!manifest.position && usesPosition(summon.fields))
            return std::format("summon {}: position needs a position line", summon.group);
    }
    if ((manifest.summonKeep || manifest.unsummon) && manifest.summons.empty())
        return "summoner keep and summoner remove lines need a summoner line";
    if (manifest.foes && manifest.treasureFiles.empty())
        return "foes: needs treasurefiles lines (the map files it reads)";
    if (!manifest.foePictures.empty() && !manifest.foeSummon)
        return "foes pictures: needs a foes summon line (the foes it shows)";
    if (manifest.foeSummon && (!manifest.foes || manifest.summons.empty() || !manifest.messages || !manifest.params))
        return "foes summon: needs foes, summoner, messages and params lines (the foes, the summon it goes through, their names and tables)";
    if (manifest.unsummon && !manifest.position && usesPosition(manifest.unsummon->fields))
        return "summoner remove: position needs a position line";
    if (manifest.summonKeep) {
        const auto function = std::ranges::find(manifest.bases, manifest.summonKeep->function, &Base::name);
        if (function != manifest.bases.end() && !function->code)
            return std::format("summoner keep: base {} is no function (+code)", manifest.summonKeep->function);
        if (usesPosition(manifest.summonKeep->fields) || usesPosition(manifest.summonKeep->conditions))
            return "summoner keep: no position there (its fields are the place's own)";
    }
    return {};
}

constexpr std::string_view kCameraUsage = "camera <place> matrix=<hex> fov=<hex> [widest=<w>:<h>] [+yup]";
constexpr std::string_view kCharactersUsage = "characters <place> entry=<hex> position=<hops> [health=<hops> most=<hops>] [name=<hex>:<Table>@<hex>:<n>] [friends=<hops>:<hex>]";
constexpr std::string_view kMarkUsage = "mark <label> icon=<icon> [+hostile|+neutral|+friend] <byte@<hex>=<n>,...|u16@<hex>=<n>,...>...";

// A characters line's hops ("190,68,70"): hexadecimal, comma-separated; none when one is not.
std::optional<Place> hopsOf(std::string_view text)
{
    const auto parts = syntax::commaParts(text);
    if (!parts)
        return std::nullopt;
    Place place;
    for (const std::string_view part : *parts) {
        const auto hop = wholeNumber<std::uint32_t>(part, 16);
        if (!hop)
            return std::nullopt;
        place.hops.push_back(*hop);
    }
    return place;
}

// A word's option: its name and value ("entry=10": "entry", "10"); both empty when the word is no option.
std::pair<std::string_view, std::string_view> optionOf(std::string_view word)
{
    const std::size_t equal = word.find('=');
    if (equal == std::string_view::npos || equal == 0 || equal + 1 == word.size())
        return {};
    return {word.substr(0, equal), word.substr(equal + 1)};
}

// A line's words split: its options ("entry=10") by name, its flags ("+yup"), the rest (a place's words) in order.
struct Options {
    std::map<std::string, std::string, std::less<>> named;
    std::set<std::string, std::less<>> flags;
    std::vector<std::string> rest;
};
Options optionsOf(const std::vector<std::string>& words)
{
    Options options;
    for (const std::string& word : words)
        if (const auto [name, value] = optionOf(word); !name.empty())
            options.named[std::string(name)] = value;
        else if (word.starts_with('+'))
            options.flags.insert(word.substr(1));
        else
            options.rest.push_back(word);
    return options;
}

// The camera line's camera; none with `why` when it does not read. Its place's words are the ones without "=" nor "+".
std::optional<Camera> cameraOf(const std::vector<std::string>& words, std::string& why)
{
    const Options options = optionsOf(words);
    constexpr int kHex = 16;
    const auto number = [&](std::string_view name) {
        const auto found = options.named.find(name);
        return found == options.named.end() ? std::nullopt : wholeNumber<std::uint32_t>(found->second, kHex);
    };
    const auto place = placeOf(options.rest);
    const auto matrix = number("matrix"), fov = number("fov");
    // widest=16:9: two whole numbers, neither zero.
    double widest = 0;
    const auto aspect = options.named.find("widest");
    if (aspect != options.named.end()) {
        const std::string& text = aspect->second;
        const std::size_t colon = text.find(':');
        const auto w = colon == std::string::npos ? std::nullopt : wholeNumber<std::uint32_t>(text.substr(0, colon), 10);
        const auto h = colon == std::string::npos ? std::nullopt : wholeNumber<std::uint32_t>(text.substr(colon + 1), 10);
        if (!w || !h || *w == 0 || *h == 0) {
            why = "widest=<width>:<height>, two whole numbers";
            return std::nullopt;
        }
        widest = static_cast<double>(*w) / *h;
    }
    const std::size_t named = 2 + (aspect != options.named.end() ? 1 : 0);
    if (!place || !matrix || !fov || options.named.size() != named || std::ranges::any_of(options.flags, [](const std::string& flag) { return flag != "yup"; })) {
        why = "a place, matrix and fov";
        return std::nullopt;
    }
    return Camera{*place, *matrix, *fov, options.flags.contains("yup"), widest};
}

// A characters line's name= ("60:FoeTable@C:18"); none when it does not read.
std::optional<CharacterName> characterNameOf(std::string_view text)
{
    const std::size_t first = text.find(':'), last = text.rfind(':');
    if (first == std::string_view::npos || last == first)
        return std::nullopt;
    const std::string_view row = text.substr(first + 1, last - first - 1);
    const std::size_t at = row.find('@');
    constexpr int kHex = 16;
    const auto chrAt = wholeNumber<std::uint32_t>(text.substr(0, first), kHex);
    const auto rowAt = at == std::string_view::npos ? std::nullopt : wholeNumber<std::uint32_t>(row.substr(at + 1), kHex);
    const auto category = wholeNumber<int>(text.substr(last + 1));
    if (!chrAt || !rowAt || at == 0 || !category || *category < 0)
        return std::nullopt;
    return CharacterName{*chrAt, std::string(row.substr(0, at)), *rowAt, *category};
}

// A characters list's entry: from a pointer to this many bytes.
bool goodEntry(std::uint32_t bytes)
{
    constexpr std::uint32_t kPointer = sizeof(std::uint64_t), kMostEntry = 0x1000;
    return bytes >= kPointer && bytes <= kMostEntry;
}

// A characters line's friends= ("1B7B0:8"), from the line's own base; none when it does not read.
std::optional<CharacterList> friendsOf(std::string_view text, const Place& list)
{
    const std::size_t colon = text.find(':');
    auto place = hopsOf(text.substr(0, colon));
    const auto entry = colon == std::string_view::npos ? std::nullopt : wholeNumber<std::uint32_t>(text.substr(colon + 1), 16);
    if (!place || !entry || !goodEntry(*entry))
        return std::nullopt;
    place->base = list.base;
    return CharacterList{std::move(*place), *entry};
}

// The characters line's list; none with `why` when it does not read.
std::optional<Characters> charactersOf(const std::vector<std::string>& words, std::string& why)
{
    const Options options = optionsOf(words);
    const auto option = [&](std::string_view name) {
        const auto found = options.named.find(name);
        return found == options.named.end() ? std::optional<std::string>() : std::optional(found->second);
    };
    constexpr int kHex = 16;
    const auto entry = option("entry") ? wholeNumber<std::uint32_t>(*option("entry"), kHex) : std::nullopt;
    const auto position = option("position") ? hopsOf(*option("position")) : std::nullopt;
    const auto health = option("health") ? hopsOf(*option("health")) : std::nullopt;
    const auto most = option("most") ? hopsOf(*option("most")) : std::nullopt;
    const auto posture = option("posture") ? hopsOf(*option("posture")) : std::nullopt;
    const auto list = placeOf(options.rest);
    Characters characters;
    if (const auto name = option("name")) {
        characters.name = characterNameOf(*name);
        if (!characters.name) {
            why = *name + ": name=<hex>:<Table>@<hex>:<category>";
            return std::nullopt;
        }
    }
    const bool known = std::ranges::all_of(options.named, [](const auto& pair) {
        return std::ranges::contains(std::array{"entry", "position", "health", "most", "posture", "name", "friends"}, std::string_view(pair.first));
    });
    if (!list || !entry || !goodEntry(*entry) || !position || health.has_value() != most.has_value() ||
        option("posture").has_value() != posture.has_value() || (posture && !health) || !known || !options.flags.empty()) {
        why = "a place, entry (8 to 0x1000 bytes), position, and health with most (posture= with them)";
        return std::nullopt;
    }
    if (const auto friends = option("friends")) {
        characters.friends = friendsOf(*friends, *list);
        if (!characters.friends) {
            why = *friends + ": friends=<hops>:<entry size>";
            return std::nullopt;
        }
    }
    characters.list = {*list, *entry};
    characters.position = *position;
    characters.health = health.value_or(Place{});
    characters.most = most.value_or(Place{});
    characters.posture = posture.value_or(Place{});
    return characters;
}

// A holdmax line's switch, "<label> max=<hex> count=<n> <place>"; none (with `why` from the row) when it does not read.
// A hold with max= and count=: the ints held at their most (on the Player page).
std::optional<HoldMax> holdMaxOf(const syntax::Row& row, std::string& why)
{
    constexpr std::uint32_t kMostInts = 32; // more ints held in a row is no gauge list: a typo
    if (row.page == syntax::Page::World || !syntax::onlyKnown(row, {"max", "count"}, {}, why))
        return std::nullopt;
    const auto max = wholeNumber<std::uint32_t>(row.option("max"), 16);
    const auto count = wholeNumber<std::uint32_t>(row.option("count"));
    const auto place = max && count && *count >= 1 && *count <= kMostInts ? placeOf(syntax::wordsOf(row.payload)) : std::nullopt;
    if (!place)
        return std::nullopt;
    return HoldMax{row.label, *place, *max, *count};
}

// A regen line's choice, "<label> max=<hex> <percents> <place>"; none (with `why` from the row) when it does not read.
// A hold with regen=: an int raised toward its most (on the Player page).
std::optional<Regen> regenOf(const syntax::Row& row, std::string& why)
{
    if (row.page == syntax::Page::World || !syntax::onlyKnown(row, {"max", "regen"}, {}, why))
        return std::nullopt;
    const auto max = wholeNumber<std::uint32_t>(row.option("max"), 16);
    auto percents = max ? syntax::numbers(row.option("regen")) : std::nullopt;
    if (!percents || std::ranges::any_of(*percents, [](float percent) { return percent <= 0; }))
        return std::nullopt;
    const auto place = placeOf(syntax::wordsOf(row.payload));
    if (!place)
        return std::nullopt;
    return Regen{row.label, std::move(*percents), *place, *max};
}

// A hold line's value kept at a place; none (with `usage`, and `why` when a part of it is wrong) when it does not read.
// Whether a hold with loot= or type= is one the Auto loot page can drive: one of the two, a word it knows, the number of its
// kind, and none of a switch's options.
static bool goodAutoLoot(const Hold& hold)
{
    const bool distance = hold.loot == Hold::kLootDistance;
    const bool known = hold.loot.empty() || distance || hold.loot == Hold::kLootOn || loot::sourceNamed(hold.loot);
    const bool plain = !hold.world && !hold.menuOpen && !hold.bits && !hold.off;
    return known && plain && (hold.loot.empty() || hold.type.empty()) && hold.kind == (distance ? Kind::Float : Kind::Byte);
}

std::optional<Hold> heldOf(const std::string& payload, std::string& usage)
{
    std::vector<std::string> words = syntax::wordsOf(payload);
    if (words.size() < 2)
        return std::nullopt;
    const std::string held = words.back();
    words.pop_back();
    // bit:<n>[,<n>...]: some bits of a byte, each 0 to 7; held as the byte kind, its value 1.
    const auto bits = held.starts_with(kBitValue) ? bitsOf(held) : std::optional<std::uint8_t>(std::uint8_t{0});
    if (!bits) {
        usage += ": a bit is 0 to 7, each once";
        return std::nullopt;
    }
    const auto value = *bits ? std::optional(std::pair{Kind::Byte, std::uint32_t{1}}) : heldValue(held);
    const auto place = value ? placeOf(words) : std::nullopt;
    return place ? std::optional(Hold{.place = *place, .kind = value->first, .value = value->second, .bits = *bits}) : std::nullopt;
}

std::optional<Hold> holdOf(const std::string& rest, std::string& usage, std::string& why)
{
    usage = std::format("hold [world] <label> [off=<n>] {} <byte:<n>|int:<n>|float:<x>|bit:<n>[,<n>...]>", kPlaceUsage);
    const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {"off", "loot", "type"}, {"menuopen"}, why);
    auto held = row ? heldOf(row->payload, usage) : std::nullopt;
    if (!held)
        return std::nullopt;
    Hold& hold = *held;
    if (const std::string off = row->option("off"); !off.empty()) {
        hold.off = bitsOfNumber(hold.kind, off);
        if (!hold.off || hold.bits) {
            usage += ": off= is a number as the value's, for no bit";
            return std::nullopt;
        }
    }
    hold.world = row->page == syntax::Page::World, hold.label = row->label, hold.menuOpen = row->flags.contains("menuopen");
    hold.loot = row->option("loot"), hold.type = row->option("type");
    std::ranges::replace(hold.type, '_', ' ');
    if (hold.autoLoot() && !goodAutoLoot(hold)) {
        usage = std::format("hold <label> <loot=<on|ground|bodies|plants|chests>|type=<group>> {0} byte:1, or loot=distance {0} float:<metres>", kPlaceUsage);
        return std::nullopt;
    }
    return hold;
}

constexpr std::string_view kEyesUsage =
    "hold pausewand <label> shown=<function>,<hex> eyes=<function>,<n>,<cm ahead>,<cm up> [hide=<hex>,<hex>,<hex>,<hex>:<n>,...] "
    "[masks=<hex>,<hex>:<bit>,...] [turn=<function>,<hex>,<function>,<hex> [free=<hex>,...:<hex>[/<hex>,...:<hex>]...]] "
    "[follow=<function>,<hex>,<hex>,<hex>,<hex>] [fades=<function>] <place>, once";

// The hexadecimal numbers between a text's commas, as many as `count`; none otherwise.
std::optional<std::vector<std::uint32_t>> hexes(std::string_view text, std::size_t count)
{
    const auto numbers = hopsOf(text);
    return numbers && numbers->hops.size() == count ? std::optional(numbers->hops) : std::nullopt;
}

// The turn= option and its free= one, "<hex>,...:<hex>" between slashes; none when one does not read.
std::optional<Eyes::Turn> turnOf(const syntax::Row& row)
{
    const std::string text = row.option("turn"), free = row.option("free");
    const auto names = syntax::commaParts(text);
    const auto locked = names && names->size() == 4 ? wholeNumber<std::uint32_t>((*names)[1], 16) : std::nullopt;
    const auto at = locked ? wholeNumber<std::uint32_t>((*names)[3], 16) : std::nullopt;
    if (!at)
        return std::nullopt;
    Eyes::Turn turn{.targets = std::string((*names)[0]), .locked = *locked, .face = std::string((*names)[2]), .at = *at};
    if (free.empty())
        return turn;
    for (const auto& piece : free | std::views::split('/')) {
        const auto parts = splitAt(std::string(piece.begin(), piece.end()), ':');
        const auto hops = parts ? hopsOf(parts->first) : std::nullopt;
        const auto value = parts ? wholeNumber<std::uint8_t>(parts->second, 16) : std::nullopt;
        if (!hops || !value)
            return std::nullopt;
        turn.free.emplace_back(hops->hops, *value);
    }
    return turn;
}

// The follow= option; none when it does not read.
std::optional<Eyes::Follow> followOf(const std::string& text)
{
    const auto halves = splitAt(text, ',');
    const auto at = halves ? hexes(halves->second, 4) : std::nullopt;
    return at ? std::optional(Eyes::Follow{halves->first, (*at)[0], (*at)[1], (*at)[2], (*at)[3]}) : std::nullopt;
}

// The parts a hide= option leaves out, then the bits a masks= option sets; false when one does not read.
bool hiddenOf(const syntax::Row& row, Eyes& eyes)
{
    if (const std::string hide = row.option("hide"); !hide.empty()) {
        constexpr std::uint32_t kMostParts = 64; // a body's parts: a larger number is a typo
        const auto halves = splitAt(hide, ':');
        const auto way = halves ? hexes(halves->first, 4) : std::nullopt;
        const auto parts = halves ? syntax::commaParts(halves->second) : std::nullopt;
        if (!way || !parts)
            return false;
        eyes.model = (*way)[0], eyes.parts = (*way)[1], eyes.drawn = (*way)[2], eyes.flags = (*way)[3];
        for (const std::string_view part : *parts) {
            const auto number = wholeNumber<std::uint32_t>(part);
            if (!number || *number >= kMostParts)
                return false;
            eyes.hidden.push_back(*number);
        }
    }
    const std::string masks = row.option("masks");
    const auto parts = masks.empty() ? std::nullopt : syntax::commaParts(masks);
    const auto at = parts && parts->size() >= 2 ? wholeNumber<std::uint32_t>(parts->front(), 16) : std::nullopt;
    if (!at)
        return masks.empty();
    eyes.masksAt = *at;
    for (const std::string_view part : *parts | std::views::drop(1)) {
        const auto halves = splitAt(std::string(part), ':');
        const auto offset = halves ? wholeNumber<std::uint32_t>(halves->first, 16) : std::nullopt;
        const auto bit = halves ? bitNumber(halves->second) : std::nullopt;
        if (!offset || !bit)
            return false;
        eyes.masks.emplace_back(*offset, static_cast<std::uint8_t>(1u << *bit));
    }
    return true;
}

// A hold line of the menu's own page, `pausewand` taken off.
std::optional<Eyes> eyesOf(std::string_view rest, std::string& why)
{
    constexpr double kFarthest = 50; // centimetres from the head's point: further, a typo
    const auto row = syntax::row(rest, syntax::Pages::Player, {"shown", "eyes", "hide", "masks", "turn", "free", "follow", "fades"}, {}, why);
    const auto character = row ? placeOf(syntax::wordsOf(row->payload)) : std::nullopt;
    if (!character)
        return std::nullopt;
    Eyes eyes{.label = row->label, .character = *character, .fades = row->option("fades")};
    const std::string shownText = row->option("shown"), eyesText = row->option("eyes"), follow = row->option("follow");
    const auto shown = syntax::commaParts(shownText), point = syntax::commaParts(eyesText);
    const auto shownAt = shown && shown->size() == 2 ? wholeNumber<std::uint32_t>((*shown)[1], 16) : std::nullopt;
    const bool pointed = point && point->size() == 4;
    const auto id = pointed ? wholeNumber<std::uint32_t>((*point)[1]) : std::nullopt;
    const auto ahead = pointed ? wholeNumber<double>((*point)[2]) : std::nullopt, up = pointed ? wholeNumber<double>((*point)[3]) : std::nullopt;
    if (!shownAt || !id || !ahead || !up || !(std::abs(*ahead) <= kFarthest) || !(std::abs(*up) <= kFarthest) || !hiddenOf(*row, eyes))
        return std::nullopt;
    eyes.shown = shown->front(), eyes.shownAt = *shownAt;
    eyes.point = point->front(), eyes.pointId = *id, eyes.ahead = *ahead, eyes.up = *up;
    if ((!row->option("turn").empty() || !row->option("free").empty()) && !(eyes.turn = turnOf(*row)))
        return std::nullopt;
    if (!follow.empty() && !(eyes.follow = followOf(follow)))
        return std::nullopt;
    return eyes;
}

// The game's functions an eyes line names.
std::vector<std::string> functionsOf(const Eyes& eyes)
{
    std::vector<std::string> names{eyes.shown, eyes.point};
    if (eyes.turn)
        names.insert(names.end(), {eyes.turn->targets, eyes.turn->face});
    if (eyes.follow)
        names.push_back(eyes.follow->function);
    if (!eyes.fades.empty())
        names.push_back(eyes.fades);
    return names;
}

// What that line needs of the others; "" when it holds.
std::string eyesError(const Manifest& manifest)
{
    if (!manifest.eyes)
        return {};
    if (!manifest.camera || !manifest.position)
        return "hold pausewand needs the camera and position lines (the view it starts from, the character's place)";
    for (const std::string& name : functionsOf(*manifest.eyes))
        if (notCode(manifest, name))
            return std::format("hold pausewand: base {} is no function (+code)", name);
    return {};
}

constexpr std::string_view kLootUsage =
    "hold <label> near=<metres> loot=<ground|bodies|chests> lists=<hex>,... node=<id>,<area>,<position>,<count>,<items>:<size> ready=<hex>:<bit> "
    "[chain=<before>,<after>] [quest=<group>,...] [combat=<base>,<hex>,...] <function> <manager's place>, or loot=plants part=<hex> button=<function> <function>";

// A "<base>,<hop>,<hop>..." option; none when it does not read.
static std::optional<Place> placeOption(const std::string& text)
{
    const auto path = splitAt(text, ',');
    auto place = path ? hopsOf(path->second) : std::nullopt;
    if (place)
        place->base = path->first;
    return place;
}

// Where a lying thing's node holds what (lists=, node=, ready= and chain=); false when one does not read.
static bool lootNode(const syntax::Row& row, Loot& loot)
{
    const auto lists = hopsOf(row.option("lists"));
    const auto node = splitAt(row.option("node"), ':'), ready = splitAt(row.option("ready"), ':');
    constexpr std::size_t kFields = 5; // id, area, position, count, items
    const auto fields = node ? hexes(node->first, kFields) : std::nullopt;
    const auto size = node ? wholeNumber<std::uint32_t>(node->second, 16) : std::nullopt;
    const auto readyAt = ready ? wholeNumber<std::uint32_t>(ready->first, 16) : std::nullopt;
    const auto mask = ready ? bitMask(ready->second) : std::nullopt;
    if (!lists || !fields || !size || *size < sizeof(std::uint32_t) || !readyAt || !mask)
        return false;
    loot.lists = lists->hops;
    loot.id = (*fields)[0], loot.area = (*fields)[1], loot.position = (*fields)[2], loot.count = (*fields)[3], loot.items = (*fields)[4];
    loot.itemSize = *size, loot.readyAt = *readyAt, loot.readyBit = *mask;
    if (const std::string chain = row.option("chain"); !chain.empty()) {
        const auto ends = hexes(chain, 2);
        if (!ends)
            return false;
        loot.chain = {(*ends)[0], (*ends)[1]};
    }
    return true;
}

// A hold with near=, on the Auto loot page; none when it does not read.
std::optional<Loot> lootOf(const syntax::Row& row, std::string& why)
{
    if (row.page == syntax::Page::World ||
        !syntax::onlyKnown(row, {"near", "loot", "lists", "node", "ready", "chain", "quest", "combat", "part", "button"}, {}, why))
        return std::nullopt;
    Loot loot{.label = row.label};
    const auto source = loot::sourceNamed(row.option("loot"));
    std::vector<std::string> words = syntax::wordsOf(row.payload);
    if (!source || !readNumber(row.option("near"), loot.within) || !std::isfinite(loot.within) || loot.within <= 0 || words.empty())
        return std::nullopt;
    loot.source = *source;
    loot.function = words.front();
    words.erase(words.begin());
    if (const std::string combat = row.option("combat"); !combat.empty() && !(loot.combat = placeOption(combat)))
        return std::nullopt;
    if (const std::string quest = row.option("quest"); !quest.empty()) {
        const auto groups = syntax::commaParts(quest);
        if (!groups)
            return std::nullopt;
        for (const std::string_view group : *groups)
            std::ranges::replace(loot.quest.emplace_back(group), '_', ' ');
    }
    const bool plants = loot::kSources[loot.source].word == "plants";
    const bool lying = std::ranges::any_of(std::array{"lists", "node", "ready", "chain"}, [&](const char* option) { return !row.option(option).empty(); });
    const bool grown = !row.option("part").empty() || !row.option("button").empty();
    if (plants) {
        const auto part = wholeNumber<std::uint32_t>(row.option("part"), 16);
        loot.button = row.option("button");
        if (lying || !part || loot.button.empty() || !words.empty())
            return std::nullopt;
        loot.part = *part;
        return loot;
    }
    loot.manager = placeOf(words);
    return !grown && loot.manager && lootNode(row, loot) ? std::optional(std::move(loot)) : std::nullopt;
}

std::optional<Show> showOf(const std::string& rest, std::string& usage, std::string& why)
{
    usage = std::format("show <label> <byte|int|float> {}", kPlaceUsage);
    const auto row = syntax::row(rest, syntax::Pages::Player, {}, {}, why);
    std::vector<std::string> words = row ? syntax::wordsOf(row->payload) : std::vector<std::string>{};
    const auto kind = words.empty() ? std::nullopt : kindOf(words.front());
    if (!kind)
        return std::nullopt;
    words.erase(words.begin());
    const auto place = placeOf(words);
    return place ? std::optional(Show{row->label, *kind, *place}) : std::nullopt;
}

std::string valueText(Kind kind, std::uint32_t bits)
{
    switch (kind) {
    case Kind::Byte:
        return std::to_string(static_cast<std::uint8_t>(bits));
    case Kind::Int:
        return std::to_string(static_cast<std::int32_t>(bits));
    case Kind::Float:
        return std::format("{:.1f}", std::bit_cast<float>(bits));
    }
    return "";
}

// An events= option, "<files>:<type>:<first int>"; none when it does not read.
std::optional<Multiplier::Events> eventsOf(std::string_view text)
{
    constexpr std::uint32_t kMostFiles = 10000;
    const std::size_t one = text.find(':'), two = one == std::string_view::npos ? one : text.find(':', one + 1);
    if (two == std::string_view::npos)
        return std::nullopt;
    const auto files = wholeNumber<std::uint32_t>(text.substr(0, one));
    const auto type = wholeNumber<std::uint32_t>(text.substr(one + 1, two - one - 1));
    const auto first = wholeNumber<std::int32_t>(text.substr(two + 1));
    if (!files || !*files || *files > kMostFiles || !type || !first)
        return std::nullopt;
    return Multiplier::Events{*files, *type, *first};
}

// The floats of a row of `size` bytes those words name, each on bytes of its own (two on the same ones would multiply each
// other's at every pass); none when one does not read, or without any.
static std::optional<std::vector<TableField>> rowFloatsOf(std::span<const std::string> words, std::uint32_t size)
{
    std::vector<TableField> floats;
    for (const std::string& word : words) {
        const auto field = tableFieldOf(word);
        const auto shared = [&](const TableField& other) { return std::max(other.at, field->at) - std::min(other.at, field->at) < sizeof(float); };
        if (!field || field->width != TableField::Width::Float || field->at + sizeof(float) > size || std::ranges::any_of(floats, shared))
            return std::nullopt;
        floats.push_back(*field);
    }
    return floats.empty() ? std::nullopt : std::optional(std::move(floats));
}

// rows='s "<hex>:<name>,<name>...", then the list's place and its rows' floats, into a multiplier; false when one does not
// read.
static bool ofRows(Multiplier& read, const std::string& rows, const std::vector<std::string>& words)
{
    const auto parts = splitAt(rows, ':');
    const auto size = parts ? wholeNumber<std::uint32_t>(parts->first, 16) : std::nullopt;
    const auto names = parts ? syntax::commaParts(parts->second) : std::nullopt;
    if (!size || !names)
        return false;
    const auto floatsAt = std::ranges::find_if(words, [](const std::string& word) { return word.contains('@'); });
    const auto place = placeOf({words.begin(), floatsAt});
    const auto floats = rowFloatsOf({floatsAt, words.end()}, *size);
    if (!place || !floats)
        return false;
    read.place = *place;
    read.fields = *floats;
    read.rows = Multiplier::Rows{*size, {names->begin(), names->end()}};
    return true;
}

// A choice line's multiplier, of a place's number, of a table's fields, or of animation events' length; none (with `usage`,
// and `why` from the row) when it does not read.
std::optional<Multiplier> multiplierOf(const std::string& rest, std::string& usage, std::string& why)
{
    usage = std::format("choice [world] <label> factors=<1,1.5,2...> [+bonus] {} or <Table> <byte|u16|int|float>@<hex>...", kPlaceUsage);
    const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {"from", "factors", "events", "rows"}, {"bonus"}, why);
    if (!row)
        return std::nullopt;
    Multiplier read{.world = row->page == syntax::Page::World, .label = row->label, .bonus = row->flags.contains("bonus")};
    std::vector<std::string> words = syntax::wordsOf(row->payload);
    // A table's fields, then (with from=) the filters on the rows of from='s table.
    const auto filtersAt = std::ranges::find_if(words, [](const std::string& word) { return word.contains('='); });
    std::vector<ItemFilter> filters;
    for (auto word = filtersAt; word != words.end(); ++word) {
        const auto filter = filterOf(*word);
        if (!filter) {
            usage = std::format("{}: not a filter (byte@<hex>=, u16@<hex>=, id%<n>=, digit<n>=)", *word);
            return std::nullopt;
        }
        filters.push_back(*filter);
    }
    words.erase(filtersAt, words.end());
    const auto factors = syntax::numbers(row->option("factors"));
    if (!factors || !std::ranges::contains(*factors, 1.0f) || std::ranges::any_of(*factors, [](float factor) { return factor <= 0; }))
        return std::nullopt; // above 0, and one of them the game's own
    read.factors = *factors;
    if (const std::string rows = row->option("rows"); !rows.empty()) {
        usage = "choice [world] <label> factors=<factors> rows=<hex>:<name>,<name>... <base>[+<hex>] [<hex>...] float@<hex>...";
        if (read.bonus || !row->option("from").empty() || !row->option("events").empty() || !filters.empty() || !ofRows(read, rows, words))
            return std::nullopt;
        return read;
    }
    const auto fields = tableFieldsOf(words);
    const std::string from = row->option("from"), events = row->option("events");
    if (!events.empty()) {
        read.events = eventsOf(events);
        if (!read.events || fields || !from.empty()) {
            usage = std::format("choice <label> factors=<factors> events=<files>:<type>:<first int> {}", kPlaceUsage);
            return std::nullopt;
        }
    }
    if (!from.empty() || !filters.empty()) {
        const std::size_t colon = from.find(':');
        const auto field = colon == std::string::npos ? std::nullopt : tableFieldOf(std::string_view(from).substr(colon + 1));
        if (!fields || !field || field->width != TableField::Width::Int) {
            usage = "choice ... from=<Table>:int@<hex> factors=<factors> <Table> <width>@<hex>... [filters on from's rows]";
            return std::nullopt;
        }
        read.from = Multiplier::Source{from.substr(0, colon), *field, std::move(filters)};
    }
    if (read.bonus && (fields || read.events))
        return std::nullopt; // a place's only
    if (fields) {
        read.table = words[0];
        read.fields = *fields;
        return read;
    }
    const auto place = placeOf(words);
    if (!place)
        return std::nullopt;
    read.place = *place;
    return read;
}

std::string multipliersDiffer(const std::vector<Multiplier>& lines)
{
    for (const Multiplier& a : lines)
        for (const Multiplier& b : lines)
            if (a.label == b.label && (a.factors != b.factors || a.world != b.world))
                return std::format("choice {}: its lines give different factors or pages", a.label);
    return {};
}

std::string patchesError(const std::vector<CodePatch>& patches, const std::vector<Base>& bases)
{
    for (const CodePatch& patch : patches) {
        const auto base = std::ranges::find(bases, patch.place.base, &Base::name);
        if (base == bases.end())
            continue;
        if (!base->code)
            return std::format("patch {}: base {} is no code (+code)", patch.label, patch.place.base);
        if (patch.place.offset + patch.bytes.size() > parsePattern(base->signature).size())
            return std::format("patch {}: it writes past the signature of base {}, which must reach the bytes replaced", patch.label, patch.place.base);
    }
    return {};
}

std::optional<CodePatch> patchOf(const std::string& rest, std::string& why)
{
    constexpr std::size_t kMostBytes = 64; // a longer patch is no switch's: a typo
    // `pausewand` first: the switch on the menu's own page (what the game does before any save: its logos).
    std::string_view after = rest;
    const bool pausewand = syntax::takeMenuPage(after);
    const auto row = syntax::row(after, pausewand ? syntax::Pages::Player : syntax::Pages::PlayerOrWorld, why);
    const std::vector<std::string> words = row ? syntax::wordsOf(row->payload) : std::vector<std::string>{};
    if (!row || !syntax::onlyKnown(*row, {}, {"menuopen", "fullwidth"}, why) || words.size() < 2 || words.size() - 1 > kMostBytes)
        return std::nullopt;
    const auto place = placeOf({words.front()});
    if (!place)
        return std::nullopt;
    CodePatch patch{row->label, *place, {}, row->page == syntax::Page::World, row->flags.contains("menuopen"), row->flags.contains("fullwidth"), pausewand};
    for (std::size_t k = 1; k < words.size(); ++k) {
        const auto byte = words[k].size() == 2 ? wholeNumber<std::uint32_t>(words[k], 16) : std::nullopt;
        if (!byte) {
            why = words[k] + " is no byte";
            return std::nullopt;
        }
        patch.bytes.push_back(static_cast<std::uint8_t>(*byte));
    }
    return patch;
}

const Base* StartPatches::baseOf(const CodePatch& patch) const
{
    const auto found = std::ranges::find(bases, patch.place.base, &Base::name);
    return found == bases.end() ? nullptr : &*found;
}

std::string addStartPatch(std::string_view key, const std::string& rest, StartPatches& lines, std::string& why)
{
    if (key == "base") {
        auto base = baseOf(rest, lines.bases, why);
        if (!base)
            return std::string(kBaseUsage);
        lines.bases.push_back(std::move(*base));
        return {};
    }
    auto patch = patchOf(rest, why);
    if (!patch || !patch->pausewand || patch->menuOpen || patch->fullWidth)
        return "patch pausewand <label> <base>[+<hex>] <hex byte>...";
    lines.patches.push_back(std::move(*patch));
    return {};
}

std::string startPatchesError(const StartPatches& lines)
{
    for (const CodePatch& patch : lines.patches)
        if (!lines.baseOf(patch))
            return std::format("patch {}: no base line named {}", patch.label, patch.place.base);
    return patchesError(lines.patches, lines.bases);
}

// The option `name=`'s text, taken out of the words; none when it is missing.
std::optional<std::string> takeOption(std::vector<std::string>& words, std::string_view name)
{
    const std::string prefix = std::string(name) + "=";
    const auto at = std::ranges::find_if(words, [&](const std::string& word) { return word.starts_with(prefix); });
    if (at == words.end())
        return std::nullopt;
    std::string value = at->substr(prefix.size());
    words.erase(at);
    return value;
}

// The hexadecimal option `name=`, taken out of the words; none when it is missing or no number.
std::optional<std::uint32_t> takeHex(std::vector<std::string>& words, std::string_view name)
{
    const auto text = takeOption(words, name);
    return text ? wholeNumber<std::uint32_t>(*text, 16) : std::nullopt;
}

// Whole numbers and ranges of them, "3,10-19", in that base; none when one does not read or ends before it starts.
std::optional<std::vector<Manifest::AddOn::Range>> rangesOf(const std::string& text, int base)
{
    const auto parts = syntax::commaParts(text);
    if (!parts)
        return std::nullopt;
    std::vector<Manifest::AddOn::Range> ranges;
    for (const std::string_view part : *parts) {
        const std::size_t dash = part.find('-');
        const auto first = wholeNumber<std::uint32_t>(part.substr(0, dash), base);
        const auto last = dash == std::string_view::npos ? first : wholeNumber<std::uint32_t>(part.substr(dash + 1), base);
        if (!first || !last || *last < *first)
            return std::nullopt;
        ranges.emplace_back(*first, *last);
    }
    return ranges;
}

// A give line's addon=, icons= and ids=, taken out of its words: false when one is wrong or misses the others.
bool takeAddOn(std::vector<std::string>& words, std::optional<Manifest::AddOn>& addOn)
{
    const auto app = takeOption(words, "addon"), icons = takeOption(words, "icons"), items = takeOption(words, "ids");
    if (!app)
        return !icons && !items;
    const auto number = wholeNumber<std::uint32_t>(*app);
    const auto byIcon = rangesOf(icons.value_or(""), 10), byItem = rangesOf(items.value_or(""), 16);
    if (!number || (!icons && !items) || (icons && !byIcon) || (items && !byItem))
        return false;
    addOn = Manifest::AddOn{*number, byIcon.value_or(std::vector<Manifest::AddOn::Range>{}), byItem.value_or(std::vector<Manifest::AddOn::Range>{})};
    return true;
}

// An assets line, "<place> list=<hex> part=<hex> position=<hex>"; none when it does not read.
std::optional<Assets> assetsOf(std::vector<std::string> words)
{
    const auto list = takeHex(words, "list"), part = takeHex(words, "part"), position = takeHex(words, "position");
    const auto gatherText = takeOption(words, "gather"), gatheredText = takeOption(words, "gathered");
    Assets assets;
    if (gatherText || gatheredText) { // "<table>@<hex>" and "<hex>:<bit>", together
        const auto gather = gatherText ? splitAt(*gatherText, '@') : std::nullopt;
        const auto gathered = gatheredText ? splitAt(*gatheredText, ':') : std::nullopt;
        const auto lot = gather ? wholeNumber<std::uint32_t>(gather->second, 16) : std::nullopt;
        const auto at = gathered ? wholeNumber<std::uint32_t>(gathered->first, 16) : std::nullopt;
        const auto mask = gathered ? bitMask(gathered->second) : std::nullopt;
        if (!lot || !at || !mask)
            return std::nullopt;
        assets.gatherTable = gather->first, assets.gatherLot = *lot, assets.gatheredAt = *at, assets.gatheredBit = *mask;
    }
    const auto tree = list && part && position ? placeOf(words) : std::nullopt;
    if (!tree)
        return std::nullopt;
    assets.tree = *tree, assets.list = *list, assets.part = *part, assets.position = *position;
    return assets;
}

// An eventflags line, "<place> divisor=<hex> size=<hex> blocks=<hex> tree=<hex>"; none when it does not read.
std::optional<EventFlags> eventFlagsOf(std::vector<std::string> words)
{
    const auto divisor = takeHex(words, "divisor"), size = takeHex(words, "size"), blocks = takeHex(words, "blocks"),
               tree = takeHex(words, "tree");
    const auto place = divisor && size && blocks && tree ? placeOf(words) : std::nullopt;
    if (!place)
        return std::nullopt;
    return EventFlags{*place, *divisor, *size, *blocks, *tree};
}

// "<hex>:<n>", an offset and the int that must lie there; none when it does not read.
std::optional<std::pair<std::uint32_t, std::uint32_t>> offsetIsOf(std::string_view text)
{
    const std::size_t colon = text.find(':');
    const auto at = colon != std::string_view::npos ? wholeNumber<std::uint32_t>(text.substr(0, colon), 16) : std::nullopt;
    const auto value = at ? wholeNumber<std::uint32_t>(text.substr(colon + 1)) : std::nullopt;
    return value ? std::optional(std::pair{*at, *value}) : std::nullopt;
}

// Pairs of whole numbers, "<n>=<n>,..."; none when one does not read.
std::optional<std::vector<std::pair<std::uint32_t, std::uint32_t>>> numberPairs(const std::string& text)
{
    std::vector<std::pair<std::uint32_t, std::uint32_t>> pairs;
    for (const std::string& part : partsOf(text, ',')) {
        const auto pair = splitAt(part, '=');
        const auto first = pair ? wholeNumber<std::uint32_t>(pair->first) : std::nullopt;
        const auto second = pair ? wholeNumber<std::uint32_t>(pair->second) : std::nullopt;
        if (!first || !second)
            return std::nullopt;
        pairs.emplace_back(*first, *second);
    }
    return pairs;
}

// A treasures line's entity= and given= values, "<entity>=<lot>,...": both, with the line's position= (a lot's place is
// its part's); false when they do not read.
bool readGiven(const std::string& entity, const std::string& given, Treasures& treasures)
{
    const auto at = wholeNumber<std::uint32_t>(entity, 16);
    auto pairs = numberPairs(given);
    if (!at || *at == 0 || !pairs || treasures.position == 0 ||
        std::ranges::contains(*pairs, 0u, &std::pair<std::uint32_t, std::uint32_t>::first)) // 0: a part without an entity number
        return false;
    treasures.entity = *at;
    treasures.given = std::move(*pairs);
    return true;
}

// A treasures line's names= value, "<item at>@<kind at>:<kind>=<category>,..."; false when it does not read.
bool readLotNames(const std::string& value, Treasures& treasures)
{
    const auto parts = splitAt(value, ':');
    const auto offsets = parts ? splitAt(parts->first, '@') : std::nullopt;
    const auto itemAt = offsets ? wholeNumber<std::uint32_t>(offsets->first, 16) : std::nullopt;
    const auto kindAt = offsets ? wholeNumber<std::uint32_t>(offsets->second, 16) : std::nullopt;
    const auto pairs = parts ? numberPairs(parts->second) : std::nullopt;
    if (!itemAt || !kindAt || !pairs)
        return false;
    treasures.itemAt = *itemAt;
    treasures.itemKindAt = *kindAt;
    for (const auto& [kind, category] : *pairs) {
        if (category > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
            return false;
        treasures.itemTexts.emplace_back(kind, static_cast<int>(category));
    }
    return true;
}

// A treasures line, "magic=<text> lists=<hex> events=<n> parts=<n> kind=<hex>:<n> data=<hex> part=<hex> lot=<hex>
// <Table>@<hex>"; none when it does not read.
std::optional<Treasures> treasuresOf(std::vector<std::string> words)
{
    Treasures line;
    const auto magic = takeOption(words, "magic");
    const auto lists = takeHex(words, "lists"), data = takeHex(words, "data"), part = takeHex(words, "part"), lot = takeHex(words, "lot");
    const auto events = takeOption(words, "events"), parts = takeOption(words, "parts"), kind = takeOption(words, "kind");
    const auto positionText = takeOption(words, "position"); // optional: map files read only with it
    const auto names = takeOption(words, "names");           // optional
    const auto entity = takeOption(words, "entity"), given = takeOption(words, "given"); // optional, together
    const auto position = positionText ? wholeNumber<std::uint32_t>(*positionText, 16) : std::optional<std::uint32_t>(0);
    const auto eventList = events ? wholeNumber<std::uint32_t>(*events) : std::nullopt;
    const auto partList = parts ? wholeNumber<std::uint32_t>(*parts) : std::nullopt;
    const auto kindIs = kind ? offsetIsOf(*kind) : std::nullopt;
    const std::size_t at = words.size() == 1 ? words[0].find('@') : std::string::npos;
    const auto flag = at != std::string::npos ? wholeNumber<std::uint32_t>(words[0].substr(at + 1), 16) : std::nullopt;
    if (!magic || magic->empty() || !lists || !data || !part || !lot || !eventList || !partList || !kindIs || !flag || at == 0 || !position)
        return std::nullopt;
    Treasures treasures{*magic, *lists, *eventList, *partList, kindIs->first, kindIs->second, *data, *part, *lot, words[0].substr(0, at), *flag,
                        *position};
    if (((entity || given) && !readGiven(entity.value_or(""), given.value_or(""), treasures)) || (names && !readLotNames(*names, treasures)))
        return std::nullopt;
    return treasures;
}

constexpr std::string_view kFoesUsage = "foes magic=<text> lists=<hex> parts=<n> kind=<hex>:<n> data=<hex> think=<hex> npc=<hex>";
constexpr std::string_view kFoeSummonUsage =
    "foes summon bosses=<Group> enemies=<Group> ash=<n>[,<n>...] buddy=<Table>:<n>:<hex>:<hex> npc=<Table> team=<hex>:<n> life=<hex>:<n>[:<row>:<n>] "
    "names=<category>:<first id>:<model divisor>:<model step>";

// A foes line; none when it does not read.
std::optional<Foes> foesOf(std::vector<std::string> words)
{
    const auto magic = takeOption(words, "magic"), parts = takeOption(words, "parts"), kind = takeOption(words, "kind");
    const auto lists = takeHex(words, "lists"), data = takeHex(words, "data"), think = takeHex(words, "think"), npc = takeHex(words, "npc");
    const auto partList = parts ? wholeNumber<std::uint32_t>(*parts) : std::nullopt;
    const auto kindIs = kind ? offsetIsOf(*kind) : std::nullopt;
    if (!magic || magic->empty() || !lists || !data || !think || !npc || !partList || !kindIs || !words.empty())
        return std::nullopt;
    return Foes{*magic, *lists, *partList, kindIs->first, kindIs->second, *data, *think, *npc};
}

std::vector<std::string> colonParts(const std::string& text)
{
    return partsOf(text, ':');
}

// A foesummon line; none when it does not read.
std::optional<FoeSummon> foeSummonOf(std::vector<std::string> words)
{
    constexpr int kHex = 16;
    FoeSummon line;
    const auto bosses = takeOption(words, "bosses"), enemies = takeOption(words, "enemies"), ash = takeOption(words, "ash");
    const auto buddy = takeOption(words, "buddy"), npc = takeOption(words, "npc"), team = takeOption(words, "team");
    const auto life = takeOption(words, "life"), names = takeOption(words, "names");
    if (!bosses || !enemies || !ash || !buddy || !npc || !team || !life || !names || !words.empty() || bosses->empty() || enemies->empty() || npc->empty())
        return std::nullopt;
    const auto buddyParts = colonParts(*buddy), teamParts = colonParts(*team), lifeParts = colonParts(*life), nameParts = colonParts(*names);
    if (buddyParts.size() != 4 || buddyParts[0].empty() || teamParts.size() != 2 || (lifeParts.size() != 2 && lifeParts.size() != 4) ||
        nameParts.size() != 4)
        return std::nullopt;
    for (const std::string& each : partsOf(*ash, ',')) {
        const auto ashId = wholeNumber<std::uint32_t>(each);
        if (!ashId)
            return std::nullopt;
        line.ashes.push_back(*ashId);
    }
    const auto scaleRow = lifeParts.size() == 4 ? wholeNumber<std::uint32_t>(lifeParts[2]) : 0;
    const auto scaleLife = lifeParts.size() == 4 ? wholeNumber<std::uint32_t>(lifeParts[3]) : 0;
    if (!scaleRow || !scaleLife || (lifeParts.size() == 4 && *scaleLife == 0))
        return std::nullopt;
    const auto buddyRow = wholeNumber<std::uint32_t>(buddyParts[1]), buddyNpc = wholeNumber<std::uint32_t>(buddyParts[2], kHex);
    const auto buddyThink = wholeNumber<std::uint32_t>(buddyParts[3], kHex);
    const auto teamAt = wholeNumber<std::uint32_t>(teamParts[0], kHex), ally = wholeNumber<std::uint32_t>(teamParts[1]);
    const auto lifeAt = wholeNumber<std::uint32_t>(lifeParts[0], kHex), boss = wholeNumber<std::uint32_t>(lifeParts[1]);
    const auto category = wholeNumber<int>(nameParts[0]);
    const auto base = wholeNumber<std::uint32_t>(nameParts[1]);
    const auto divisor = wholeNumber<std::uint32_t>(nameParts[2]), step = wholeNumber<std::uint32_t>(nameParts[3]);
    constexpr std::uint32_t kMostByte = 0xFF; // the team is a byte
    if (!buddyRow || !buddyNpc || !buddyThink || !teamAt || !ally || *ally > kMostByte || !lifeAt || !boss || !category || *category < 0 || !base ||
        !divisor || *divisor == 0 || !step || *step == 0)
        return std::nullopt;
    line = {*bosses, *enemies, std::move(line.ashes), *buddyRow, buddyParts[0], *buddyNpc, *buddyThink, *npc, *teamAt,
            *ally, *lifeAt, *boss, *scaleRow, *scaleLife, *category, *base, *divisor, *step};
    return line;
}

// "n" or "n-m", its first and last number; none when it is neither.
std::optional<std::pair<std::uint32_t, std::uint32_t>> rangeOf(std::string_view text)
{
    const std::size_t dash = text.find('-');
    const auto first = wholeNumber<std::uint32_t>(text.substr(0, dash));
    const auto last = dash == std::string_view::npos ? first : wholeNumber<std::uint32_t>(text.substr(dash + 1));
    return first && last && *first <= *last ? std::optional(std::pair(*first, *last)) : std::nullopt;
}

// A treasurefiles line, "<path with {a} {b} {c} {d}> <ranges a> <ranges b> <ranges c> <ranges d>", each ranges "n" or
// "n-m", comma-separated; none when it does not read.
std::optional<TreasureFiles> treasureFilesOf(const std::vector<std::string>& words)
{
    constexpr std::uint32_t kMostNumber = 99; // two digits
    if (words.size() != 5 || std::ranges::any_of(std::array{"{a}", "{b}", "{c}", "{d}"}, [&](const char* field) { return !words[0].contains(field); }))
        return std::nullopt;
    TreasureFiles files{words[0], {}};
    for (std::size_t letter = 0; letter < 4; ++letter)
        for (const std::string& part : partsOf(words[letter + 1], ',')) {
            const auto range = rangeOf(part);
            if (!range || range->second > kMostNumber)
                return std::nullopt;
            files.ranges[letter].push_back(*range);
        }
    return files;
}

constexpr std::string_view kTheRest = "*"; // a +treasure or +gather mark's word for all no earlier mark takes

// A mark's filter, on one of a row's fields (byte@ or u16@); none for another word.
std::optional<ItemFilter> rowFilter(const std::string& word)
{
    auto filter = filterOf(word);
    if (filter && filter->field != ItemFilter::Field::Byte && filter->field != ItemFilter::Field::U16)
        filter.reset();
    return filter;
}

// A mark's prefixes, or * alone for the rest: none kept then. Whether they read: a * among others does not.
bool takeRest(std::vector<std::string>& prefixes)
{
    if (prefixes == std::vector<std::string>{std::string(kTheRest)})
        prefixes.clear();
    return !std::ranges::contains(prefixes, kTheRest);
}

// A +table mark's rows= value, "<category>[,<category>...]:<row>=<text>[:<flag>],...": its rows, the flag the row's own id
// without one; false when it does not read.
bool readRows(const std::string& value, MarkLine::Table& table)
{
    const auto parts = splitAt(value, ':');
    auto categories = parts ? categoriesOf(parts->first) : std::nullopt;
    if (!categories)
        return false;
    table.rowsCategories = std::move(*categories);
    for (const std::string& part : partsOf(parts->second, ',')) {
        const auto row = splitAt(part, '=');
        const auto id = row ? wholeNumber<std::uint32_t>(row->first) : std::nullopt;
        const auto flagged = row ? splitAt(row->second, ':') : std::nullopt;
        const auto text = row ? wholeNumber<std::int32_t>(flagged ? flagged->first : row->second) : std::nullopt;
        const auto flag = flagged ? wholeNumber<std::uint32_t>(flagged->second) : id;
        if (!id || !text || !flag)
            return false;
        table.rows.push_back({*id, *text, *flag});
    }
    return !table.rows.empty();
}

constexpr std::string_view kTableMarkUsage =
    "+table map=<hex> position=<hex> [name=<hex>:<category>[,<category>...]] [region=<hex>:<category>[,...]] "
    "[rows=<category>[,...]:<row>=<text>[:<flag>],...] "
    "[+landmark] <Table> [byte@<hex>=<n>,...|u16@<hex>=<n>,...|id%<n>=<n>,...] with an icon, and no other flag";

// A +table mark, `mark` its label and icon: a table's rows, each a place on the maps (map=, position=, then the table and
// filters on its rows); none with `why` when it does not read.
std::optional<MarkLine> tableMarkOf(const syntax::Row& row, MarkLine mark, std::string& why)
{
    const auto map = wholeNumber<std::uint32_t>(row.option("map"), 16);
    const auto position = wholeNumber<std::uint32_t>(row.option("position"), 16);
    const std::vector<std::string> words = syntax::wordsOf(row.payload);
    // name= and region=: a text id's place and its categories; none without the option, false when it is wrong.
    const auto textAt = [&](const char* option, std::optional<std::uint32_t>& at, std::vector<int>& into) {
        const std::string text = row.option(option);
        if (text.empty())
            return true;
        const auto parts = splitAt(text, ':');
        at = parts ? wholeNumber<std::uint32_t>(parts->first, 16) : std::nullopt;
        const auto categories = parts ? categoriesOf(parts->second) : std::nullopt;
        into = categories.value_or(std::vector<int>{});
        return at && categories;
    };
    MarkLine::Table table{words.empty() ? std::string() : words.front(), map.value_or(0), position.value_or(0)};
    table.landmark = row.flags.contains("landmark");
    const std::size_t flags = table.landmark ? 2 : 1; // +table, and it
    if (row.flags.size() != flags || mark.icon.empty() || !map || !position || words.empty() || !textAt("name", table.nameAt, table.nameCategories) ||
        !textAt("region", table.regionAt, table.regionCategories) || (table.landmark && (!table.nameAt || !row.option("rows").empty())) ||
        (!row.option("rows").empty() && (table.nameAt || !readRows(row.option("rows"), table)))) {
        why = std::string(kTableMarkUsage);
        return std::nullopt;
    }
    mark.table = std::move(table);
    for (std::size_t k = 1; k < words.size(); ++k) {
        const auto filter = filterOf(words[k]); // on the row: its bytes, u16 and id
        if (!filter || filter->field == ItemFilter::Field::Digit) {
            why = std::format("{}: {}", words[k], kTableMarkUsage);
            return std::nullopt;
        }
        mark.filters.push_back(*filter);
    }
    return mark;
}

// A mark line's switch; none with `why` when it does not read.
std::optional<MarkLine> markOf(const std::string& rest, std::string& why)
{
    const auto row = syntax::row(rest, syntax::Pages::Player, {"icon", "map", "position", "name", "region", "rows"},
                                 {"hostile", "neutral", "friend", "named", "unnamed", "asset", "gather", "treasure", "table", "landmark"}, why);
    const auto side = row ? syntax::markSide(*row, why) : std::nullopt;
    if (!side)
        return std::nullopt;
    MarkLine mark{*side, row->label, row->option("icon")};
    const bool placed = !row->option("map").empty() || !row->option("position").empty();
    if (row->flags.contains("table"))
        return tableMarkOf(*row, std::move(mark), why);
    if (placed || !row->option("rows").empty() || row->flags.contains("landmark")) {
        why = "map=, position=, rows= and +landmark go with +table";
        return std::nullopt;
    }
    if (row->flags.contains("asset")) { // objects, not characters: their names' prefixes, none of the characters' flags
        mark.assets = syntax::wordsOf(row->payload);
        if (row->flags.size() != 1 || mark.icon.empty() || mark.assets.empty()) {
            why = "+asset <prefix>... with an icon, and no other flag";
            return std::nullopt;
        }
        return mark;
    }
    if (row->flags.contains("gather")) { // the objects to gather: their names' prefixes, or * for the rest
        mark.gather = true;
        mark.assets = syntax::wordsOf(row->payload);
        if (row->flags.size() != 1 || mark.icon.empty() || !takeRest(mark.assets)) {
            why = "+gather <prefix>...|* with an icon, and no other flag";
            return std::nullopt;
        }
        return mark;
    }
    if (row->flags.contains("treasure")) { // the treasures not taken: their objects' names' prefixes, or * for the rest
        mark.treasure = true;
        const std::string usage = "+treasure <prefix>...|* [byte@<hex>=<n>,...|u16@<hex>=<n>,...] with an icon, and no other flag";
        for (const std::string& word : syntax::wordsOf(row->payload)) {
            if (word.find('@') == std::string::npos) {
                mark.assets.push_back(word);
                continue;
            }
            const auto filter = rowFilter(word); // the lot's row
            if (!filter) {
                why = word + ": " + usage;
                return std::nullopt;
            }
            mark.filters.push_back(*filter);
        }
        if (row->flags.size() != 1 || mark.icon.empty() || !takeRest(mark.assets)) {
            why = usage;
            return std::nullopt;
        }
        return mark;
    }
    if (row->flags.contains("named") && row->flags.contains("unnamed")) {
        why = "+named or +unnamed, not both";
        return std::nullopt;
    }
    mark.named = row->flags.contains("named")     ? MarkLine::Named::Named
                 : row->flags.contains("unnamed") ? MarkLine::Named::Unnamed
                                                  : MarkLine::Named::Any;
    if (mark.icon.empty()) {
        why = "an icon";
        return std::nullopt;
    }
    for (const std::string& word : syntax::wordsOf(row->payload)) {
        const auto filter = rowFilter(word);
        if (!filter) {
            why = word + ": byte@<hex>=<n>,... or u16@<hex>=<n>,...";
            return std::nullopt;
        }
        mark.filters.push_back(*filter);
    }
    return mark;
}

constexpr std::string_view kFlagsUsage = "flags [world] <label> <function> <place> <n>[-<n>],...";
constexpr std::string_view kTalkUsage = "talk [world] <label> [+player] <function> <event> [<int>|<float>]...";

// A list of numbers and ranges ("62004-62012,82001"); none with `why` when a part is neither, or past `most` numbers.
std::optional<std::vector<std::uint32_t>> numbersOf(std::string_view text, std::size_t most, std::string& why)
{
    const auto parts = syntax::commaParts(text);
    if (!parts)
        return std::nullopt;
    std::vector<std::uint32_t> numbers;
    for (const std::string_view part : *parts) {
        const auto range = rangeOf(part);
        if (!range || numbers.size() + (range->second - range->first) >= most) {
            why = std::format("{}: a number or a range, at most {} numbers", part, most);
            return std::nullopt;
        }
        for (std::uint32_t n = range->first;; ++n) { // stops at the last: n <= last never fails at the type's most
            numbers.push_back(n);
            if (n == range->second)
                break;
        }
    }
    return numbers;
}

constexpr std::string_view kWorldMapUsage = "worldmap <label> area=<hex> world=<x>,<z>,<scale> tiles=<index>,<data> "
                                            "masks=<path>:<n> levels=<f>[:<du>:<dv>],... pieces=<Table>:<ids> flag=<hex> [only=<hex>,...] [+addon] <name with {level} {x} {y} {mask}>";

std::optional<Manifest::WorldMap> worldMapOf(const std::string& rest, std::string& why)
{
    const auto row = syntax::row(rest, syntax::Pages::Player, {"area", "world", "tiles", "masks", "levels", "pieces", "flag", "only"}, {"addon"}, why);
    if (!row)
        return std::nullopt;
    Manifest::WorldMap map{.label = row->label, .name = row->payload};
    const auto area = wholeNumber<std::uint32_t>(row->option("area"), 16);
    const auto flag = wholeNumber<std::uint32_t>(row->option("flag"), 16);
    // A comma list of numbers, each one `keep` takes; none when a part is not.
    const auto reals = [](const std::string& text, auto keep) -> std::optional<std::vector<double>> {
        std::vector<double> numbers;
        for (const std::string_view part : syntax::commaParts(text).value_or(std::vector<std::string_view>{})) {
            const auto number = wholeNumber<double>(part);
            if (!number || !keep(*number))
                return std::nullopt;
            numbers.push_back(*number);
        }
        return numbers;
    };
    const std::string worldText = row->option("world"), levelsText = row->option("levels");
    const auto world = reals(worldText, [](double) { return true; });
    // Each level "<scale>" or "<scale>:<du>:<dv>", the scale above 0; none when one is not.
    const auto levels = [&]() -> std::optional<std::vector<Manifest::WorldMap::Level>> {
        std::vector<Manifest::WorldMap::Level> found;
        for (const std::string_view part : syntax::commaParts(levelsText).value_or(std::vector<std::string_view>{})) {
            std::vector<double> numbers;
            for (const auto piece : std::views::split(part, ':')) {
                const auto number = wholeNumber<double>(std::string_view(piece.begin(), piece.end()));
                if (!number)
                    return std::nullopt;
                numbers.push_back(*number);
            }
            constexpr std::size_t kScaleOnly = 1, kWithOffset = 3;
            if ((numbers.size() != kScaleOnly && numbers.size() != kWithOffset) || numbers[0] <= 0)
                return std::nullopt;
            found.push_back({numbers[0], numbers.size() == kWithOffset ? numbers[1] : 0, numbers.size() == kWithOffset ? numbers[2] : 0});
        }
        return found;
    }();
    const auto tiles = splitAt(row->option("tiles"), ',');
    const auto masks = splitAt(row->option("masks"), ':');
    const auto masksFile = masks ? wholeNumber<std::size_t>(masks->second) : std::nullopt;
    const auto pieces = splitAt(row->option("pieces"), ':');
    constexpr std::size_t kWorldNumbers = 3, kScale = 2, kMostPieces = 32; // x, z, scale; a 32-bit mask
    constexpr std::uint32_t kMostMapByte = 0xFF;                           // the area int's first byte
    const auto ids = pieces ? numbersOf(pieces->second, kMostPieces, why) : std::nullopt;
    if (!area || *area > kMostMapByte || !flag || !world || world->size() != kWorldNumbers || (*world)[kScale] <= 0 || !levels || levels->empty() || !tiles ||
        !masksFile || !ids || map.name.find("{mask}") == std::string::npos) {
        why = std::string(kWorldMapUsage);
        return std::nullopt;
    }
    map.area = *area;
    map.flag = *flag;
    map.addOn = row->flags.contains("addon");
    map.x = (*world)[0], map.z = (*world)[1], map.scale = (*world)[kScale];
    map.levels = *levels;
    map.index = tiles->first, map.data = tiles->second;
    map.masks = masks->first, map.masksFile = *masksFile;
    map.table = pieces->first, map.pieces = *ids;
    const std::string onlyText = row->option("only");
    const auto onlyParts = onlyText.empty() ? std::optional(std::vector<std::string_view>{}) : syntax::commaParts(onlyText);
    if (!onlyParts) { // "0C,,0D", "0C,": refused rather than read as no only=
        why = std::string(kWorldMapUsage);
        return std::nullopt;
    }
    for (const std::string_view part : *onlyParts) {
        const auto byte = wholeNumber<std::uint32_t>(part, 16);
        if (!byte || *byte > kMostMapByte) {
            why = std::string(kWorldMapUsage);
            return std::nullopt;
        }
        map.only.push_back(*byte);
    }
    return map;
}

constexpr std::string_view kMapFramesUsage = "map frames <Table> from=<hex>:<hex> to=<hex>:<hex>";

std::optional<Manifest::MapFrames> mapFramesOf(const std::string& rest, std::string& why)
{
    const std::vector<std::string> words = syntax::wordsOf(rest);
    constexpr std::size_t kWords = 3; // the table, from=, to=
    // An offset pair "<key>=<hex>:<hex>"; none when the word is not one.
    const auto pair = [&](std::size_t k, std::string_view key) -> std::optional<std::pair<std::uint32_t, std::uint32_t>> {
        if (k >= words.size() || !words[k].starts_with(key))
            return std::nullopt;
        const auto parts = splitAt(words[k].substr(key.size()), ':');
        const auto first = parts ? wholeNumber<std::uint32_t>(parts->first, 16) : std::nullopt;
        const auto second = parts ? wholeNumber<std::uint32_t>(parts->second, 16) : std::nullopt;
        return first && second ? std::optional(std::pair(*first, *second)) : std::nullopt;
    };
    const auto from = pair(1, "from="), to = pair(2, "to=");
    if (words.size() != kWords || !from || !to) {
        why = std::string(kMapFramesUsage);
        return std::nullopt;
    }
    return Manifest::MapFrames{words[0], from->first, from->second, to->first, to->second};
}

constexpr std::string_view kMapMarkerUsage = "map marker <base> at=<hex>[,<hex>]... count=<n> layer=<hex> world=<x>,<z>";

std::optional<Manifest::MapMarker> mapMarkerOf(const std::vector<std::string>& words, std::string& why)
{
    constexpr std::uint32_t kMostMarkers = 256;
    auto [options, flags, rest] = optionsOf(words);
    const auto count = wholeNumber<std::uint32_t>(options["count"]), layer = wholeNumber<std::uint32_t>(options["layer"], 16);
    const auto world = splitAt(options["world"], ',');
    const auto x = world ? wholeNumber<double>(world->first) : std::nullopt, z = world ? wholeNumber<double>(world->second) : std::nullopt;
    auto list = hopsOf(options["at"]);
    constexpr std::size_t kOptions = 4; // each asked for above
    if (rest.size() != 1 || !flags.empty() || options.size() != kOptions || !list || !count || *count == 0 || *count > kMostMarkers || !layer || !x || !z) {
        why = std::string(kMapMarkerUsage);
        return std::nullopt;
    }
    list->base = rest.front();
    return Manifest::MapMarker{.list = *list, .count = *count, .layer = *layer, .x = *x, .z = *z};
}

// What the lines say together that no single one does: every base named exists, each page's lines are all there, the
// functions are code; "" when the manifest holds.
std::string crossLineError(const Manifest& manifest, const std::vector<std::pair<int, std::string>>& placeBases)
{
    for (const auto& [number, name] : placeBases)
        if (std::ranges::none_of(manifest.bases, [&](const Base& base) { return base.name == name; }))
            return syntax::at(number, "no base line names " + name);
    if ((manifest.inventory || manifest.inventoryCount) && !(manifest.inventory && manifest.inventoryCount && manifest.catalog()))
        return "inventory and inventorycount go together, with the Add items page's lines (its names)";
    if ((manifest.storage || manifest.storageCount) && !(manifest.storage && manifest.storageCount && manifest.inventory))
        return "storage and storagecount go together, with the inventory lines (their entries' layout)";
    if (!manifest.items.empty() && !manifest.catalog())
        return "items lines need messages, params and give lines";
    if (const std::string wrong = patchesError(manifest.patches, manifest.bases); !wrong.empty())
        return wrong;
    for (const auto& [use, name] : {std::pair{"give", manifest.giveFunction}, std::pair{"tick", manifest.tick}}) {
        const auto function = std::ranges::find(manifest.bases, name, &Base::name);
        if (!name.empty() && function != manifest.bases.end() && !function->code)
            return std::format("{}: base {} is no function (+code)", use, name);
    }
    if (manifest.fov && !manifest.params)
        return "fov needs a params line: the table it changes";
    if (!manifest.raises.empty() && !manifest.params)
        return "raise lines need a params line: the tables they change";
    if (std::string differ = multipliersDiffer(manifest.multipliers); !differ.empty())
        return differ;
    if (std::ranges::any_of(manifest.multipliers, [](const Multiplier& line) { return !line.table.empty(); }) && !manifest.params)
        return "a multiplier of a table's field needs a params line";
    if (std::string overlap = raiseOverlap(manifest.raises); !overlap.empty())
        return overlap;
    if ((!manifest.flagButtons.empty() || !manifest.talkButtons.empty()) && manifest.tick.empty())
        return "flags and talk lines need a tick line (the game's function called on its thread, never beside it)";
    for (const Manifest::FlagButton& button : manifest.flagButtons)
        if (notCode(manifest, button.function))
            return std::format("flags {}: base {} is no function (+code)", button.label, button.function);
    if (!manifest.talkHandle && std::ranges::any_of(manifest.talkButtons, &Manifest::TalkButton::player))
        return "talk lines with +player need a talkhandle line (where the player's handle is)";
    for (const Manifest::TalkButton& button : manifest.talkButtons)
        if (notCode(manifest, button.function))
            return std::format("talk {}: base {} is no function (+code)", button.label, button.function);
    if (std::string overlay = overlayError(manifest); !overlay.empty())
        return overlay;
    if (std::string loot = lootError(manifest); !loot.empty())
        return loot;
    if (std::string summon = summonError(manifest); !summon.empty())
        return summon;
    if (std::string eyes = eyesError(manifest); !eyes.empty())
        return eyes;
    if (!manifest.worldMaps.empty() && (manifest.archives.empty() || !manifest.params || !manifest.eventFlags || !manifest.tile))
        return "worldmap needs the archives, params and eventflags lines, and an area line with tile=";
    for (const Manifest::WorldMap& map : manifest.worldMaps)
        if (map.addOn && manifest.addOnArchive.empty())
            return std::format("worldmap {}: +addon needs the archives line's addon=", map.label);
    if (!manifest.worldMaps.empty() && manifest.worldMaps.front().addOn) // left out for who lacks it: the page is named by the first
        return "worldmap: the first one is the game's own, without +addon";
    if (manifest.mapFrames && manifest.worldMaps.empty())
        return "map frames goes with worldmap lines";
    if (manifest.mapMarker && (manifest.worldMaps.empty() || !manifest.position || !manifest.characters))
        return "map marker goes with worldmap lines, a position line and the Overlay page's";
    if (manifest.pictures && (manifest.archives.empty() || !manifest.catalog()))
        return "pictures needs an archives line and the Add items page's lines";
    if (manifest.freeCamera && (manifest.freeCamera->view.base.empty() || manifest.freeCamera->move.base.empty() || !manifest.camera))
        return "freecamerahold and freecameramove need a freecamera line, and all of them a camera line (the view they turn as)";
    if (manifest.located && !manifest.position)
        return "located needs a position line: the coordinates it moves";
    if (manifest.title && !manifest.position)
        return "title needs a position line: no character there at the title screen";
    if (manifest.position.has_value() != manifest.area.has_value())
        return "position and area go together: the coordinates and the map they belong to";
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "memory")
        return "game, exe and engine memory expected";
    return {};
}

// The kinds with aspects: "<kind> <aspect> ..." is read as the inner kind's line, by that kind's code; a manifest may not
// write an inner kind itself. Without an aspect word, the line is the `plain` kind's ("" when an aspect is needed).
struct Aspects {
    std::string_view kind, plain;
    std::array<std::pair<std::string_view, std::string_view>, 3> aspects; // aspect, its inner kind; unused ones empty
};
constexpr Aspects kAspects[] = {
    {"freecamera", "freecamera", {{{"move", "freecameramove"}, {"actions", "freecameraactions"}, {"hold", "freecamerahold"}}}},
    {"summoner", "summon", {{{"keep", "summonkeep"}, {"remove", "unsummon"}, {}}}},
    {"foes", "foes", {{{"summon", "foesummon"}, {"pictures", "foepictures"}, {}}}},
    {"map", "", {{{"frames", "mapframes"}, {"marker", "mapmarker"}, {}}}},
};

// A line's kind and rest as the code below reads them: an aspect's line turned into its inner kind's; false, with why,
// for an inner kind written itself or a kind missing its aspect.
bool innerKind(std::string& key, std::string& rest, std::string& why)
{
    for (const Aspects& entry : kAspects) {
        std::string list; // its aspects, as the error says them
        for (const auto& [aspect, inner] : entry.aspects)
            if (!aspect.empty())
                list += (list.empty() ? "" : "|") + std::string(aspect);
        const bool innerWritten = std::ranges::any_of(entry.aspects, [&](const auto& pair) { return !pair.second.empty() && key == pair.second; }) ||
                                  (key == entry.plain && key != entry.kind);
        if (innerWritten) {
            why = std::format("unknown line kind \"{}\" (now \"{} {} ...\")", key, entry.kind, entry.plain.empty() ? list : "[" + list + "]");
            return false;
        }
        if (key != entry.kind)
            continue;
        std::string aspect, after;
        syntax::firstWord(rest, aspect, after);
        const auto found = std::ranges::find(entry.aspects, aspect, &std::pair<std::string_view, std::string_view>::first);
        if (found != entry.aspects.end() && !aspect.empty()) {
            key = std::string(found->second), rest = after;
        } else if (entry.plain.empty()) {
            why = std::format("{} {} ...", entry.kind, list);
            return false;
        } else {
            key = std::string(entry.plain);
        }
        return true;
    }
    return true;
}

// A talk line's words: a function, the event, then its numbers (a real one has a point); none: `why`, when it is a number's.
std::optional<Manifest::TalkButton> talkOf(const syntax::Row& row, const std::vector<std::string>& words, std::string& why)
{
    constexpr std::size_t kLeastWords = 2; // a function, the event
    const auto event = words.size() >= kLeastWords && words.size() <= kLeastWords + kMostTalkNumbers ? wholeNumber<std::int32_t>(words[1]) : std::nullopt;
    if (!event)
        return std::nullopt;
    Manifest::TalkButton button{row.page == syntax::Page::World, row.label, words.front(), *event, {}, row.flags.contains("player")};
    for (std::size_t k = kLeastWords; k < words.size(); ++k) {
        const bool real = words[k].contains('.');
        const auto number = real ? wholeNumber<float>(words[k]).transform([](float f) { return std::bit_cast<std::uint32_t>(f); })
                                 : wholeNumber<std::int32_t>(words[k]).transform([](std::int32_t i) { return std::bit_cast<std::uint32_t>(i); });
        if (!number) {
            why = words[k] + " is no number";
            return std::nullopt;
        }
        button.args.push_back({real, *number});
    }
    return button;
}

// A summoner keep line's words: a function, its fields, "if", the conditions; none when one does not read.
std::optional<SummonKeep> summonKeepOf(const std::vector<std::string>& words, std::string& why)
{
    const auto ifAt = std::ranges::find(words, "if");
    SummonKeep keep;
    if (words.size() < 2 || ifAt == words.end() || !summonFieldsOf(std::vector<std::string>(words.begin(), ifAt), 1, keep.fields, why) ||
        !summonFieldsOf(std::vector<std::string>(ifAt + 1, words.end()), 0, keep.conditions, why))
        return std::nullopt;
    keep.function = words.front();
    return keep;
}

// "tile=<size> [open=<hex>,...]" taken off the front of an area line's words, when there; false: `said`.
bool takeTile(std::vector<std::string>& words, Manifest& manifest, std::string& said)
{
    constexpr std::string_view kTile = "tile=";
    if (words.empty() || !words.front().starts_with(kTile))
        return true;
    const auto size = wholeNumber<std::uint32_t>(std::string_view(words.front()).substr(kTile.size()));
    if (!size || *size == 0) {
        said = std::format("area [tile=<size> [open=<hex>,...]] {}: a tile's size is a whole number above 0", kPlaceUsage);
        return false;
    }
    manifest.tile = *size;
    words.erase(words.begin());
    if (const auto open = takeOption(words, "open"))
        for (const std::string_view part : syntax::commaParts(*open).value_or(std::vector<std::string_view>{""})) {
            const auto map = wholeNumber<std::uint32_t>(part, 16);
            if (!map) {
                said = "area tile=<size> open=<hex>,...: maps' numbers, in hexadecimal";
                return false;
            }
            manifest.openMaps.push_back(*map);
        }
    return true;
}

// The "up:<bit> down:<bit> fast:<bit>" that end a freecamera actions line, any of them, taken off; false: `said`.
bool takeActionBits(std::vector<std::string>& words, FreeCamera& camera, std::string& said)
{
    constexpr int kBitsInRequests = 64;
    const std::pair<std::string_view, int*> named[] = {{"up:", &camera.up}, {"down:", &camera.down}, {"fast:", &camera.fast}};
    while (!words.empty()) {
        const std::string& word = words.back();
        const auto found = std::ranges::find_if(named, [&](const auto& pair) { return word.starts_with(pair.first); });
        if (found == std::ranges::end(named))
            break;
        const auto bit = wholeNumber<int>(std::string_view(word).substr(found->first.size()));
        if (!bit || *bit < 0 || *bit >= kBitsInRequests) {
            said = std::format("freecameraactions: {}: a bit is 0 to 63", word);
            return false;
        }
        *found->second = *bit;
        words.pop_back();
    }
    return true;
}

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    Manifest manifest;
    const auto read = syntax::linesAfterHeader(text, manifest, error);
    if (!read)
        return std::nullopt;
    std::vector<std::pair<int, std::string>> placeBases; // each place's line and base, checked once every base is in
    for (const syntax::Line& line : *read) {
        std::string key = line.kind;
        std::string rest = line.rest;
        std::string why;
        const auto bad = [&](std::string usage) {
            error = syntax::at(line.number, why.empty() ? usage : usage + ": " + why);
            return std::nullopt;
        };
        // A kind's aspect ("summoner keep ...") read as its inner kind's line ("summonkeep ..."), by the code below.
        if (std::string said; !innerKind(key, rest, said))
            return bad(said); // said whole: bad() would add `why` after it
        // A row whose payload holds a place: the row, and its payload's words; none when the row does not read.
        const auto placeRow = [&](std::initializer_list<std::string_view> options, syntax::Pages pages = syntax::Pages::Player,
                                  std::initializer_list<std::string_view> flags = {}) -> std::optional<std::pair<syntax::Row, std::vector<std::string>>> {
            auto row = syntax::row(rest, pages, options, flags, why);
            if (!row)
                return std::nullopt;
            std::vector<std::string> words = syntax::wordsOf(row->payload);
            return std::pair{std::move(*row), std::move(words)};
        };
        // The place those words give, its base kept to be checked once every base line is in.
        const auto placed = [&](const std::vector<std::string>& words) {
            auto place = placeOf(words);
            if (place)
                placeBases.emplace_back(line.number, place->base);
            return place;
        };
        // A summon or unsummon line's words: a place, then fields; false when either does not read.
        const auto placeThenFields = [&](const std::vector<std::string>& words, Place& place, std::vector<SummonField>& fields) {
            const auto fieldsAt = static_cast<std::ptrdiff_t>(firstField(words));
            const auto read = placed(std::vector<std::string>(words.begin(), words.begin() + fieldsAt));
            if (read)
                place = *read;
            return read && summonFieldsOf(words, static_cast<std::size_t>(fieldsAt), fields, why);
        };
        if (key == "base") {
            auto base = baseOf(rest, manifest.bases, why);
            if (!base)
                return bad(std::string(kBaseUsage));
            manifest.bases.push_back(std::move(*base));
        } else if (std::string_view menuRow = rest; key == "hold" && syntax::takeMenuPage(menuRow)) {
            auto eyes = manifest.eyes ? std::nullopt : eyesOf(menuRow, why);
            if (!eyes)
                return bad(std::string(kEyesUsage));
            placeBases.emplace_back(line.number, eyes->character.base);
            for (const std::string& name : functionsOf(*eyes))
                placeBases.emplace_back(line.number, name);
            manifest.eyes = std::move(eyes);
        } else if (const auto special = key == "hold" ? syntax::row(rest, syntax::Pages::PlayerOrWorld, why) : std::nullopt;
                   special && special->options.contains("near")) {
            auto loot = lootOf(*special, why);
            if (!loot)
                return bad(std::string(kLootUsage));
            placeBases.emplace_back(line.number, loot->function);
            if (loot->combat)
                placeBases.emplace_back(line.number, loot->combat->base);
            placeBases.emplace_back(line.number, loot->manager ? loot->manager->base : loot->button);
            manifest.loots.push_back(std::move(*loot));
        } else if (special && (special->options.contains("regen") || special->options.contains("max") || special->options.contains("count"))) {
            // A hold with regen= (an int raised toward its most), or with max= and count= (ints held at their most).
            if (special->options.contains("regen")) {
                auto regen = regenOf(*special, why);
                if (!regen)
                    return bad(std::format("hold <label> regen=<percents: 0.5,1,2...> max=<hex> {}", kPlaceUsage));
                placeBases.emplace_back(line.number, regen->place.base);
                manifest.regens.push_back(std::move(*regen));
            } else {
                auto held = holdMaxOf(*special, why);
                if (!held)
                    return bad(std::format("hold <label> max=<hex> count=<n> {}", kPlaceUsage));
                placeBases.emplace_back(line.number, held->place.base);
                manifest.holdMaxes.push_back(std::move(*held));
            }
        } else if (key == "hold") {
            std::string usage;
            auto held = holdOf(rest, usage, why);
            if (!held)
                return bad(usage);
            if (held->autoLoot())
                return bad("hold: loot= and type= are the chrome kit's"); // its game has such settings
            placeBases.emplace_back(line.number, held->place.base);
            manifest.holds.push_back(std::move(*held));
        } else if (key == "patch") {
            auto patch = patchOf(rest, why);
            if (!patch)
                return bad(std::string(kPatchUsage));
            placeBases.emplace_back(line.number, patch->place.base);
            manifest.patches.push_back(std::move(*patch));
        } else if (key == "show") {
            std::string usage;
            auto show = showOf(rest, usage, why);
            if (!show)
                return bad(usage);
            placeBases.emplace_back(line.number, show->place.base);
            manifest.shows.push_back(std::move(*show));
        } else if (key == "choice") {
            std::string usage;
            auto multiplier = multiplierOf(rest, usage, why);
            if (!multiplier)
                return bad(usage);
            if (multiplier->rows)
                return bad("choice: rows= is the chrome kit's"); // its lists are that engine's
            if (multiplier->table.empty())
                placeBases.emplace_back(line.number, multiplier->place.base);
            manifest.multipliers.push_back(std::move(*multiplier));
        } else if (key == "amount") {
            const std::string usage = std::format("amount <label> default=<n> {} [with {}]", kPlaceUsage, kPlaceUsage);
            const auto row = placeRow({"default"});
            const bool counted = row && wholeNumber<std::int32_t>(row->first.option("default"));
            const auto withAt = counted ? std::ranges::find(row->second, "with") : std::vector<std::string>::const_iterator{};
            const auto place = counted ? placed(std::vector<std::string>(row->second.cbegin(), withAt)) : std::nullopt;
            const bool hasWith = counted && withAt != row->second.cend();
            const auto with = hasWith ? placed(std::vector<std::string>(withAt + 1, row->second.cend())) : std::nullopt;
            if (!place || (hasWith && !with))
                return bad(usage);
            manifest.amounts.push_back({row->first.label, row->first.option("default"), *place, with});
        } else if (std::optional<Place>* const own = key == "position" ? &manifest.position
                                                     : key == "area"   ? &manifest.area
                                                     : key == "located" ? &manifest.located
                                                     : key == "title"   ? &manifest.title
                                                                        : nullptr) {
            std::vector<std::string> words = syntax::wordsOf(rest);
            if (std::string said; key == "area" && !takeTile(words, manifest, said))
                return bad(said);
            const auto optionPlace = [&](const std::string& text) {
                auto place = placeOption(text);
                if (place)
                    placeBases.emplace_back(line.number, place->base);
                return place;
            };
            const auto mount = key == "position" ? takeOption(words, "mount") : std::nullopt;
            const auto noSave = key == "position" ? takeOption(words, "nosave") : std::nullopt; // "<base>,<hop>...:<bit>"
            if (mount)
                manifest.mount = optionPlace(*mount);
            if (const auto parts = noSave ? splitAt(*noSave, ':') : std::nullopt)
                if (const auto mask = bitMask(parts->second)) {
                    manifest.noSave = optionPlace(parts->first);
                    manifest.noSaveBit = *mask;
                }
            if ((mount && !manifest.mount) || (noSave && !manifest.noSave))
                return bad(std::format("position {} [mount=<base>,<hex>,...] [nosave=<base>,<hex>,...:<bit>]", kPlaceUsage));
            const auto place = placed(words);
            if (!place)
                return bad(std::format("{} {}", key, kPlaceUsage));
            *own = *place;
        } else if (key == "messages" || key == "params") {
            const auto place = placed(syntax::wordsOf(rest));
            if (!place)
                return bad(std::format("{} {}", key, kPlaceUsage));
            (key == "messages" ? manifest.messages : manifest.params) = *place;
        } else if (key == "give") {
            const std::string usage = std::format("give <function> {} [addon=<n> [icons=<n>[-<n>],...] [ids=<hex>[-<hex>],...]]", kPlaceUsage);
            std::vector<std::string> words = syntax::wordsOf(rest);
            if (!takeAddOn(words, manifest.addOn) || words.size() < 2)
                return bad(usage);
            manifest.giveFunction = words.front();
            words.erase(words.begin());
            const auto place = placed(words);
            if (!place)
                return bad(usage);
            manifest.giveManager = *place;
            placeBases.emplace_back(line.number, manifest.giveFunction);
        } else if (key == "camera") {
            auto camera = cameraOf(syntax::wordsOf(rest), why);
            if (!camera)
                return bad(std::string(kCameraUsage));
            placeBases.emplace_back(line.number, camera->place.base);
            manifest.camera = std::move(*camera);
        } else if (key == "freecameraactions") {
            // <place> up:<bit> down:<bit> fast:<bit>, each bit 0 to 63, any of them.
            std::vector<std::string> words = syntax::wordsOf(rest);
            FreeCamera& camera = manifest.freeCamera ? *manifest.freeCamera : manifest.freeCamera.emplace();
            if (std::string said; !takeActionBits(words, camera, said))
                return bad(said);
            const auto place = placed(words);
            if (!place)
                return bad(std::format("freecamera actions {} [up:<bit>] [down:<bit>] [fast:<bit>]", kPlaceUsage));
            camera.actions = *place;
        } else if (key == "freecamera" || key == "freecameramove" || key == "freecamerahold") {
            std::vector<std::string> words = syntax::wordsOf(rest);
            const bool hold = key == "freecamerahold";
            const auto value = hold ? takeLast(words, heldValue) : std::nullopt;
            const auto place = !hold || value ? placed(words) : std::nullopt;
            if (!place)
                return bad(std::format("{} {}{}", key == "freecamera" ? "freecamera" : "freecamera " + key.substr(std::string_view("freecamera").size()),
                                       kPlaceUsage, hold ? " <byte:<n>|int:<n>|float:<x>>" : ""));
            FreeCamera& camera = manifest.freeCamera ? *manifest.freeCamera : manifest.freeCamera.emplace();
            if (hold)
                camera.holds.push_back({*place, value->first, value->second});
            else
                (key == "freecamera" ? camera.view : camera.move) = *place;
        } else if (key == "characters") {
            auto characters = charactersOf(syntax::wordsOf(rest), why);
            if (!characters)
                return bad(std::string(kCharactersUsage));
            placeBases.emplace_back(line.number, characters->list.place.base);
            manifest.characters = std::move(*characters);
        } else if (key == "assets") {
            auto assets = assetsOf(syntax::wordsOf(rest));
            if (!assets)
                return bad(std::format("assets {} list=<hex> part=<hex> position=<hex> [gather=<Table>@<hex> gathered=<hex>:<bit>]", kPlaceUsage));
            placeBases.emplace_back(line.number, assets->tree.base);
            manifest.assets = std::move(*assets);
        } else if (key == "eventflags") {
            auto flags = eventFlagsOf(syntax::wordsOf(rest));
            if (!flags)
                return bad(std::format("eventflags {} divisor=<hex> size=<hex> blocks=<hex> tree=<hex>", kPlaceUsage));
            placeBases.emplace_back(line.number, flags->place.base);
            manifest.eventFlags = std::move(*flags);
        } else if (key == "treasures") {
            auto treasures = treasuresOf(syntax::wordsOf(rest));
            if (!treasures)
                return bad("treasures magic=<text> lists=<hex> events=<n> parts=<n> kind=<hex>:<n> data=<hex> part=<hex> lot=<hex> [position=<hex>] "
                           "<Table>@<hex>");
            manifest.treasures = std::move(*treasures);
        } else if (key == "foes") {
            auto foes = foesOf(syntax::wordsOf(rest));
            if (!foes)
                return bad(std::string(kFoesUsage));
            manifest.foes = std::move(*foes);
        } else if (key == "foesummon") {
            auto foeSummon = foeSummonOf(syntax::wordsOf(rest));
            if (!foeSummon)
                return bad(std::string(kFoeSummonUsage));
            manifest.foeSummon = std::move(*foeSummon);
        } else if (key == "foepictures") {
            const std::vector<std::string> words = syntax::wordsOf(rest);
            for (const std::string& word : words) {
                const std::size_t equal = word.find('=');
                const auto model = equal != std::string::npos ? wholeNumber<std::uint32_t>(word.substr(0, equal)) : std::nullopt;
                const auto row = equal != std::string::npos ? wholeNumber<std::uint32_t>(word.substr(equal + 1)) : std::nullopt;
                if (!model || !row)
                    return bad("foes pictures <model>=<row>...");
                manifest.foePictures.emplace_back(*model, *row);
            }
            if (words.empty())
                return bad("foes pictures <model>=<row>...");
        } else if (key == "treasurefiles") {
            auto files = treasureFilesOf(syntax::wordsOf(rest));
            if (!files)
                return bad("treasurefiles <path with {a} {b} {c} {d}> <a's numbers> <b's> <c's> <d's>, each n or n-m, comma-separated (0 to 99)");
            manifest.treasureFiles.push_back(std::move(*files));
        } else if (key == "mark") {
            auto mark = markOf(rest, why);
            if (!mark)
                return bad(std::string(kMarkUsage));
            manifest.marks.push_back(std::move(*mark));
        } else if (key == "fov") {
            const std::vector<std::string> words = syntax::wordsOf(rest);
            const auto at = words.size() == 2 ? wholeNumber<std::uint32_t>(words[1], 16) : std::nullopt;
            if (!at)
                return bad("fov <Table> <hex>");
            manifest.fov = Manifest::FieldOfView{words[0], *at};
        } else if (key == "flags") {
            constexpr std::size_t kMostFlags = 1000; // a longer list is a typo in a range
            const auto row = placeRow({}, syntax::Pages::PlayerOrWorld);
            constexpr std::size_t kLeastWords = 3; // a function, a place, the numbers
            if (!row || row->second.size() < kLeastWords)
                return bad(std::string(kFlagsUsage));
            const std::vector<std::string>& words = row->second;
            const auto numbers = numbersOf(words.back(), kMostFlags, why);
            const auto place = numbers ? placed(std::vector<std::string>(words.begin() + 1, words.end() - 1)) : std::nullopt;
            if (!place)
                return bad(std::string(kFlagsUsage));
            manifest.flagButtons.push_back({row->first.page == syntax::Page::World, row->first.label, words.front(), *place, *numbers});
            placeBases.emplace_back(line.number, words.front());
        } else if (key == "talk") {
            const auto row = placeRow({}, syntax::Pages::PlayerOrWorld, {"player"});
            auto button = row ? talkOf(row->first, row->second, why) : std::nullopt;
            if (!button)
                return bad(std::string(kTalkUsage));
            placeBases.emplace_back(line.number, button->function);
            manifest.talkButtons.push_back(std::move(*button));
        } else if (key == "talkhandle") {
            const auto place = placed(syntax::wordsOf(rest));
            if (!place)
                return bad(std::format("talkhandle {}", kPlaceUsage));
            manifest.talkHandle = *place;
            placeBases.emplace_back(line.number, place->base);
        } else if (key == "overlayhide") {
            std::vector<std::string> words = syntax::wordsOf(rest);
            const auto bit = takeLast(words, bitOf);
            const auto place = bit ? placed(words) : std::nullopt;
            if (!place)
                return bad(std::format("overlayhide {} bit:<0 to 7>", kPlaceUsage));
            manifest.overlayHides.push_back({*place, *bit});
        } else if (key == "kill") {
            std::string after;
            if (!syntax::firstWord(rest, manifest.kill, after) || !after.empty())
                return bad("kill <mark label>");
        } else if (key == "summon") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {}, {}, why);
            if (!row)
                return bad(std::string(kSummonUsage));
            Summon summon{row->label, {}, {}};
            if (!placeThenFields(syntax::wordsOf(row->payload), summon.place, summon.fields))
                return bad(std::string(kSummonUsage));
            manifest.summons.push_back(std::move(summon));
        } else if (key == "summonkeep") {
            auto keep = summonKeepOf(syntax::wordsOf(rest), why);
            if (!keep)
                return bad(std::string(kSummonKeepUsage));
            placeBases.emplace_back(line.number, keep->function);
            manifest.summonKeep = std::move(*keep);
        } else if (key == "write") {
            const std::string usage = std::format("write [world] <label> [pick=time|weather|season] {} <hex>=<byte|int|float>:<number>...", kPlaceUsage);
            const auto row = placeRow({"pick"}, syntax::Pages::PlayerOrWorld);
            Write write;
            if (!row || !placeThenFields(row->second, write.place, write.fields) || write.fields.empty())
                return bad(usage);
            if (std::ranges::any_of(write.fields, [](const SummonField& field) { return field.source != SummonField::Source::Number; }))
                return bad(usage + ": numbers only");
            write.world = row->first.page == syntax::Page::World;
            write.label = row->first.label;
            write.pick = row->first.option("pick");
            if (!write.pick.empty() && !syntax::knownPick(write.pick))
                return bad(syntax::kPickUsage);
            manifest.writes.push_back(std::move(write));
        } else if (key == "unsummon") {
            Unsummon unsummon;
            if (!placeThenFields(syntax::wordsOf(rest), unsummon.place, unsummon.fields))
                return bad(std::string(kUnsummonUsage));
            manifest.unsummon = std::move(unsummon);
        } else if (key == "raise") {
            auto raise = raiseOf(rest, why);
            if (!raise)
                return bad(std::string(kRaiseUsage));
            manifest.raises.push_back(std::move(*raise));
        } else if (key == "items") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {"names", "captions", "kind", "icon", "mapicon", "weight", "value"}, {"nolevels"}, why);
            if (!row)
                return bad(std::string(kItemsUsage));
            auto group = itemGroupOf(*row, why);
            if (!group)
                return bad(std::string(kItemsUsage));
            manifest.items.push_back(std::move(*group));
        } else if (key == "inventory") {
            auto inventory = inventoryOf(rest, why);
            const auto place = inventory ? placed(syntax::wordsOf(inventory->second)) : std::nullopt;
            if (!place)
                return bad(std::string(kInventoryUsage));
            inventory->first.entries = *place;
            manifest.inventory = inventory->first;
        } else if (key == "archives") {
            auto words = syntax::wordsOf(rest);
            const auto addOn = takeOption(words, "addon");
            if (words.empty() || (addOn && addOn->empty()))
                return bad("archives <name>... [addon=<name>]");
            manifest.addOnArchive = addOn.value_or("");
            manifest.archives = std::move(words);
        } else if (key == "worldmap") {
            auto map = worldMapOf(rest, why);
            if (!map)
                return bad(why);
            manifest.worldMaps.push_back(std::move(*map));
        } else if (key == "mapframes") {
            auto frames = mapFramesOf(rest, why);
            if (!frames)
                return bad(why);
            manifest.mapFrames = std::move(*frames);
        } else if (key == "mapmarker") {
            auto marker = mapMarkerOf(syntax::wordsOf(rest), why);
            if (!marker)
                return bad(why);
            placeBases.emplace_back(line.number, marker->list.base);
            manifest.mapMarker = std::move(*marker);
        } else if (key == "pictures") {
            const std::vector<std::string> words = syntax::wordsOf(rest);
            if (words.size() != 3 || words[2].find(kIconField) == std::string::npos)
                return bad("pictures <index> <data> <name with {icon}>");
            manifest.pictures = Manifest::Pictures{words[0], words[1], words[2]};
        } else if (key == "tick") {
            const std::vector<std::string> words = syntax::wordsOf(rest);
            if (words.size() != 1)
                return bad("tick <function>");
            manifest.tick = words.front();
            placeBases.emplace_back(line.number, manifest.tick);
        } else if (key == "inventorycount" || key == "storage" || key == "storagecount") {
            const auto place = placed(syntax::wordsOf(rest));
            if (!place)
                return bad(std::format("{} {}", key, kPlaceUsage));
            (key == "inventorycount" ? manifest.inventoryCount : key == "storage" ? manifest.storage : manifest.storageCount) = *place;
        } else {
            return bad("unknown line " + key);
        }
    }
    if (error = crossLineError(manifest, placeBases); !error.empty())
        return std::nullopt;
    return manifest;
}

} // namespace xm::memory
