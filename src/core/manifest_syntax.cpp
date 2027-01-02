// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The grammar every engine's manifest shares (manifest_syntax.hpp).

#include "core/manifest_syntax.hpp"

#include "core/read_number.hpp"

#include "core/i18n.hpp"
#include "core/menu.hpp" // kTitleSeparator

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <iterator>
#include <ranges>
#include <sstream>
#include <utility>

namespace xm {

std::optional<std::vector<int>> versionNumbers(std::string_view text)
{
    std::vector<int> numbers;
    for (std::size_t start = 0; start <= text.size();) {
        const std::size_t dot = std::min(text.find('.', start), text.size());
        int number = -1;
        if (!readNumber(text.substr(start, dot - start), number) || number < 0 || numbers.size() == 3)
            return std::nullopt;
        numbers.push_back(number);
        start = dot + 1;
    }
    return numbers;
}

std::string_view menuVersion()
{
#ifdef PAUSEWAND_MENU_VERSION
    return PAUSEWAND_MENU_VERSION;
#else
    return {};
#endif
}

bool knownIcon(std::string_view name)
{
    constexpr std::array<std::string_view, 17> kIcons = {"chest", "gem",  "sword", "swords", "leaf", "bag",    "scales", "flame",
                                                         "pin",   "bottle", "drop", "stone", "rune", "key", "spirit", "scroll", "coin"};
    return std::ranges::contains(kIcons, name);
}

std::string newerMenuNeeded(std::string_view wanted)
{
#ifdef PAUSEWAND_MENU_VERSION
    const auto need = versionNumbers(wanted), have = versionNumbers(PAUSEWAND_MENU_VERSION);
    if (need && have && *need > *have)
        return std::format("this game's support needs Pausewand {} or later (this one is {})", wanted, PAUSEWAND_MENU_VERSION);
#else
    (void)wanted;
#endif
    return {};
}

} // namespace xm

namespace xm::syntax {
namespace {

constexpr std::string_view kSpace = " \t\n"; // between words, a continuation's line break too
constexpr std::string_view kBlank = " \t";    // what a line of the file starts or ends with
constexpr std::string_view kEndOptions = "::";
constexpr std::array<std::pair<std::string_view, Page>, 2> kPages{{{"player", Page::Player}, {"world", Page::World}}};
constexpr std::string_view kRequires = "requires";
// The header lines that are one value, kept as written.
constexpr std::pair<std::string_view, std::string ManifestHeader::*> kHeaderKeys[] = {
    {"game", &ManifestHeader::game},   {"exe", &ManifestHeader::exe},
    {"engine", &ManifestHeader::engine}, {"version", &ManifestHeader::supportVersion},
    {"theme", &ManifestHeader::theme}, {"translations", &ManifestHeader::translations},
    {"build", &ManifestHeader::build},
};
constexpr std::string_view kMenuPage = "pausewand"; // the menu's own page: no manifest row goes there

std::string_view trimmed(std::string_view text)
{
    const std::size_t from = text.find_first_not_of(kSpace);
    if (from == std::string_view::npos)
        return {};
    return text.substr(from, text.find_last_not_of(kSpace) - from + 1);
}

// An option's name: lower-case letters, digits and underscores, starting with a letter.
bool optionName(std::string_view name)
{
    return !name.empty() && std::islower(static_cast<unsigned char>(name[0])) &&
           std::ranges::all_of(name, [](char c) { return std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '_'; });
}

// The word at the start of `text` (to its first space) and what follows it, trimmed.
std::pair<std::string_view, std::string_view> nextWord(std::string_view text)
{
    const std::size_t end = text.find_first_of(kSpace);
    return {text.substr(0, end), end == std::string_view::npos ? std::string_view{} : trimmed(text.substr(end))};
}

// A describe line's text quoted whole ("Health comes back..."): its quotes off; otherwise as written.
std::string unquoted(std::string text)
{
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"' && text.find('"', 1) == text.size() - 1)
        return text.substr(1, text.size() - 2);
    return text;
}

} // namespace

std::optional<std::vector<Line>> lines(std::string_view text, std::string& error)
{
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    std::vector<Line> found;
    bool afterComment = false; // the last line kept was a comment: nothing to continue
    std::istringstream in{std::string(text)};
    int number = 0;
    for (std::string line; std::getline(in, line);) {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find_first_not_of(kBlank) == std::string::npos)
            continue;
        if (kBlank.contains(line[0])) {
            if (found.empty() || afterComment) {
                error = at(number, "a continuation line with no line before it");
                return std::nullopt;
            }
            line.erase(line.find_last_not_of(kBlank) + 1); // no line's text ends with spaces
            std::string& joined = found.back().rest; // a line of its kind only: its rest starts here, not on a line break
            joined += joined.empty() ? std::string(trimmed(line)) : "\n" + line;
            continue;
        }
        afterComment = line.starts_with('#');
        if (afterComment)
            continue;
        const auto [kind, rest] = nextWord(line);
        found.push_back({number, std::string(kind), std::string(rest)});
    }
    for (const Line& line : found)
        if (std::string needed = line.kind == kRequires ? newerMenuNeeded(line.rest) : ""; !needed.empty()) {
            error = std::move(needed);
            return std::nullopt;
        }
    return found;
}

