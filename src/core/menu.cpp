// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/menu.hpp"

#include "core/i18n.hpp"
#include "core/lower_case.hpp"
#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"
#include "core/scripts.hpp"
#include "core/utf8_text.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <unordered_map>
#include <unordered_set>
#include <format>
#include <charconv>
#include <cctype>

namespace xm {

Page::Page(std::string title, Fill fill) : title_(std::move(title)), fill_(std::move(fill)) {}

Page& Page::page(std::string title)
{
    for (Row& row : rows_)
        if (auto* link = std::get_if<Link>(&row.kind); link && row.label == title && link->page && !link->page->fill_ && !link->page->isCanvas())
            return *link->page;
    return dynamic(std::move(title), {});
}

namespace {

// A title's place in an order: its index, -1 when not named (before every named one).
std::ptrdiff_t rankIn(const std::vector<std::string>& order, const std::string& title)
{
    const auto found = std::ranges::find(order, title);
    return found == order.end() ? -1 : found - order.begin();
}

// A row's group inside a section, in this order: what it shows (a value), what it scales (a slider, a choice), what it
// does once (an action, an amount typed, a page), then its switches.
int kindRank(const Row& row)
{
    enum Rank { kValue, kScale, kOnce, kSwitch };
    return std::visit(
        [](const auto& kind) {
            using T = std::decay_t<decltype(kind)>;
            if constexpr (std::is_same_v<T, Toggle>)
                return kSwitch;
            else if constexpr (std::is_same_v<T, Action> || std::is_same_v<T, Text> || std::is_same_v<T, Link>)
                return kOnce;
            else if constexpr (std::is_same_v<T, Slider> || std::is_same_v<T, Choice> || std::is_same_v<T, Factor>)
                return kScale;
            else
                return kValue;
        },
        row.kind);
}

constexpr std::size_t kNumberLength = 8; // the most characters of a number typed

// Whether Left steps the row's value back (a slider, a choice, a multiplier).
bool stepsBack(const Row& row)
{
    return std::holds_alternative<Slider>(row.kind) || std::holds_alternative<Choice>(row.kind) || std::holds_alternative<Factor>(row.kind);
}

// Whether a key may switch or run the row with the menu closed: a choice only when it is between two options.
bool takesShortcut(const Row& row)
{
    const Choice* const choice = std::get_if<Choice>(&row.kind);
    return std::holds_alternative<Toggle>(row.kind) || std::holds_alternative<Action>(row.kind) || std::holds_alternative<Text>(row.kind) ||
           (choice && choice->options.size() == 2);
}

// The numbers a row takes when one is typed: whole ones only on a slider that steps by whole numbers (a level).
struct Typed {
    float* value;
    float least, most;
    bool whole;
};
std::optional<Typed> typedIn(const Row& row)
{
    if (const Factor* factor = std::get_if<Factor>(&row.kind)) {
        const auto [least, most] = std::ranges::minmax(factor->steps);
        return Typed{factor->value, least, most, false};
    }
    if (const Slider* slider = std::get_if<Slider>(&row.kind))
        return Typed{slider->value, slider->min, slider->max, slider->step >= 1 && slider->step == std::floor(slider->step)};
    return std::nullopt;
}

// A number as the player types it or the settings keep it ("1.33", "1,33", "×1.33", "x1.33"); none for anything else.
std::optional<float> numberOf(std::string_view text)
{
    for (const std::string_view times : {"×", "x", "X"})
        if (text.starts_with(times)) {
            text.remove_prefix(times.size());
            break;
        }
    std::string digits(text);
    std::ranges::replace(digits, ',', '.');
    float number = 0;
    return readNumber(digits, number) && std::isfinite(number) ? std::optional(number) : std::nullopt;
}

// The number brought within a multiplier's steps: one of the player's own from then on when it is none of them, the
// oldest leaving when they are too many. The value is not touched: a module's thread reads it.
float keepOwn(Factor& factor, float number)
{
    constexpr std::size_t kOwnKept = 10;
    const auto [least, most] = std::ranges::minmax(factor.steps);
    const float within = std::clamp(number, least, most);
    if (std::ranges::contains(factor.steps, within))
        return within;
    std::erase(factor.own, within);
    factor.own.push_back(within);
    if (factor.own.size() > kOwnKept)
        factor.own.erase(factor.own.begin());
    return within;
}

// A multiplier's saved number put back as it was kept (a step may have more decimals than a typed one).
bool giveSaved(Factor& factor, std::string_view text)
{
    const auto number = numberOf(text);
    if (number)
        *factor.value = keepOwn(factor, *number);
    return number.has_value();
}

// The number typed given to the row, rounded (typed.whole, kTypedParts) and brought within its bounds; nothing typed, or no
// number: the row keeps the one it has.
void giveTyped(Row& row, const Typed& typed, std::string_view text)
{
    const auto number = numberOf(text);
    if (!number)
        return;
    const float rounded = typed.whole ? std::round(*number) : std::round(*number * syntax::kTypedParts) / syntax::kTypedParts;
    if (Factor* factor = std::get_if<Factor>(&row.kind))
        *factor->value = keepOwn(*factor, rounded);
    else
        *typed.value = std::clamp(rounded, typed.least, typed.most);
}

// A multiplier's steps, each of the player's own numbers between the two it stands between: there is always such a pair
// next to each other, whatever their order, as it is between the least and the most.
std::vector<float> stepsWithOwn(const Factor& factor)
{
    std::vector<float> steps = factor.steps;
    for (const float own : factor.own)
        for (std::size_t i = 1; i < steps.size(); ++i)
            if ((steps[i - 1] < own) == (own < steps[i])) {
                steps.insert(steps.begin() + static_cast<std::ptrdiff_t>(i), own);
                break;
            }
    return steps;
}

// The step after or before the value (direction 1 or -1), stopping at the ends.
float stepFrom(const Factor& factor, int direction)
{
    const std::vector<float> steps = stepsWithOwn(factor);
    const auto at = std::ranges::find(steps, *factor.value) - steps.begin();
    const auto last = static_cast<std::ptrdiff_t>(steps.size()) - 1;
    return at > last ? steps.front() : steps[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(at + direction, 0, last))];
}

} // namespace

std::optional<std::pair<std::string, std::string>> typedBounds(const Row& row)
{
    const auto typed = typedIn(row);
    if (!typed)
        return std::nullopt;
    if (std::holds_alternative<Factor>(row.kind))
        return std::pair{syntax::factorName(typed->least), syntax::factorName(typed->most)};
    return std::pair{std::format("{}", typed->least), std::format("{}", typed->most)};
}

void Page::order(std::vector<std::string> titles)
{
    order_ = std::move(titles);
    std::ranges::stable_sort(rows_, {}, [&](const Row& row) { return rankIn(order_, row.label); });
}

Page& Page::dynamic(std::string title, Fill fill)
{
    auto child = std::make_unique<Page>(title, std::move(fill));
    Page& ref = *child;
    // Before the first row ranked after it: in order(), whenever it comes.
    const std::ptrdiff_t rank = rankIn(order_, title);
    const auto at = std::ranges::find_if(rows_, [&](const Row& row) { return rankIn(order_, row.label) > rank; });
    added_ = static_cast<std::size_t>(rows_.insert(at, {std::move(title), Link{std::move(child)}}) - rows_.begin());
    return ref;
}

void Page::add(Row row)
{
    added_ = rows_.size();
    rows_.push_back(std::move(row));
}

void Page::toggle(std::string label, bool* value)
{
    add({std::move(label), Toggle{value}});
}

