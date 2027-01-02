// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The grammar every engine's manifest shares (Unreal, CryEngine, REDengine 3): its lines, and the parts of a row line.
// What a line does in the game, its payload, is left to the engine's kit.
//
//     <kind> [<page>] <label> [<option>]... [::] <payload>
//
// - `#` starts a comment line. A line starting with a space or a tab continues the one before it (joined with a line
//   break, so that Lua stays as written; the spaces ending it dropped, as a first line's are).
// - page: `player` (the default) or `world`, for the kinds that may go on both; a label that is one of these words (or
//   `pausewand`: no row goes on that page) is quoted.
// - label: one word, or a phrase in double quotes.
// - options: `name=value` or `+flag` (lower-case names), read until the first word that is neither; `::` ends them
//   (and is dropped), for a payload that would start like one.
// - payload: the rest of the line, as written.

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xm {

// A version's numbers ("1.2.0": 1, 2, 0), three at most; none if the text is not one.
std::optional<std::vector<int>> versionNumbers(std::string_view text);

// Why this menu cannot run a support that `requires` the menu version `wanted` ("this game's support needs Pausewand
// 0.4.0 or later (this one is 0.3.0)"); empty when it can, or when `wanted` is not a version (the line's own check).
std::string newerMenuNeeded(std::string_view wanted);

// Whether `name` is one of the drawn icons of markers and map places (modules/common/overlay_icons): another name (a
// typo) would silently show a ring.
bool knownIcon(std::string_view name);

// The menu's own version ("0.7.1"), "" in a build without it.
std::string_view menuVersion();

} // namespace xm

namespace xm::syntax {

// One line of a manifest, its continuation lines joined: its first word, the rest, and the number of its first line.
struct Line {
    int number = 0;
    std::string kind;
    std::string rest;
};

// The manifest's lines, comments and blank lines left out; none, with `error` naming the line, when a continuation
// line has no line before it, or saying that its requires line wants a newer menu (said first, rather than a line this
// menu does not know).
std::optional<std::vector<Line>> lines(std::string_view text, std::string& error);

enum class Page { Player, World };
// Where a kind of row may go: the Player page only (no page word read), or the World page too (with `world`).
enum class Pages { Player, PlayerOrWorld };

// Whether a row's words (after its kind) start with `pausewand`, taken off them: the row goes on the menu's own page.
inline bool takeMenuPage(std::string_view& rest)
{
    constexpr std::string_view kMenuPage = "pausewand ";
    if (!rest.starts_with(kMenuPage))
        return false;
    rest.remove_prefix(kMenuPage.size());
    return true;
}

// What a line's options say of `name`, "" without it.
inline std::string valueOf(const std::map<std::string, std::string>& options, const std::string& name)
{
    const auto found = options.find(name);
    return found == options.end() ? std::string() : found->second;
}

// A row line's parts after its kind.
struct Row {
    Page page = Page::Player;
    std::string label;
    bool quoted = false; // the label was in double quotes
    std::map<std::string, std::string> options; // name=value
    std::set<std::string> flags;                // +flag
    std::string payload;

    // The value of option `name`, "" without it (an option's value is never empty).
    std::string option(const std::string& name) const { return valueOf(options, name); }
};

// A setting line's parts after its kind ("map regions Subsystem.GetRegion table=/Game/T.T text=Name +flag"): its
// words (what it acts on; a quoted phrase is one word, without its quotes, and never an option), its options
// (`name=value` anywhere after the first word, a value holding spaces quoted: `field="Trigger ID"`) and its flags.
// The manifest audit's form for lines that are not rows: few words, the rest named.
struct Setting {
    std::vector<std::string> words;
    std::map<std::string, std::string> options;
    std::set<std::string> flags;