bool describeLine(std::string_view rest, std::string& row, std::string& line)
{
    std::string text;
    if (!firstWord(rest, row, text))
        return false;
    line = unquoted(std::move(text));
    return !line.empty();
}

bool firstWord(std::string_view text, std::string& word, std::string& after)
{
    text = trimmed(text);
    if (text.starts_with('"')) {
        const std::size_t close = text.find('"', 1);
        if (close == std::string_view::npos)
            return false;
        word = std::string(text.substr(1, close - 1));
        after = std::string(trimmed(text.substr(close + 1)));
        return !word.empty();
    }
    const auto [first, rest] = nextWord(text);
    word = std::string(first);
    after = std::string(rest);
    return !word.empty();
}

bool labels(std::string_view text, std::vector<std::string>& found, std::string& error)
{
    for (text = trimmed(text); !text.empty();) {
        std::string label, after;
        if (!firstWord(text, label, after)) {
            error = "a quote is not closed, or holds nothing";
            return false;
        }
        found.push_back(std::move(label));
        // after is a copy: keep reading from the same place in `text`
        text = text.substr(text.size() - after.size());
    }
    return true;
}

std::optional<Section> section(std::string_view rest, std::string& error)
{
    Section parsed;
    std::string after;
    if (!firstWord(rest, parsed.title, after)) {
        error = trimmed(rest).starts_with('"') ? "the title's quote is not closed, or holds nothing" : "no title";
        return std::nullopt;
    }
    if (parsed.title.contains(kTitleSeparator)) { // the settings keep the closed sections' titles between them
        error = std::format("the title holds \"{}\"", kTitleSeparator);
        return std::nullopt;
    }
    if (!labels(after, parsed.labels, error))
        return std::nullopt;
    if (parsed.labels.empty()) {
        error = "no row";
        return std::nullopt;
    }
    return parsed;
}

bool headerLine(const Line& line, ManifestHeader& into, std::string& error)
{
    error.clear();
    if (line.kind == "describe") {
        std::string row, explanation;
        if (describeLine(line.rest, row, explanation))
            into.descriptions[row] = explanation;
        else
            error = at(line.number, "describe <row text> <its line>");
    } else if (line.kind == "section") {
        std::string why;
        if (auto read = section(line.rest, why))
            into.sections.push_back(std::move(*read));
        else
            error = at(line.number, std::format("{}: {}", kSectionUsage, why));
    } else if (line.kind == kRequires) { // a version newer than this menu's: refused by lines()
        into.requiredMenu = line.rest;
        if (!versionNumbers(line.rest))
            error = at(line.number, "requires <menu version>");
    } else if (std::string* const field = fieldNamed(into, kHeaderKeys, line.kind)) {
        *field = line.rest;
        if (line.rest.empty())
            error = at(line.number, line.kind + " needs a value");
        else if (field == &into.supportVersion && !versionNumbers(line.rest))
            error = at(line.number, "version <major.minor.patch>");
    } else {
        return false;
    }
    return true;
}