void Page::slider(std::string label, float* value, float min, float max, float step)
{
    add({std::move(label), Slider{value, min, max, step}});
}

void Page::choice(std::string label, int* index, std::vector<std::string> options)
{
    add({std::move(label), Choice{index, std::move(options)}});
}

void Page::factor(std::string label, float* value, std::vector<float> steps)
{
    if (value && !steps.empty())
        add({std::move(label), Factor{value, std::move(steps), {}}});
}

void Page::text(std::string label, std::function<std::string()> get, std::function<void(std::string)> set, std::size_t max)
{
    add({std::move(label), Text{std::move(get), std::move(set), max}});
}

void Page::info(std::string label, std::function<std::string()> get)
{
    add({std::move(label), Info{std::move(get)}});
}

void Page::action(std::string label, std::function<void()> run)
{
    add({std::move(label), Action{std::move(run)}});
}

Page& Page::canvas(std::string title, CanvasDraw draw, CanvasNav nav)
{
    Page& built = dynamic(std::move(title), {}); // its own page: a page of rows of the same title stays one of rows
    built.canvasDraw_ = std::move(draw);
    built.canvasNav_ = std::move(nav);
    return built;
}

Page& Page::grid(std::string title, std::string verb, Fill fill, GridRun run)
{
    Page& built = dynamic(std::move(title), std::move(fill));
    built.verb_ = std::move(verb);
    built.run_ = std::move(run);
    return built;
}

void Page::tile(Tile tile)
{
    tiles_.push_back(std::move(tile));
}

void Page::image(void* texture)
{
    if (!tiles_.empty())
        tiles_.back().image = texture;
}

void Page::alternate(std::string verb, GridRun run)
{
    verb2_ = std::move(verb);
    run2_ = std::move(run);
}

void Page::command(const GridRun& run)
{
    std::vector<std::size_t> targets = checked_;
    if (targets.empty() && focused() && !focused()->locked)
        targets.push_back(visible_[selected_]);
    if (targets.empty() || !run)
        return;
    checked_.clear();
    std::vector<std::string> titles;
    for (const std::size_t i : targets)
        titles.push_back(tiles_[i].title);
    run(targets, quantity());
    for (auto title = titles.rbegin(); title != titles.rend(); ++title) {
        std::erase(recent_, *title);
        recent_.insert(recent_.begin(), *title);
    }
    if (recent_.size() > kKeptRecent)
        recent_.resize(kKeptRecent);
    filter();
}

// How recent a tile is: its place in the recent list (0 the latest), or the list's size when it is not in it.
std::ptrdiff_t Page::recentRank(const Tile& tile) const
{
    return std::ranges::find(recent_, tile.title) - recent_.begin();
}

bool Page::isRecent(const Tile& tile) const
{
    return recentRank(tile) < static_cast<std::ptrdiff_t>(recent_.size());
}

// The groups and their counts: All, then Favorites and Recent when they have tiles, then the module's. The group shown
// is kept by name: Favorites or Recent appearing moves the others.
void Page::countGroups()
{
    const std::string before = group_ > 0 && group_ < groups_.size() ? groups_[group_].first : "";
    groups_.assign(1, {"All", tiles_.size()});
    builtIn_ = 1;
    if (const auto count = std::ranges::count_if(tiles_, [&](const Tile& tile) { return favorite(tile); })) {
        groups_.push_back({kFavorites, static_cast<std::size_t>(count)});
        ++builtIn_;
    }
    if (const auto count = std::ranges::count_if(tiles_, [&](const Tile& tile) { return isRecent(tile); })) {
        groups_.push_back({kRecent, static_cast<std::size_t>(count)});
        ++builtIn_;
    }
    for (const Tile& tile : tiles_) {
        // After the menu's own: a game category named "Recent" is the game's.
        const auto found = std::find_if(groups_.begin() + static_cast<std::ptrdiff_t>(builtIn_), groups_.end(),
                                        [&](const auto& group) { return group.first == tile.group; });
        if (found == groups_.end())
            groups_.push_back({tile.group, 1});
        else
            ++found->second;
    }
    if (!before.empty()) {
        const auto found = std::ranges::find(groups_, before, &std::pair<std::string, std::size_t>::first);
        group_ = found == groups_.end() ? 0 : static_cast<std::size_t>(found - groups_.begin());
    }
    if (group_ >= groups_.size())
        group_ = 0;
}

// The visible tiles in the order chosen; the recent ones, most recent first, whatever the order chosen.
void Page::sortVisible(bool recent)
{
    if (recent) {
        std::ranges::stable_sort(visible_, {}, [&](std::size_t i) { return recentRank(tiles_[i]); });
    } else if (sort_ == 1) {
        std::vector<std::string> titles(tiles_.size());
        for (const std::size_t i : visible_)
            titles[i] = folded(tiles_[i].title);
        std::ranges::stable_sort(visible_, {}, [&](std::size_t i) -> const std::string& { return titles[i]; });
    } else if (sort_ == 2) { // the number in the note, largest first; tiles without one after
        const auto count = [&](std::size_t i) {
            const std::string& note = tiles_[i].note;
            const auto digit = std::ranges::find_if(note, [](char c) { return c >= '0' && c <= '9'; });
            long long number = -1;
            if (digit != note.end())
                std::from_chars(&*digit, note.data() + note.size(), number);
            return -number;
        };
        std::ranges::stable_sort(visible_, {}, count);
    }
}

void Page::filter()
{
    countGroups();
    const std::string needle = folded(search_);
    visible_.clear();
    const std::string& shown = groups_[group_].first;
    const bool ours = group_ > 0 && group_ < builtIn_;
    const bool favorites = ours && shown == kFavorites, recent = ours && shown == kRecent;
    for (std::size_t i = 0; i < tiles_.size(); ++i)
        if ((group_ == 0 || (favorites && favorite(tiles_[i])) || (recent && isRecent(tiles_[i])) ||
             (!favorites && !recent && tiles_[i].group == shown)) &&
            (needle.empty() || folded(tiles_[i].title).find(needle) != std::string::npos))
            visible_.push_back(i);
    sortVisible(recent);
    selected_ = visible_.empty() ? 0 : std::min(selected_, visible_.size() - 1);
}

// A list page built again from its module, on the same row (the last one if it has fewer now) or section heading.
void Page::rebuildOnRow()
{
    const std::size_t selected = selected_;
    std::string heading = std::move(heading_);
    rebuild(false);
    selected_ = rows_.empty() ? 0 : std::min(selected, rows_.size() - 1);
    heading_ = std::move(heading);
}