    // The value of option `name`, "" without it (an option's value is never empty).
    std::string option(const std::string& name) const { return valueOf(options, name); }
};
// A setting line's rest; none, with `error`, when a quote is not closed, an option is empty or given twice.
std::optional<Setting> setting(std::string_view rest, std::string& error);

// The items of option `name` ("types=a,b"); none without it or when one is empty ("a,,b", "a,").
std::vector<std::string> listed(const Setting& line, const std::string& name);

// "<file>:<what is in it>", its halves; false, both left as they were, when one is missing.
bool halves(const std::string& text, std::string& file, std::string& inside);

// A kind of the map's pins ("map pin <label> types=<type>[,<type>...] icon=<icon> [+done]"), the same in the kits reading
// the game's files: which types it shows, and whether they end (+done: they leave the map once done, counted).
struct PinKind {
    std::string label, icon;
    std::vector<std::string> types;
    bool ends = false;
};
inline constexpr const char* kPinKindUsage = "map pin <label> types=<type>[,<type>...] icon=<icon> [+done], after the map pins line";
// It from a map line whose first word is "pin"; none when it is not one (kPinKindUsage says its form).
std::optional<PinKind> pinKind(const Setting& line);

// The parts of a row line's rest, on the pages a kind of row may go on. None, with `error`, when there is no
// label, a quote is not closed, the page is Pausewand's, or nothing follows the label and the options.
std::optional<Row> row(std::string_view rest, Pages pages, std::string& error);
// The same, with none but those options and flags: refused too, `why` naming the one it does not know.
std::optional<Row> row(std::string_view rest, Pages pages, std::initializer_list<std::string_view> options,
                       std::initializer_list<std::string_view> flags, std::string& why);

// Whether the row has only options and flags among these (each kind of line has its own); false with the first
// other one said in `unknown` ("unknown option size", "unknown flag +loud").
bool onlyKnown(const Row& row, std::initializer_list<std::string_view> options, std::initializer_list<std::string_view> flags,
               std::string& unknown);

// What a mark line's points are to the player, the same flags for every engine, one at most: +hostile (enemies: red, heard
// by the threat alert), +neutral (yellow; a town is full of them: their switch is off at first) or +friend (green).
struct MarkSide {
    bool hostile = false, neutral = false, ally = false;
    bool peaceful() const { return neutral || ally; }  // characters the player has no quarrel with
    bool any() const { return hostile || peaceful(); } // the line marks characters, one of the three
};
// It from a mark line's flags; none, with `why`, when several are there.
std::optional<MarkSide> markSide(const Row& row, std::string& why);

// The first word or quoted phrase of `text`, and what follows it (trimmed); false when there is none.
bool firstWord(std::string_view text, std::string& word, std::string& after);
// Rows' labels, one word or a phrase in double quotes each (an order, world or section line's); false with `error`
// when a quote is not closed or holds nothing.
bool labels(std::string_view text, std::vector<std::string>& found, std::string& error);

// A section line: its title, then the rows it groups, by their labels (see labels()). Its rows go under that title on
// the page they are on; a title given again adds rows to it.
struct Section {
    std::string title;
    std::vector<std::string> labels;
};
// A section line's rest; none, with `error`, without a title or a row, or with a quote not closed.
std::optional<Section> section(std::string_view rest, std::string& error);
// Its usage, said with its errors.
inline constexpr std::string_view kSectionUsage = "section <title> <row text> [row text...]";

// A describe line's rest: the row's text, then its line (quoted whole, "Health comes back...": its quotes off; else as
// written); false when either is missing or the line empty.
bool describeLine(std::string_view rest, std::string& row, std::string& line);

// What every engine's manifest says the same way: the base each kit's Manifest derives from.
struct ManifestHeader {
    std::string game, exe, engine;
    // This game's support (the manifest, its theme and pack), apart from the menu's version and the game's: "version
    // 1.2.0", in the game's changelog and at the bottom right of the menu. And the menu's oldest version it works with
    // ("requires 0.2.0"): an older menu refuses it, saying so, rather than stopping at a line it does not know.
    std::string supportVersion, requiredMenu;
    std::string theme;        // the menu's look for this game: a theme file next to the manifest, "" for none
    std::string translations; // the game's own texts in the player's languages: a file next to the manifest, "" for none
    std::string build;        // the executable it was made on (exeBuild), "" if not recorded: a game updated since is told
    std::map<std::string, std::string> descriptions; // describe lines: a row's text -> its line
    std::vector<Section> sections; // section lines: rows grouped under a title, on the page they are on
};
// Whether `line` is one of those (game, exe, engine, version, requires, theme, translations, build, describe, section):
// read into `into`, `error` then saying why it is refused, "" when it is not.
bool headerLine(const Line& line, ManifestHeader& into, std::string& error);
// The manifest's lines but its header's, read into `into`; none, with `error`, when one is refused.
std::optional<std::vector<Line>> linesAfterHeader(std::string_view text, ManifestHeader& into, std::string& error);

// Whether a map picture's side in pixels can go with the map lines read before it: the menu's pictures from pixels are
// 1024 at most each way (SDK picture), and the map's are one size.
template <typename Map>
bool tileFits(int tile, const std::vector<Map>& before)
{
    constexpr int kMostTile = 1024;
    return tile <= kMostTile && (before.empty() || tile == before.front().tile);
}
inline constexpr std::string_view kTileUsage = "worldmap tile=: 1024 at most, the same on every worldmap line (the map's pictures are one size)";

// The manifest's field that `keys` names `key` (a line whose rest is one value); null when none does.
template <typename Manifest, typename Field, std::size_t kCount>
Field* fieldNamed(Manifest& manifest, const std::pair<std::string_view, Field Manifest::*> (&keys)[kCount], std::string_view key)
{
    for (const auto& [name, field] : keys)
        if (key == name)
            return &(manifest.*field);
    return nullptr;
}

// A button's pick= value: the action choice row it is one option of, rather than a row of its own
// (modules/common/action_choice.hpp makes the row): its row's label and description (the menu's own texts). `own`: the
// option that leaves it to the game, for what a load gives back to it: the others are given again after each load.
struct Pick {
    std::string_view name;
    const char* label;
    const char* description;
    const char* own = nullptr;
};
inline constexpr Pick kPicks[] = {
    {"time", "Time of day", "The clock goes to the time chosen, once the choice stays on it a moment or the menu closes."},
    {"weather", "Weather", "The weather changes to the one chosen and stays after each load, until Natural weather.", "Natural weather"},
    {"season", "Season", "The season changes to the one chosen, once the choice stays on it a moment or the menu closes."},
};
inline const Pick* pickNamed(std::string_view name)
{
    for (const Pick& pick : kPicks)
        if (pick.name == name)
            return &pick;
    return nullptr;
}
inline bool knownPick(const std::string& name)
{
    return pickNamed(name) != nullptr;
}
inline constexpr const char* kPickUsage = "pick=time, weather or season";

// The most options a choice of factors has: more is no row to go through one press at a time.
inline constexpr std::size_t kMostFactors = 100;

// The parts of 1 a multiplier typed in the menu is rounded to: two decimals.
inline constexpr float kTypedParts = 100;

// How many factors a range from `lowest` to `highest` by `step` holds, ends included (in double: a tiny step's count can
// pass any integer's range).
inline double rangeCount(double lowest, double highest, double step)
{
    return std::round((highest - lowest) / step) + 1;
}

// A text's words, cut at its spaces (quotes not looked at: row and setting read those).
std::vector<std::string> wordsOf(const std::string& text);

// The option `name=`'s text, taken out of the words; none when it is missing.
std::optional<std::string> takeOption(std::vector<std::string>& words, std::string_view name);

// A comma-separated list's parts ("a,b,c"), in order; none when one is empty ("a,,b", "a,", "").
std::optional<std::vector<std::string_view>> commaParts(std::string_view text);

// Numbers, comma-separated ("0,50,100"): two to kMostFactors, each finite and different from the ones before; none for
// anything else.
std::optional<std::vector<float>> numbers(std::string_view text);
// A multiplier line's factors (numbers()), the first 1 (the game's own values) and each positive ("1,2,3,5,10"); none
// for anything else.
std::optional<std::vector<float>> factors(std::string_view text);
// The same, one of them 0 allowed after the first ("1,0.5,0.1,0": down to nothing); none for anything else.
std::optional<std::vector<float>> factorsDownToZero(std::string_view text);
// A factor as its choice shows it: "×2", "×0.5".
std::string factorName(float factor);
// Factors as a line writes them, the way factors() reads them back: "1,1.5,2".
std::string factorsText(const std::vector<float>& factors);

// What splits a switch's command for on from its command for off: "addfact('x') / removefact('x')".
constexpr std::string_view kOnOff = " / ";
// A switch's on and off commands, split at its last kOnOff (the on part may hold one: a division); none without one.
std::optional<std::pair<std::string, std::string>> onOff(std::string_view text);

// The money row's label and notices, from a manifest's `currency <word>` ("groschen"): "Groschen to add",
// "Added 50 groschen", translated by the game's translations file; the menu's own gold texts without a word.
std::string goldLabel(std::string_view currency);
bool currencyWord(std::string_view word); // what a currency line may hold: letters (and '-'), one word
std::string goldNotice(std::string_view currency, int count); // count < 0: removed
const char* goldHelp(std::string_view currency);              // the row's line, English (the menu translates it)

// An error said with its line: "line 12: <text>".
std::string at(int number, std::string_view text);

// `text` with each {name} replaced by its value (a key, a count, a speed); a value is never filled itself.
std::string fill(std::string text, const std::map<std::string, std::string>& values);

} // namespace xm::syntax