std::optional<Row> row(std::string_view rest, Pages pages, std::string& error)
{
    Row parsed;
    std::string_view text = trimmed(rest);
    if (pages == Pages::PlayerOrWorld && !text.starts_with('"')) {
        const auto [word, after] = nextWord(text);
        if (word == kMenuPage) {
            error = "no row on the Pausewand page";
            return std::nullopt;
        }
        const auto page = std::ranges::find(kPages, word, &std::pair<std::string_view, Page>::first);
        if (page != kPages.end()) {
            parsed.page = page->second;
            text = after;
        }
    }
    std::string after;
    parsed.quoted = text.starts_with('"');
    if (!firstWord(text, parsed.label, after)) {
        error = parsed.quoted && text.find('"', 1) == std::string_view::npos ? "a label's quote is not closed" : "no label";
        return std::nullopt;
    }
    std::string_view left = after;
    while (!left.empty()) {
        const auto [word, next] = nextWord(left);
        if (word == kEndOptions) {
            left = next;
            break;
        }
        if (word.size() > 1 && word[0] == '+' && optionName(word.substr(1))) {
            parsed.flags.emplace(word.substr(1));
        } else if (const std::size_t equals = word.find('=');
                   equals != std::string_view::npos && equals + 1 < word.size() && optionName(word.substr(0, equals))) {
            parsed.options[std::string(word.substr(0, equals))] = std::string(word.substr(equals + 1));
        } else {
            break;
        }
        left = next;
    }
    parsed.payload = std::string(left);
    if (parsed.payload.empty()) {
        error = std::format("nothing after the label \"{}\"", parsed.label);
        return std::nullopt;
    }
    return parsed;
}

bool onlyKnown(const Row& row, std::initializer_list<std::string_view> options, std::initializer_list<std::string_view> flags,
               std::string& unknown)
{
    for (const auto& [name, value] : row.options)
        if (std::ranges::find(options, name) == options.end()) {
            unknown = "unknown option " + name;
            return false;
        }
    for (const std::string& flag : row.flags)
        if (std::ranges::find(flags, flag) == flags.end()) {
            unknown = "unknown flag +" + flag;
            return false;
        }
    return true;
}

std::optional<Row> row(std::string_view rest, Pages pages, std::initializer_list<std::string_view> options,
                       std::initializer_list<std::string_view> flags, std::string& why)
{
    auto read = row(rest, pages, why);
    if (read && !onlyKnown(*read, options, flags, why))
        read.reset();
    return read;
}

std::optional<MarkSide> markSide(const Row& row, std::string& why)
{
    const MarkSide side{row.flags.contains("hostile"), row.flags.contains("neutral"), row.flags.contains("friend")};
    if (side.hostile + side.neutral + side.ally > 1) {
        why = "+hostile, +neutral or +friend, one of them";
        return std::nullopt;
    }
    return side;
}

std::optional<Setting> setting(std::string_view rest, std::string& error)
{
    Setting parsed;
    std::string word;
    bool quoted = false, any = false, startedQuoted = false;
    // A word ended: a flag, an option (never a quoted word, never the first: what the line is), or a word.
    const auto ended = [&] {
        const std::size_t equals = word.find('=');
        if (!startedQuoted && !parsed.words.empty() && word.size() > 1 && word[0] == '+' && optionName(std::string_view(word).substr(1))) {
            parsed.flags.insert(word.substr(1));
        } else if (!startedQuoted && !parsed.words.empty() && equals != std::string::npos && optionName(std::string_view(word).substr(0, equals))) {
            if (equals + 1 == word.size()) {
                error = std::format("option {} is empty", word.substr(0, equals));
                return false;
            }
            if (!parsed.options.emplace(word.substr(0, equals), word.substr(equals + 1)).second) {
                error = std::format("option {} given twice", word.substr(0, equals));
                return false;
            }
        } else {
            parsed.words.push_back(word);
        }
        word.clear(), any = false, startedQuoted = false;
        return true;
    };
    for (const char c : trimmed(rest)) {
        if (c == '"') {
            startedQuoted = startedQuoted || !any;
            quoted = !quoted, any = true;
        } else if ((c == ' ' || c == '\t') && !quoted) {
            if (any && !ended())
                return std::nullopt;
        } else {
            word += c, any = true;
        }
    }
    if (quoted) {
        error = "a quote is not closed";
        return std::nullopt;
    }
    if (any && !ended())
        return std::nullopt;
    return parsed;
}

std::vector<std::string> wordsOf(const std::string& text)
{
    std::istringstream in(text);
    return {std::istream_iterator<std::string>(in), {}};
}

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

std::optional<std::vector<std::string_view>> commaParts(std::string_view text)
{
    std::vector<std::string_view> parts;
    for (std::size_t start = 0;;) {
        const std::size_t comma = text.find(',', start);
        parts.push_back(text.substr(start, comma - start));
        if (parts.back().empty())
            return std::nullopt;
        if (comma == std::string_view::npos)
            return parts;
        start = comma + 1;
    }
}