void Page::rebuild(bool keepState)
{
    if (!fill_)
        return;
    // Remembered by content: indices change when the list does.
    // Two copies of one item have the same group and title: told apart by their order.
    const auto keysNow = [this] {
        std::unordered_map<std::string, int> alike;
        std::vector<std::string> keys;
        keys.reserve(tiles_.size());
        for (const Tile& tile : tiles_) {
            std::string key = tile.group + '\n' + tile.title;
            if (const int before = alike[key]++; before > 0)
                key += '\n' + std::to_string(before);
            keys.push_back(std::move(key));
        }
        return keys;
    };
    std::unordered_set<std::string> checks;
    std::string focus, group;
    const std::size_t oldSelected = selected_;
    shown_.clear();
    if (keepState) {
        shown_.assign(visible_.begin() + static_cast<std::ptrdiff_t>(std::min(firstShown_, visible_.size())), visible_.end());
        const std::vector<std::string> keys = keysNow();
        for (const std::size_t i : checked_)
            checks.insert(keys[i]);
        if (const Tile* tile = focused())
            focus = keys[static_cast<std::size_t>(tile - tiles_.data())];
        if (group_ > 0 && group_ < groups_.size())
            group = groups_[group_].first;
    } else {
        search_.clear();
    }
    rows_.clear();
    sectionLabels_.clear(); // a fill gives its sections again with its rows
    heading_.clear();
    tiles_.clear();
    checked_.clear();
    loading_.clear();
    selected_ = 0;
    group_ = 0;
    fill_(*this);
    if (!isGrid()) {
        if (keepState && !rows_.empty())
            selected_ = std::min(oldSelected, rows_.size() - 1);
        return;
    }
    const std::vector<std::string> keys = keepState ? keysNow() : std::vector<std::string>(tiles_.size());
    for (std::size_t i = 0; i < tiles_.size(); ++i)
        if (!tiles_[i].locked && checks.contains(keys[i])) // locked since: not acted on
            checked_.push_back(i);
    filter();
    for (std::size_t i = 1; i < groups_.size() && !group.empty(); ++i)
        if (groups_[i].first == group)
            group_ = i;
    selected_ = keepState ? oldSelected : 0;
    filter();
    for (std::size_t i = 0; i < visible_.size() && !focus.empty(); ++i)
        if (keys[visible_[i]] == focus)
            selected_ = i;
}

void Page::handleGrid(Nav nav, std::size_t columns)
{
    const std::size_t count = visible_.size();
    switch (nav) {
    case Nav::Up:
        if (selected_ >= columns)
            selected_ -= columns;
        break;
    case Nav::Down:
        if (selected_ + columns < count)
            selected_ += columns;
        else if (count > 0 && selected_ / columns < (count - 1) / columns)
            selected_ = count - 1; // the last row is short: its last tile
        break;
    case Nav::Left:
        if (selected_ > 0)
            --selected_;
        break;
    case Nav::Right:
        if (selected_ + 1 < count)
            ++selected_;
        break;
    case Nav::Check:
        if (const Tile* tile = focused(); tile && !tile->locked) {
            const std::size_t index = visible_[selected_];
            if (const auto found = std::ranges::find(checked_, index); found != checked_.end())
                checked_.erase(found);
            else
                checked_.push_back(index);
        }
        break;
    case Nav::NextGroup:
    case Nav::PrevGroup:
        group_ = (group_ + (nav == Nav::NextGroup ? 1 : groups_.size() - 1)) % groups_.size();
        selected_ = 0;
        filter();
        break;
    case Nav::More:
        quantity_ = std::min(quantity_ + 1, std::size(kQuantities) - 1);
        break;
    case Nav::Less:
        quantity_ = quantity_ > 0 ? quantity_ - 1 : 0;
        break;
    case Nav::Select:
        command(run_);
        break;
    case Nav::Sort:
        sort_ = (sort_ + 1) % std::size(kSorts);
        selected_ = 0;
        filter();
        break;
    case Nav::Favorite:
        if (const Tile* tile = focused()) {
            if (favorite(*tile))
                std::erase(favorites_, tile->title);
            else
                favorites_.push_back(tile->title);
            filter();
        }
        break;
    case Nav::Alternate:
        command(run2_);
        break;
    default:
        break;
    }
}

void Page::describe(std::string text)
{
    if (isGrid()) {
        if (!tiles_.empty())
            tiles_.back().description = std::move(text);
    } else if (added_ < rows_.size()) {
        rows_[added_].description = std::move(text);
    }
}

void Page::decorate(std::string icon, std::string subtitle)
{
    icon_ = std::move(icon);
    subtitle_ = std::move(subtitle);
}

void Page::section(std::string title, std::string label)
{
    const auto found = std::ranges::find(sectionLabels_, title, &decltype(sectionLabels_)::value_type::first);
    if (found != sectionLabels_.end())
        found->second.push_back(std::move(label));
    else
        sectionLabels_.push_back({std::move(title), {std::move(label)}});
}

std::vector<Section> Page::sections() const
{
    std::vector<Section> found;
    std::vector<bool> taken(rows_.size());
    for (const auto& [title, labels] : sectionLabels_) {
        Section section{title, {}};
        for (const std::string& label : labels)
            for (std::size_t i = 0; i < rows_.size(); ++i)
                if (!taken[i] && rows_[i].label == label) {
                    taken[i] = true;
                    section.rows.push_back(i);
                }
        if (!section.rows.empty())
            found.push_back(std::move(section));
    }
    if (found.empty())
        return found;
    Section other{kOtherSection, {}};
    for (std::size_t i = 0; i < rows_.size(); ++i)
        if (!taken[i])
            other.rows.push_back(i);
    // A section the manifest itself titles "Other" takes them: two headings of one title would share focus and folding.
    if (const auto named = std::ranges::find(found, other.title, &Section::title); named != found.end())
        named->rows.insert(named->rows.end(), other.rows.begin(), other.rows.end());
    else if (!other.rows.empty())
        found.push_back(std::move(other));
    // Each section's rows by kind, in the order named within a kind (after the merge: "Other" sorted whole).
    for (Section& section : found)
        std::ranges::stable_sort(section.rows, {}, [&](std::size_t i) { return kindRank(rows_[i]); });
    return found;
}

std::vector<ListLine> Page::lines(std::span<const Section> sections) const
{
    std::vector<ListLine> shown;
    if (sections.empty()) {
        for (std::size_t i = 0; i < rows_.size(); ++i)
            shown.push_back({0, i});
        return shown;
    }
    for (std::size_t s = 0; s < sections.size(); ++s) {
        shown.push_back({s, kHeading});
        if (open(sections[s].title))
            for (const std::size_t row : sections[s].rows)
                shown.push_back({s, row});
    }
    return shown;
}

std::size_t Page::focus(std::span<const Section> sections, std::span<const ListLine> lines) const
{
    const auto first = [&](auto is) { return static_cast<std::size_t>(std::ranges::find_if(lines, is) - lines.begin()); };
    const auto holdsSelected = [&](const ListLine& line) {
        return line.row == kHeading && std::ranges::find(sections[line.section].rows, selected_) != sections[line.section].rows.end();
    };
    // The heading focused; else the selected row, also when that heading is gone (a page rebuilt without it, maybe
    // without sections); else, the row hidden in a closed section, its heading.
    std::size_t at = heading_.empty() ? lines.size() : first([&](const ListLine& line) {
        return line.row == kHeading && sections[line.section].title == heading_;
    });
    if (at == lines.size())
        at = first([&](const ListLine& line) { return line.row == selected_; });
    if (at == lines.size())
        at = first(holdsSelected);
    return at == lines.size() ? 0 : at;
}

bool Page::headingFocused() const
{
    const auto shown = sections();
    const auto list = lines(shown);
    return !list.empty() && list[focus(shown, list)].row == kHeading;
}

Menu::Menu(std::string title) : root_(std::move(title)), path_{&root_} {}

