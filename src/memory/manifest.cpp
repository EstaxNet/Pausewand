#include "memory/manifest.hpp"

#include "core/manifest.hpp" // versionNumbers, newerMenuNeeded
#include "core/pattern.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <utility>

namespace xm::memory {
namespace {

// The header lines, each one value kept as written.
constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"game", &Manifest::game},
    {"exe", &Manifest::exe},
    {"engine", &Manifest::engine},
    {"version", &Manifest::supportVersion},
    {"theme", &Manifest::theme},
    {"translations", &Manifest::translations},
    {"build", &Manifest::build},
};

constexpr int kMostInstruction = 15; // an x86 instruction's most bytes: disp and next point inside one

// The whole text as a number of that type, in that base ("C", "-3", "0.5"); nothing for anything else.
template <typename Number>
std::optional<Number> wholeNumber(std::string_view text, int base = 10)
{
    Number number{};
    const char* end = text.data() + text.size();
    std::from_chars_result read;
    if constexpr (std::is_floating_point_v<Number>)
        read = std::from_chars(text.data(), end, number);
    else
        read = std::from_chars(text.data(), end, number, base);
    if (text.empty() || read.ec != std::errc{} || read.ptr != end)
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

// A hold line's value, "byte:1", "int:-5", "float:2.5": its kind and its bits; nothing for anything else (a byte
// beyond 0..255 too).
std::optional<std::pair<Kind, std::uint32_t>> heldValue(std::string_view text)
{
    const std::size_t colon = text.find(':');
    const auto kind = colon == std::string_view::npos ? std::nullopt : kindOf(text.substr(0, colon));
    if (!kind)
        return std::nullopt;
    const std::string_view number = text.substr(colon + 1);
    if (*kind == Kind::Float) {
        const auto value = wholeNumber<float>(number);
        return value ? std::optional(std::pair{*kind, std::bit_cast<std::uint32_t>(*value)}) : std::nullopt;
    }
    const auto value = wholeNumber<std::int32_t>(number);
    if (!value || (*kind == Kind::Byte && (*value < 0 || *value > std::numeric_limits<std::uint8_t>::max())))
        return std::nullopt;
    return std::pair{*kind, static_cast<std::uint32_t>(*value)};
}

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

std::vector<std::string> wordsOf(std::string_view text)
{
    std::istringstream in{std::string(text)};
    std::vector<std::string> words;
    for (std::string word; in >> word;)
        words.push_back(word);
    return words;
}

constexpr std::string_view kPlaceUsage = "<base>[+<hex>] [<hex>]...";

} // namespace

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

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    const auto read = syntax::lines(text, error);
    if (!read)
        return std::nullopt;
    Manifest manifest;
    std::vector<std::pair<int, std::string>> placeBases; // each place's line and base, checked once every base is in
    for (const syntax::Line& line : *read) {
        const std::string& key = line.kind;
        const std::string& rest = line.rest;
        std::string why;
        const auto bad = [&](std::string usage) {
            error = syntax::at(line.number, why.empty() ? usage : usage + ": " + why);
            return std::nullopt;
        };
        // A row whose payload holds a place: the row, and its payload's words; none when the row does not read.
        const auto placeRow = [&](std::initializer_list<std::string_view> options)
            -> std::optional<std::pair<syntax::Row, std::vector<std::string>>> {
            auto row = syntax::row(rest, syntax::Pages::Player, why);
            if (!row || !syntax::onlyKnown(*row, options, {}, why))
                return std::nullopt;
            std::vector<std::string> words = wordsOf(row->payload);
            return std::pair{std::move(*row), std::move(words)};
        };
        // The place those words give, its base kept to be checked once every base line is in.
        const auto placed = [&](const std::vector<std::string>& words) {
            auto place = placeOf(words);
            if (place)
                placeBases.emplace_back(line.number, place->base);
            return place;
        };
        std::string* single = nullptr;
        for (const auto& [name, field] : kSingleKeys)
            if (key == name)
                single = &(manifest.*field);
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            *single = rest;
        } else if (key == "base") {
            constexpr const char* usage = "base <name> [disp=<n>] [next=<n>] <signature>";
            const auto row = syntax::row(rest, syntax::Pages::Player, why);
            if (!row || !syntax::onlyKnown(*row, {"disp", "next"}, {}, why))
                return bad(usage);
            Base base{row->label, row->payload};
            for (auto [name, field] : {std::pair{"disp", &Base::displacement}, std::pair{"next", &Base::next}})
                if (const std::string option = row->option(name); !option.empty()) {
                    const auto number = wholeNumber<int>(option);
                    if (!number || *number < 0 || *number > kMostInstruction)
                        return bad(std::string(usage) + ": " + name + " is a number of bytes, 0 to 15");
                    base.*field = *number;
                }
            const std::vector<int> pattern = parsePattern(base.signature);
            if (pattern.empty())
                return bad(std::string(usage) + ": the signature is hexadecimal bytes and ??");
            constexpr int kDisplacementBytes = 4;
            if (base.displacement + kDisplacementBytes > static_cast<int>(pattern.size()))
                return bad(std::string(usage) + ": the displacement lies beyond the signature");
            if (std::ranges::any_of(manifest.bases, [&](const Base& other) { return other.name == base.name; }))
                return bad(std::string(usage) + ": " + base.name + " given twice");
            manifest.bases.push_back(std::move(base));
        } else if (key == "hold") {
            const std::string usage = std::format("hold <label> {} <byte:<n>|int:<n>|float:<x>>", kPlaceUsage);
            auto row = placeRow({});
            const auto value = !row || row->second.size() < 2 ? std::nullopt : heldValue(row->second.back());
            if (value)
                row->second.pop_back();
            const auto place = value ? placed(row->second) : std::nullopt;
            if (!place)
                return bad(usage);
            manifest.holds.push_back({row->first.label, *place, value->first, value->second});
        } else if (key == "show") {
            const std::string usage = std::format("show <label> <byte|int|float> {}", kPlaceUsage);
            auto row = placeRow({});
            const auto kind = !row || row->second.empty() ? std::nullopt : kindOf(row->second.front());
            if (kind)
                row->second.erase(row->second.begin());
            const auto place = kind ? placed(row->second) : std::nullopt;
            if (!place)
                return bad(usage);
            manifest.shows.push_back({row->first.label, *kind, *place});
        } else if (key == "amount") {
            const std::string usage = std::format("amount <label> default=<n> {}", kPlaceUsage);
            const auto row = placeRow({"default"});
            const bool counted = row && wholeNumber<std::int32_t>(row->first.option("default"));
            const auto place = counted ? placed(row->second) : std::nullopt;
            if (!place)
                return bad(usage);
            manifest.amounts.push_back({row->first.label, row->first.option("default"), *place});
        } else if (key == "describe") {
            std::string row, explanation;
            if (!syntax::describeLine(rest, row, explanation))
                return bad("describe <row text> <its line>");
            manifest.descriptions[row] = explanation;
        } else if (key == "section") {
            auto section = syntax::section(rest, why);
            if (!section)
                return bad(std::string(syntax::kSectionUsage));
            manifest.sections.push_back(std::move(*section));
        } else if (key == "requires") {
            manifest.requiredMenu = rest;
            if (!versionNumbers(rest))
                return bad("requires <menu version>");
            if (error = newerMenuNeeded(rest); !error.empty())
                return std::nullopt;
        } else {
            return bad("unknown line " + key);
        }
    }
    for (const auto& [number, name] : placeBases)
        if (std::ranges::none_of(manifest.bases, [&](const Base& base) { return base.name == name; })) {
            error = syntax::at(number, "no base line names " + name);
            return std::nullopt;
        }
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "memory") {
        error = "game, exe and engine memory expected";
        return std::nullopt;
    }
    return manifest;
}

} // namespace xm::memory