std::optional<std::vector<float>> numbers(std::string_view text)
{
    const auto parts = commaParts(text);
    if (!parts)
        return std::nullopt;
    std::vector<float> found;
    for (const std::string_view part : *parts) {
        float number = 0;
        if (!readNumber(part, number) || !std::isfinite(number) ||
            std::ranges::find(found, number) != found.end())
            return std::nullopt;
        found.push_back(number);
    }
    if (found.size() < 2 || found.size() > kMostFactors)
        return std::nullopt;
    return found;
}

std::optional<std::vector<float>> factorsDownToZero(std::string_view text)
{
    auto found = numbers(text);
    if (!found || found->front() != 1.0f || std::ranges::any_of(*found, [](float factor) { return factor < 0; }))
        return std::nullopt;
    return found;
}

std::optional<std::vector<float>> factors(std::string_view text)
{
    auto found = factorsDownToZero(text);
    if (found && std::ranges::contains(*found, 0.0f))
        return std::nullopt;
    return found;
}

std::optional<std::pair<std::string, std::string>> onOff(std::string_view text)
{
    const std::size_t split = text.rfind(kOnOff);
    if (split == std::string_view::npos)
        return std::nullopt;
    return std::pair{std::string(text.substr(0, split)), std::string(text.substr(split + kOnOff.size()))};
}

std::string factorName(float factor)
{
    return std::format("×{}", factor);
}

std::string factorsText(const std::vector<float>& factors)
{
    std::string text;
    for (const float factor : factors)
        text += std::format("{}{}", text.empty() ? "" : ",", factor);
    return text;
}

bool currencyWord(std::string_view word)
{
    return !word.empty() && std::ranges::all_of(word, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '-'; });
}

std::string goldLabel(std::string_view currency)
{
    if (currency.empty())
        return "Gold to add";
    std::string label(currency);
    label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    return label + " to add";
}

const char* goldHelp(std::string_view currency)
{
    return currency.empty() ? "Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes gold away)."
                            : "Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes some away).";
}

std::string goldNotice(std::string_view currency, int count)
{
    if (currency.empty())
        return count > 0 ? trf("Added {} gold", count) : trf("Removed {} gold", -count);
    const std::string text = std::format("{} {{}} {}", count > 0 ? "Added" : "Removed", currency);
    const int amount = count > 0 ? count : -count;
    return std::vformat(tr(text.c_str()), std::make_format_args(amount));
}

std::string at(int number, std::string_view text)
{
    return std::format("line {}: {}", number, text);
}

std::vector<std::string> listed(const Setting& line, const std::string& name)
{
    std::vector<std::string> items;
    const std::string option = line.option(name);
    if (option.empty())
        return items;
    for (const auto part : std::views::split(option, ','))
        items.emplace_back(part.begin(), part.end());
    if (std::ranges::any_of(items, &std::string::empty))
        items.clear();
    return items;
}

bool halves(const std::string& text, std::string& file, std::string& inside)
{
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == text.size())
        return false;
    file = text.substr(0, colon), inside = text.substr(colon + 1);
    return true;
}

std::optional<PinKind> pinKind(const Setting& line)
{
    PinKind kind;
    kind.types = listed(line, "types");
    kind.ends = line.flags.contains("done");
    if (line.words.size() != 2 || line.flags.size() != (kind.ends ? 1u : 0u) || line.options.size() != 2 || kind.types.empty() ||
        !line.options.contains("icon") || !knownIcon(line.options.at("icon")))
        return std::nullopt;
    kind.label = line.words[1], kind.icon = line.options.at("icon");
    return kind;
}

std::optional<std::vector<Line>> linesAfterHeader(std::string_view text, ManifestHeader& into, std::string& error)
{
    auto read = lines(text, error);
    if (!read)
        return std::nullopt;
    std::vector<Line> rest;
    for (Line& line : *read) {
        if (!headerLine(line, into, error))
            rest.push_back(std::move(line));
        else if (!error.empty())
            return std::nullopt;
    }
    return rest;
}

std::string fill(std::string text, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values) {
        const std::string mark = "{" + name + "}";
        for (std::size_t at = text.find(mark); at != std::string::npos; at = text.find(mark, at + value.size()))
            text.replace(at, mark.size(), value);
    }
    return text;
}

} // namespace xm::syntax