char Menu::play(std::string_view script)
{
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char letter = script[i];
        switch (letter) {
        case 'u': handle(Nav::Up); break;
        case 'd': handle(Nav::Down); break;
        case 'l': handle(Nav::Left); break;
        case 'r': handle(Nav::Right); break;
        case 's': handle(Nav::Select); break;
        case 'b': handle(Nav::Back); break;
        case 'x': toggleOpen(); break; // closes the menu: the game gets its input back
        case 'c': handle(Nav::Check); break;
        case 'n': handle(Nav::NextGroup); break;
        case 'p': handle(Nav::PrevGroup); break;
        case '+': handle(Nav::More); break;
        case '-': handle(Nav::Less); break;
        case 'e': handle(Nav::Erase); break;
        case 'a': handle(Nav::Alternate); break;
        case 'k': handle(Nav::Bind); break;
        case 'P': handle(Nav::Pin); break;
        case 'F': handle(Nav::Favorite); break;
        case 'S': handle(Nav::Sort); break;
        case '{': { // "{Page>Row}": straight to a row
            const std::size_t end = script.find('}', i + 1);
            if (end == std::string_view::npos || !go(script.substr(i + 1, end - i - 1)))
                return letter;
            i = end;
            break;
        }
        case '/': { // "/text/": typed text
            const std::size_t end = script.find('/', i + 1);
            if (end == std::string_view::npos)
                return letter;
            type(script.substr(i + 1, end - i - 1));
            i = end;
            break;
        }
        default: return letter;
        }
    }
    return '\0';
}

bool Menu::go(std::string_view path)
{
    if (!open_)
        toggleOpen();
    binding_ = editing_ = false;
    while (path_.size() > 1)
        handle(Nav::Back);
    // "Row=value" at the end: a choice set to that option, a switch to on or off, without stepping through them.
    std::string_view value;
    if (const std::size_t equal = path.rfind('='); equal != std::string_view::npos && path.find('>', equal) == std::string_view::npos) {
        value = path.substr(equal + 1);
        path = path.substr(0, equal);
    }
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = std::min(path.find('>', at), path.size());
        const std::string_view name = path.substr(at, end - at);
        Page& page = *path_.back();
        const auto row = std::ranges::find(page.rows_, name, &Row::label);
        if (row == page.rows_.end())
            return false;
        page.focusRow(static_cast<std::size_t>(row - page.rows_.begin()));
        reveal(page);
        if (end == path.size() && !value.empty()) {
            if (Choice* choice = std::get_if<Choice>(&row->kind)) {
                const auto option = std::ranges::find(choice->options, value);
                if (option == choice->options.end())
                    return false;
                *choice->index = static_cast<int>(option - choice->options.begin());
            } else if (Toggle* toggle = std::get_if<Toggle>(&row->kind); toggle && (value == "on" || value == "off")) {
                *toggle->value = value == "on";
            } else if (Factor* factor = std::get_if<Factor>(&row->kind); !factor || !giveSaved(*factor, value)) {
                return false;
            }
        }
        if (end < path.size()) { // a page on the way: opened as Enter opens it
            if (!std::holds_alternative<Link>(row->kind))
                return false;
            handle(Nav::Select);
        }
        at = end + 1;
    }
    return true;
}

void Menu::type(std::string_view text)
{
    Page& page = *path_.back();
    if (open_ && editing_ && page.selected_ < page.rows_.size()) {
        if (const Text* field = std::get_if<Text>(&page.rows_[page.selected_].kind); field && draft_.size() + text.size() <= field->max)
            draft_ += text;
        if (const auto typed = typedIn(page.rows_[page.selected_])) // a number: anything else typed is left out ("1,33x")
            for (const char c : text) {
                const bool sign = c == '-' && draft_.empty() && typed->least < 0;
                if ((sign || std::string_view("0123456789.,").contains(c)) && draft_.size() < kNumberLength)
                    draft_ += c;
            }
        return;
    }
    if (open_ && page.isCanvas()) {
        canvasTyped_ += text;
        return;
    }
    if (!open_ || !page.isGrid() || text.empty())
        return;
    page.search_ += text;
    page.selected_ = 0;
    page.filter();
}

void Menu::click(Spot spot, std::size_t index, bool alternate)
{
    if (!open_)
        return;
    binding_ = false;
    editing_ = false; // a click elsewhere gives up the typing
    Page& page = *path_.back();
    switch (spot) {
    case Spot::Close:
        open_ = false;
        break;
    case Spot::Section:
        if (index < root_.rows_.size()) {
            path_.resize(1);
            root_.selected_ = index;
            handle(Nav::Select);
        }
        break;
    case Spot::Shortcut:
        // Its cap: a click waits for its key, a right click takes it away (rows that may have one only).
        if (!page.isGrid() && index < page.rows_.size()) {
            page.focusRow(index);
            if (alternate)
                page.rows_[index].shortcut = 0;
            else
                startBinding();
        }
        break;
    case Spot::StepBack:
    case Spot::StepOn:
        if (!page.isGrid() && index < page.rows_.size()) {
            page.focusRow(index);
            handle(spot == Spot::StepBack || alternate ? Nav::Left : Nav::Right);
        }
        break;
    case Spot::Row:
        if (!page.isGrid() && index < page.rows_.size()) {
            page.focusRow(index);
            const Row& row = page.rows_[index];
            // A right click steps back (stepsBack). A left click steps a slider on, and is Enter on any other row: it takes
            // a choice round (Right stops at its last option), types a multiplier's number (its arrows step: StepBack,
            // StepOn).
            if (alternate && stepsBack(row))
                handle(Nav::Left);
            else if (std::holds_alternative<Slider>(row.kind))
                handle(Nav::Right);
            else
                handle(Nav::Select);
        }
        break;
    case Spot::Heading:
        // A section's heading: focused, then opened or closed as Enter does.
        if (const auto sections = page.sections(); index < sections.size()) {
            page.heading_ = sections[index].title;
            fold(page, page.heading_, !page.open(page.heading_));
        }
        break;
    case Spot::Group:
        if (page.isGrid() && index < page.groups_.size()) {
            page.group_ = index;
            page.selected_ = 0;
            page.filter();
        }
        break;
    case Spot::Tile:
        if (page.isGrid() && index < page.visible_.size()) {
            page.selected_ = index;
            if (!alternate)
                page.handleGrid(Nav::Check);
        }
        break;
    case Spot::Quantity:
        if (page.isGrid() && index < std::size(kQuantities))
            page.quantity_ = index;
        break;
    case Spot::Command:
        if (page.isGrid())
            handle(index == 1 ? Nav::Alternate : Nav::Select);
        break;
    }
}

void Menu::refill()
{
    if (!open_)
        return;
    Page& page = *path_.back();
    if (page.isGrid()) {
        page.rebuild(true);
    } else if (page.fill_ && !editing_ && !binding_) { // values that change in the game (a level), on the same row
        page.rebuildOnRow();
    }
}

// Waiting for a shortcut key: Back gives up, Delete (a grid's second command elsewhere) takes the shortcut away.
void Menu::handleBinding(Nav nav)
{
    if (nav == Nav::Back || nav == Nav::Erase || nav == Nav::Alternate) {
        binding_ = false;
        Page& page = *path_.back();
        if (nav == Nav::Alternate && page.selected_ < page.rows_.size())
            page.rows_[page.selected_].shortcut = 0;
    }
}

// Typing in a text row: Enter keeps, Esc gives up, Backspace erases, Space types a space; the rest waits.
void Menu::handleTyping(Nav nav)
{
    Page& page = *path_.back();
    Row* const row = page.selected_ < page.rows_.size() ? &page.rows_[page.selected_] : nullptr;
    Text* field = row ? std::get_if<Text>(&row->kind) : nullptr;
    const auto number = row ? typedIn(*row) : std::nullopt;
    if ((!field && !number) || nav == Nav::Back) {
        editing_ = false;
    } else if (nav == Nav::Erase) {
        eraseLastCharacter(draft_);
    } else if (number) {
        if (nav == Nav::Select) {
            editing_ = false;
            giveTyped(*row, *number, draft_);
        }
    } else if (nav == Nav::Check) {
        if (draft_.size() < field->max)
            draft_ += ' ';
    } else if (nav == Nav::Select) {
        editing_ = false;
        field->set(std::move(draft_));
        draft_.clear();
        if (page.fill_ && !page.isGrid()) // what a rebuilt page shows may follow the text
            page.rebuildOnRow();
    }
}

// Acts on the row selected on `page`, a list page: Left and Right change a value, Enter switches, runs, types (a text, a
// slider's or a multiplier's number: from nothing, as it replaces the one there) or opens.
void Menu::activate(Page& page, Nav nav)
{
    if (unavailable(page.rows_[page.selected_].label) && !std::holds_alternative<Link>(page.rows_[page.selected_].kind))
        return;
    const int direction = nav == Nav::Left ? -1 : 1;
    const bool action = std::holds_alternative<Action>(page.rows_[page.selected_].kind);
    const auto startNumber = [&] {
        editing_ = true;
        draft_.clear();
    };
    std::visit(Overloaded{
        [&](Toggle& toggle) {
            if (nav == Nav::Select)
                *toggle.value = !*toggle.value;
        },
        [&](Slider& slider) {
            if (nav != Nav::Select)
                *slider.value = std::clamp(*slider.value + direction * slider.step, slider.min, slider.max);
            else
                startNumber();
        },
        [&](Factor& factor) {
            if (nav != Nav::Select)
                *factor.value = stepFrom(factor, direction);
            else
                startNumber();
        },
        [&](Choice& choice) {
            // Left and Right stop at the ends, as a slider's do (a held key does not jump from the least to the most);
            // Enter goes round, through every option.
            const int size = static_cast<int>(choice.options.size());
            if (size > 0)
                *choice.index = nav == Nav::Select ? (*choice.index + 1) % size : std::clamp(*choice.index + direction, 0, size - 1);
        },
        [&](Action& action) {
            // shortcut: action runs on the calling thread, route it through the game tick queue in phase 4.
            if (nav == Nav::Select)
                action.run();
        },
        [](Info&) {},
        [&](Text& field) {
            if (nav == Nav::Select) {
                editing_ = true;
                draft_ = field.get();
            }
        },
        [&](Link& link) {
            // Right opens a page too: from the sections on the left to the page in the middle.
            if (nav != Nav::Select && nav != Nav::Right)
                return;
            Page& next = *link.page;
            next.rebuild(false);
            // A page in sections whose focus never moved: on its first line, not on its first row wherever it is shown.
            if (const auto sections = next.sections(); !sections.empty() && next.selected_ == 0 && next.heading_.empty())
                next.heading_ = sections.front().title;
            path_.push_back(&next);
        },
    }, page.rows_[page.selected_].kind);
    // An action may change what a page rebuilt on opening lists ("Forget every saved position"): built again at once,
    // on the same row. After the visit, which held a reference to the row.
    if (nav == Nav::Select && action && page.fill_ && !page.isGrid() && path_.back() == &page)
        page.rebuildOnRow();
}

// Opens or closes a section of `page`; opening one closes the others when the player wants one open at a time.
void Menu::fold(Page& page, const std::string& section, bool open)
{
    std::erase(page.closed_, section);
    if (!open) {
        page.closed_.push_back(section);
        return;
    }
    if (oneSectionOpen_)
        for (const Section& other : page.sections())
            if (other.title != section && page.open(other.title))
                page.closed_.push_back(other.title);
}

// The selected row of `page` shown: its section opened if it was closed.
void Menu::reveal(Page& page)
{
    for (const Section& section : page.sections())
        if (!page.open(section.title) && std::ranges::find(section.rows, page.selected_) != section.rows.end())
            fold(page, section.title, true);
}

// Up and Down through what the list shows (the rows of closed sections skipped); on a heading, Enter opens or closes
// its section, Right opens it, Left closes it; Left on a row that does not use it (stepsBack) closes the row's section, the
// focus on its heading. True when done here, false for the row to act on.
bool Menu::handleSections(Page& page, Nav nav)
{
    const auto sections = page.sections();
    const auto lines = page.lines(sections);
    const std::size_t at = page.focus(sections, lines);
    if (nav == Nav::Up || nav == Nav::Down) {
        const ListLine& next = lines[(at + (nav == Nav::Up ? lines.size() - 1 : 1)) % lines.size()];
        if (next.row == kHeading)
            page.heading_ = sections[next.section].title;
        else
            page.focusRow(next.row);
        return true;
    }
    if (sections.empty())
        return false;
    const std::string& title = sections[lines[at].section].title;
    if (lines[at].row == kHeading) {
        page.heading_ = title; // also when it had the focus for a row hidden under it
        if (nav == Nav::Select || nav == Nav::Right || nav == Nav::Left)
            fold(page, title, nav == Nav::Select ? !page.open(title) : nav == Nav::Right);
        return true;
    }
    if (nav != Nav::Left || stepsBack(page.rows_[lines[at].row]))
        return false;
    fold(page, title, false);
    page.heading_ = title;
    return true;
}

// Whether the page shown is rebuilt on opening, or made by one that is: its rows come and go, so nothing is kept on them.
bool Menu::insideFill() const
{
    return std::ranges::any_of(path_, [](const Page* page) { return static_cast<bool>(page->fill_); });
}

// P: the selected row pinned to the bar shown over the game, or unpinned; kMaxPinned at most, never a page's entry, never
// a row of a page rebuilt on opening (it comes and goes).
void Menu::togglePin()
{
    Page& page = *path_.back();
    if (page.isGrid() || insideFill() || page.selected_ >= page.rows_.size() || page.headingFocused())
        return;
    Row& row = page.rows_[page.selected_];
    if (!std::holds_alternative<Link>(row.kind) && (row.pinned || pinned().size() < kMaxPinned))
        row.pinned = !row.pinned;
}

// K: waiting for the key that will switch or run the selected row, or keep its text again (available rows only).
bool Menu::bindable(const Row& row) const { return !insideFill() && !unavailable(row.label) && takesShortcut(row); }

void Menu::startBinding()
{
    const Page& page = *path_.back();
    if (page.isGrid() || page.selected_ >= page.rows_.size() || page.headingFocused())
        return;
    binding_ = bindable(page.rows_[page.selected_]);
}

void Menu::handle(Nav nav)
{
    if (!open_)
        return;
    if (binding_) {
        handleBinding(nav);
        return;
    }
    if (editing_) {
        handleTyping(nav);
        return;
    }
    if (nav == Nav::Pin) {
        togglePin();
        return;
    }
    if (nav == Nav::Bind) {
        startBinding();
        return;
    }

    Page& shown = *path_.back();
    // In a grid, Back and Erase work on the search first: Back clears it, Erase drops its last letter.
    if (shown.isGrid() && (nav == Nav::Back || nav == Nav::Erase) && !shown.search_.empty()) {
        if (nav == Nav::Back)
            shown.search_.clear();
        else
            eraseLastCharacter(shown.search_);
        shown.selected_ = 0;
        shown.filter();
        return;
    }
    // On a drawing page Backspace is its own (a search typed there); Esc leaves it.
    if (nav == Nav::Erase && shown.isCanvas()) {
        if (shown.canvasNav_)
            shown.canvasNav_(nav);
        return;
    }
    if (nav == Nav::Erase)
        nav = Nav::Back;

    if (nav == Nav::Back) {
        if (path_.size() > 1) {
            path_.pop_back();
            // Back to a page rebuilt on opening: rebuilt now, so that it shows what the page left changed (a name).
            if (Page& back = *path_.back(); back.fill_ && !back.isGrid())
                back.rebuildOnRow();
        } else {
            open_ = false;
        }
        return;
    }

    Page& page = *path_.back();
    if (page.isCanvas()) { // every key but Back (above) goes to the drawing: it moves, zooms, picks
        if (page.canvasNav_)
            page.canvasNav_(nav);
        return;
    }
    if (page.isGrid()) {
        if ((nav == Nav::Select && unavailable(page.verb_)) || (nav == Nav::Alternate && unavailable(page.verb2_)))
            return;
        page.handleGrid(nav, gridColumns());
        return;
    }
    if (nav != Nav::Up && nav != Nav::Down && nav != Nav::Left && nav != Nav::Right && nav != Nav::Select)
        return;
    const std::size_t count = page.rows_.size();
    if (count == 0)
        return;

    if (handleSections(page, nav))
        return;
    activate(page, nav);
}

namespace {

// Each page reachable through links, with its path ("Player", "Player/Gear"); the root has none.
template <class P, class F>
void eachPage(P& page, const std::string& path, F each)
{
    each(page, path);
    for (auto& row : page.rows())
        if (const Link* link = std::get_if<Link>(&row.kind))
            eachPage(*link->page, path.empty() ? link->page->title() : path + "/" + link->page->title(), each);
}

// Titles in one setting's value, between kTitleSeparator (a grid's favorites, a page's closed sections), and back. One that
// holds the separator or a line break is not kept: it would spoil the others.
std::string joinedTitles(const std::vector<std::string>& titles)
{
    std::string text;
    for (const std::string& title : titles) {
        if (title.contains(kTitleSeparator) || title.contains('\n') || title.contains('\r'))
            continue;
        text += text.empty() ? std::string_view{} : kTitleSeparator;
        text += title;
    }
    return text;
}

std::vector<std::string> splitTitles(const std::string& text)
{
    std::vector<std::string> titles;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find(kTitleSeparator, start), text.size());
        if (end > start)
            titles.push_back(text.substr(start, end - start));
        start = end + kTitleSeparator.size();
    }
    return titles;
}

// A page's closed sections, under "<path>/#closed".
constexpr std::string_view kClosedKey = "/#closed";
// What a row keeps beside its value, each under "<path>/<label>" and one of these.
constexpr std::string_view kShortcutKey = "#shortcut", kPinnedKey = "#pinned", kOwnKey = "#own";

// The row a kept line's key is for: without those (a label may hold a # of its own).
std::string_view rowKey(std::string_view key)
{
    for (const std::string_view part : {kShortcutKey, kPinnedKey, kOwnKey})
        if (key.ends_with(part))
            return key.substr(0, key.size() - part.size());
    return key;
}

} // namespace

// A grid's settings as lines "<path>/#<setting>\t<value>": its quantity, favorites, order and recent items.
void Menu::gridSettings(const Page& page, const std::string& path, std::vector<std::string>& lines)
{
    lines.push_back(std::format("{}/#quantity\t{}", path, page.quantity()));
    if (!page.favorites_.empty())
        lines.push_back(path + "/#favorites\t" + joinedTitles(page.favorites_));
    if (page.sort_ != 0)
        lines.push_back(path + "/#sort\t" + kSorts[page.sort_]);
    if (!page.recent_.empty())
        lines.push_back(path + "/#recent\t" + joinedTitles(page.recent_));
}

// A row's settings under `key`: its shortcut, its pin, its value (switches, sliders, choices and multipliers only) and the
// multipliers the player typed.
void Menu::rowSettings(const Row& row, const std::string& key, std::vector<std::string>& lines)
{
    if (const std::string name = shortcutName(row.shortcut); !name.empty())
        lines.push_back(key + std::string(kShortcutKey) + "\t" + name);
    if (row.pinned)
        lines.push_back(key + std::string(kPinnedKey) + "\ton");
    std::visit(Overloaded{
        [&](const Toggle& toggle) { lines.push_back(key + "\t" + (*toggle.value ? "on" : "off")); },
        [&](const Slider& slider) { lines.push_back(std::format("{}\t{}", key, *slider.value)); },
        [&](const Choice& choice) {
            if (*choice.index >= 0 && *choice.index < static_cast<int>(choice.options.size()))
                lines.push_back(key + "\t" + choice.options[static_cast<std::size_t>(*choice.index)]);
        },
        [&](const Factor& factor) { // as the choices of factors it took over; the player's own numbers, chosen or not
            lines.push_back(key + "\t" + syntax::factorName(*factor.value));
            std::string own;
            for (const float number : factor.own)
                own += (own.empty() ? "" : " ") + syntax::factorName(number);
            if (!own.empty())
                lines.push_back(key + std::string(kOwnKey) + "\t" + own);
        },
        [](const auto&) {},
    }, row.kind);
}

std::string Menu::settings(std::string_view kept) const
{
    std::vector<std::string> lines;
    std::unordered_set<std::string> owned; // the rows' keys and the grids' "path/#": what this session writes itself
    eachPage(root_, "", [&](const Page& page, const std::string& path) {
        if (page.isGrid()) {
            owned.insert(path + "/#");
            gridSettings(page, path, lines);
            return;
        }
        // The sections closed: the player's, on a page rebuilt on opening too (its sections known once it was opened).
        if (!page.sectionLabels_.empty()) {
            owned.insert(path + "/#");
            if (!page.closed_.empty())
                lines.push_back(path + std::string(kClosedKey) + "\t" + joinedTitles(page.closed_));
        }
        if (page.fill_)
            return; // rebuilt on opening: what it shows is the module's, not a setting
        for (const Row& row : page.rows()) {
            const std::string key = (path.empty() ? "" : path + "/") + row.label;
            owned.insert(key);
            rowSettings(row, key, lines);
        }
    });
    for (std::size_t start = 0; start < kept.size();) {
        const std::size_t end = std::min(kept.find('\n', start), kept.size());
        std::string_view line = kept.substr(start, end - start);
        start = end + 1;
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        const std::size_t tab = line.find('\t');
        if (tab == std::string_view::npos)
            continue;
        const std::string_view key = line.substr(0, tab);
        const std::size_t grid = key.find("/#");
        const std::string_view base = grid != std::string_view::npos ? key.substr(0, grid + 2) : rowKey(key);
        if (!owned.contains(std::string(base)))
            lines.emplace_back(line);
    }
    std::ranges::sort(lines);
    std::string text;
    for (const std::string& line : lines)
        text += line + "\n";
    return text;
}

// A grid's settings: its order, favorites, recent items and quantity. How many were put back.
int Menu::applyGridSettings(Page& page, const std::string& path, const std::unordered_map<std::string, std::string>& wanted)
{
    int applied = 0;
    if (const auto found = wanted.find(path + "/#sort"); found != wanted.end())
        for (std::size_t i = 0; i < std::size(kSorts); ++i)
            if (found->second == kSorts[i]) {
                page.sort_ = i;
                ++applied;
            }
    if (const auto found = wanted.find(path + "/#favorites"); found != wanted.end()) {
        page.favorites_ = splitTitles(found->second);
        ++applied;
    }
    if (const auto found = wanted.find(path + "/#recent"); found != wanted.end()) {
        page.recent_ = splitTitles(found->second);
        if (page.recent_.size() > kKeptRecent)
            page.recent_.resize(kKeptRecent);
        ++applied;
    }
    if (const auto found = wanted.find(path + "/#quantity"); found != wanted.end())
        for (std::size_t i = 0; i < std::size(kQuantities); ++i)
            if (std::to_string(kQuantities[i]) == found->second) {
                page.quantity_ = i;
                ++applied;
            }
    return applied;
}

// A row's settings, under `key` ("Player/Infinite Health"): its shortcut, its pin, its value. How many were put back.
int Menu::applyRowSettings(Row& row, const std::string& key, const std::unordered_map<std::string, std::string>& wanted)
{
    int applied = 0;
    if (const auto shortcut = wanted.find(key + std::string(kShortcutKey)); shortcut != wanted.end() && takesShortcut(row)) {
        if (const Shortcut code = shortcutNamed(shortcut->second)) {
            row.shortcut = code;
            ++applied;
        }
    }
    if (const auto pin = wanted.find(key + std::string(kPinnedKey)); pin != wanted.end() && pin->second == "on" &&
        !std::holds_alternative<Link>(row.kind) && !row.pinned) {
        row.pinned = true;
        ++applied;
    }
    if (const auto own = wanted.find(key + std::string(kOwnKey)); own != wanted.end())
        if (Factor* factor = std::get_if<Factor>(&row.kind))
            for (const auto word : std::views::split(own->second, ' '))
                if (const auto number = numberOf(std::string_view(word))) {
                    keepOwn(*factor, *number); // the one chosen is read next
                    ++applied;
                }
    const auto found = wanted.find(key);
    if (found == wanted.end())
        return applied;
    const std::string& value = found->second;
    std::visit(Overloaded{
        [&](Toggle& toggle) {
            if (value == "on" || value == "off") {
                *toggle.value = value == "on";
                ++applied;
            }
        },
        [&](Slider& slider) {
            float number = 0;
            if (readNumber(value, number) && !std::isnan(number)) { // nan would pass through the clamp
                *slider.value = std::clamp(number, slider.min, slider.max);
                ++applied;
            }
        },
        [&](Choice& choice) {
            if (const auto option = std::ranges::find(choice.options, value); option != choice.options.end()) {
                *choice.index = static_cast<int>(option - choice.options.begin());
                ++applied;
            }
        },
        [&](Factor& factor) { applied += giveSaved(factor, value); },
        [](auto&) {},
    }, row.kind);
    return applied;
}

std::string Menu::renamedSettings(std::string_view text) const
{
    // Old and new, 2026-12-30: one name for one option in every game.
    static constexpr std::pair<std::string_view, std::string_view> kRenamed[] = {
        {"Damage multiplier", "Damage dealt"},
        {"Infinite ammunition", "Infinite ammo"},
        {"Learn every crafting recipe", "Learn every recipe"},
        {"Travel from anywhere", "Fast travel from anywhere"},
        {"Potion duration", "Consumable effects duration"},
        {"No debuffs", "Immune to status effects"},
        {"Stealth", "Invisibility"},
        {"Invisible", "Invisibility"},
        {"Skip intro logos", "Skip the start screens"},
    };
    // A row that went to another page, 2026-12-30: whole keys.
    static constexpr std::pair<std::string_view, std::string_view> kMoved[] = {{"Player/Auto loot", "Auto loot/Auto loot"}};
    std::unordered_set<std::string> rows; // by their keys
    eachPage(root_, "", [&](const Page& page, const std::string& path) {
        if (!page.isGrid() && !page.fill_)
            for (const Row& row : page.rows())
                rows.insert((path.empty() ? "" : path + "/") + row.label);
    });
    const auto keyOf = [](std::string_view line) { return line.substr(0, line.find('\t')); };
    // The key under its new name; the same when it has none here.
    const auto renamed = [&](std::string_view key) {
        const std::string_view base = rowKey(key);
        if (!rows.contains(std::string(base))) {
            for (const auto& [old, now] : kMoved)
                if (base == old && rows.contains(std::string(now)))
                    return std::string(now).append(key.substr(base.size()));
            for (const auto& [old, now] : kRenamed)
                if (base.ends_with(old) && (base.size() == old.size() || base[base.size() - old.size() - 1] == '/'))
                    if (const std::string row = std::string(base.substr(0, base.size() - old.size())).append(now); rows.contains(row))
                        return row + std::string(key.substr(base.size()));
        }
        return std::string(key);
    };
    std::vector<std::string_view> lines;
    std::unordered_set<std::string_view> kept;
    for (const auto part : std::views::split(text, '\n'))
        if (const std::string_view line(part); !line.empty()) {
            lines.push_back(line);
            kept.insert(keyOf(line));
        }
    std::string out;
    for (const std::string_view line : lines) {
        const std::string_view key = keyOf(line);
        const std::string now = renamed(key);
        if (now != key && kept.contains(now))
            continue; // chosen under the new name since
        out += now;
        out += line.substr(key.size());
        out += '\n';
    }
    return out;
}

int Menu::applySettings(std::string_view text)
{
    std::unordered_map<std::string, std::string> wanted;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view line = text.substr(start, end - start);
        if (line.ends_with('\r')) // edited in Notepad
            line.remove_suffix(1);
        if (const std::size_t tab = line.find('\t'); tab != std::string_view::npos)
            wanted[std::string(line.substr(0, tab))] = std::string(line.substr(tab + 1));
        start = end + 1;
    }
    int applied = 0;
    eachPage(root_, "", [&](Page& page, const std::string& path) {
        if (page.isGrid()) {
            applied += applyGridSettings(page, path, wanted);
            return;
        }
        if (const auto closed = wanted.find(path + std::string(kClosedKey)); closed != wanted.end()) {
            page.closed_ = splitTitles(closed->second);
            ++applied;
        }
        if (page.fill_)
            return;
        for (Row& row : page.rows_)
            applied += applyRowSettings(row, (path.empty() ? "" : path + "/") + row.label, wanted);
    });
    return applied;
}

std::optional<Nav> Repeater::update(std::optional<Nav> held, double now)
{
    constexpr double kFirstDelay = 0.35;
    constexpr double kInterval = 0.08;

    if (held != held_) {
        held_ = held;
        next_ = now + kFirstDelay;
        return held;
    }
    const bool repeats = held && (*held == Nav::Up || *held == Nav::Down || *held == Nav::Left || *held == Nav::Right ||
                                  *held == Nav::More || *held == Nav::Less);
    if (repeats && now >= next_) {
        next_ = now + kInterval;
        return held;
    }
    return std::nullopt;
}

std::size_t gridColumns(float zoom)
{
    return static_cast<std::size_t>(std::max(2.0f, std::floor(static_cast<float>(kGridColumns) / zoom + 0.25f)));
}

float Menu::zoom() const
{
    return kTextSizes[static_cast<std::size_t>(std::clamp(textSize_, 0, static_cast<int>(kTextSizes.size()) - 1))];
}

Frame frameFor(float screenWidth, float screenHeight, float zoom)
{
    // Drawn for 1080 pixels of height, at most 1.55 times as wide as high (wider, the rows' cards would only grow
    // longer, with nothing more in them): the scale is the one at which that shape fills the screen's height, or its
    // width on a narrower screen (4:3), less a 24-pixel margin; centered.
    const float scale = std::min(screenHeight / kDesignHeight, screenWidth / (kDesignHeight * kFrameAspect));
    const float margin = kFrameMargin * scale;
    const float height = kDesignHeight * scale - margin * 2.0f, width = height * kFrameAspect;
    return {
        .x = (screenWidth - width) / 2.0f,
        .y = (screenHeight - height) / 2.0f,
        .width = width,
        .height = height,
        .scale = scale * zoom,
    };
}

std::size_t firstVisible(std::size_t selected, std::size_t count, std::size_t capacity)
{
    if (count <= capacity)
        return 0;
    const std::size_t half = capacity / 2;
    return std::min(selected > half ? selected - half : 0, count - capacity);
}

std::string displayName(std::string_view name)
{
    const auto upper = [](char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; };
    const auto lower = [](char c) { return std::islower(static_cast<unsigned char>(c)) != 0; };
    std::vector<std::string> words(1);
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (c == '_' || c == ' ') {
            if (!words.back().empty())
                words.emplace_back();
            continue;
        }
        // A capital starts a word after a small letter ("craftingI"), or ends an acronym before a small letter ("NPCItems").
        const bool starts = !words.back().empty() && upper(c) &&
                            (lower(name[i - 1]) || (i + 1 < name.size() && lower(name[i + 1]) && upper(name[i - 1])));
        if (starts)
            words.emplace_back();
        words.back() += c;
    }
    std::string text;
    for (std::string& word : words) {
        if (word.empty())
            continue;
        const bool acronym = word.size() > 1 && std::ranges::none_of(word, lower);
        if (!text.empty() && !acronym)
            word[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(word[0])));
        else if (text.empty())
            word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
        text += (text.empty() ? "" : " ") + word;
    }
    return text;
}

namespace {

Shortcut g_reserved = 0; // reserveShortcut's

// A shortcut's name in one spelling: lower case, the modifiers in the order shortcutName writes them.
std::string canonical(std::string_view name)
{
    const auto trimmed = [](std::string_view text) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
            text.remove_prefix(1);
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
            text.remove_suffix(1);
        return lowered(text);
    };
    bool ctrl = false, shift = false, alt = false;
    // Modifiers lead, each before a '+'; what follows the last is the key ("Num +" keeps its own).
    for (std::size_t plus = name.find('+'); plus != std::string_view::npos; plus = name.find('+')) {
        const std::string part = trimmed(name.substr(0, plus));
        if (part == "ctrl" || part == "control")
            ctrl = true;
        else if (part == "shift")
            shift = true;
        else if (part == "alt")
            alt = true;
        else
            break;
        name.remove_prefix(plus + 1);
    }
    return std::string(ctrl ? "ctrl+" : "") + (shift ? "shift+" : "") + (alt ? "alt+" : "") + trimmed(name);
}

} // namespace

void reserveShortcut(Shortcut shortcut)
{
    g_reserved = shortcut;
}

std::string shortcutName(Shortcut shortcut)
{
    const int key = shortcut & 0xFF;
    if (shortcut == g_reserved)
        return {};
    const int modifiers = shortcut & (kCtrl | kShift | kAlt);
    // The menu's own keys, which binding would also act on: K binds, P pins, Ctrl+F favorites, Ctrl+S sorts.
    if (((key == 'K' || key == 'P') && !modifiers) || ((key == 'F' || key == 'S') && modifiers == kCtrl))
        return {};
    std::string name;
    if (key >= '0' && key <= '9')
        name = std::string(1, static_cast<char>(key));
    else if (key >= 'A' && key <= 'Z')
        name = std::string(1, static_cast<char>(key));
    else if (key >= 0x60 && key <= 0x69) // numeric keypad digits
        name = std::format("Num {}", key - 0x60);
    else if (key >= 0x70 && key <= 0x87)
        name = std::format("F{}", key - 0x6F);
    else
        switch (key) {
        case 0x6A: name = "Num *"; break;
        case 0x6B: name = "Num +"; break;
        case 0x6D: name = "Num -"; break;
        case 0x6E: name = "Num ."; break;
        case 0x6F: name = "Num /"; break;
        case 0x21: name = "Page Up"; break;
        case 0x22: name = "Page Down"; break;
        case 0x23: name = "End"; break;
        case 0x24: name = "Home"; break;
        default: return {};
        }
    return std::string(shortcut & kCtrl ? "Ctrl+" : "") + (shortcut & kShift ? "Shift+" : "") + (shortcut & kAlt ? "Alt+" : "") + name;
}

Shortcut shortcutNamed(std::string_view name)
{
    const std::string wanted = canonical(name);
    for (Shortcut code = 1; code < 0x800; ++code)
        if (const std::string known = (code & 0xFF) ? shortcutName(code) : ""; !known.empty() && canonical(known) == wanted)
            return code;
    return 0;
}

std::vector<const Row*> Menu::pinned() const
{
    std::vector<const Row*> rows;
    eachPage(root_, "", [&](const Page& page, const std::string&) {
        if (!page.fill_)
            for (const Row& row : page.rows())
                if (row.pinned && rows.size() < kMaxPinned)
                    rows.push_back(&row);
    });
    return rows;
}

// While binding: `shortcut` taken from any row that had it (one row per key) and given to the selected row.
std::string Menu::assignShortcut(Shortcut shortcut)
{
    binding_ = false;
    Page& page = *path_.back();
    Row* target = page.selected_ < page.rows_.size() ? &page.rows_[page.selected_] : nullptr;
    std::string moved;
    eachPage(root_, "", [&](Page& each, const std::string&) {
        for (Row& row : each.rows_)
            if (row.shortcut == shortcut && &row != target) {
                row.shortcut = 0;
                moved = trf("{} moved from {}", shortcutName(shortcut), tr(row.label.c_str()));
            }
    });
    if (target)
        target->shortcut = shortcut;
    return moved;
}

std::vector<Menu::GivenShortcut> Menu::shortcuts() const
{
    std::vector<GivenShortcut> given;
    eachPage(root_, "", [&](const Page& page, const std::string& path) {
        for (const Row& row : page.rows())
            if (row.shortcut)
                given.push_back({path, row.label, row.shortcut});
    });
    return given;
}

std::size_t Menu::clearShortcuts()
{
    std::size_t cleared = 0;
    eachPage(root_, "", [&](Page& page, const std::string&) {
        for (Row& row : page.rows_)
            if (row.shortcut) {
                row.shortcut = 0;
                ++cleared;
            }
    });
    return cleared;
}

// Menu closed: the row bound to `shortcut` switched or run; what was done, for the banner, or "".
std::string Menu::runShortcut(Shortcut shortcut)
{
    std::string done;
    eachPage(root_, "", [&](Page& page, const std::string&) {
        if (page.fill_ || !done.empty())
            return; // rows of a page rebuilt on opening come and go: no shortcuts there
        for (Row& row : page.rows_) {
            if (row.shortcut != shortcut || unavailable(row.label))
                continue;
            if (Toggle* toggle = std::get_if<Toggle>(&row.kind)) {
                *toggle->value = !*toggle->value;
                done = std::format("{}: {}", tr(row.label.c_str()), tr(*toggle->value ? "ON" : "OFF"));
            } else if (Choice* choice = std::get_if<Choice>(&row.kind)) { // of two options: the other one
                *choice->index = *choice->index ? 0 : 1;
                done = std::format("{}: {}", tr(row.label.c_str()), tr(choice->options[static_cast<std::size_t>(*choice->index)].c_str()));
            } else if (Action* action = std::get_if<Action>(&row.kind)) {
                action->run();
                done = tr(row.label.c_str());
            } else if (Text* field = std::get_if<Text>(&row.kind)) { // its text kept again, as typed: an amount added
                const std::string text = field->get();
                field->set(text);
                done = std::format("{}: {}", tr(row.label.c_str()), text);
            }
            return;
        }
    });
    return done;
}

std::string Menu::press(Shortcut shortcut)
{
    if (shortcutName(shortcut).empty())
        return {};
    if (!open_)
        return runShortcut(shortcut);
    if (binding_)
        return assignShortcut(shortcut);
    return {};
}

} // namespace xm
