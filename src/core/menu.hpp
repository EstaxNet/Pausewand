// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

// Menu core: no dependency on Windows or ImGui, testable without a game.
namespace xm {

enum class Nav {
    Up, Down, Left, Right, Select, Back,
    // Item grids: check the focused tile, change group, change quantity, erase the search's last letter
    // (Back where there is nothing to erase).
    Check, NextGroup, PrevGroup, More, Less, Erase,
    Alternate, // a grid's second command (Delete)
    Bind,      // gives the focused switch or action a shortcut: the next shortcut key pressed (K)
    Pin,       // pins or unpins the focused row to the in-game bar (P)
    Favorite,  // marks or unmarks the focused tile of a grid as a favorite (Ctrl+F)
    Sort,      // the next order of a grid's tiles (Ctrl+S)
};

// A shortcut: a Windows virtual key code (bindable ones only), plus kCtrl, kShift, kAlt.
using Shortcut = std::uint16_t;
inline constexpr Shortcut kCtrl = 0x100, kShift = 0x200, kAlt = 0x400;
// "Ctrl+F5", "Num 1"; empty for 0 or a key that cannot be a shortcut (the menu's own keys, layout-dependent ones).
std::string shortcutName(Shortcut shortcut);
// The shortcut a name gives, or 0: any case, the modifiers in any order ("ctrl+f8", "Shift+Ctrl+F8").
Shortcut shortcutNamed(std::string_view name);
// The key that opens the menu in place of Insert (Pausewand.ini): no row may have it as a shortcut. Before any menu.
void reserveShortcut(Shortcut shortcut);

class Page;

struct Toggle { bool* value; };
struct Slider { float* value; float min; float max; float step; };
struct Choice { int* index; std::vector<std::string> options; };
// A multiplier: Left and Right go through its steps, Enter types any number between the least and the most of them. The last
// ones typed (`own`, the latest last) are steps too, in their place among the others.
struct Factor { float* value; std::vector<float> steps; std::vector<float> own; };
struct Action { std::function<void()> run; };
// Text the player types: Enter starts, Enter keeps, Esc cancels. `max` in bytes of UTF-8.
struct Text { std::function<std::string()> get; std::function<void(std::string)> set; std::size_t max; };
// A value read from the game (a level), shown as it is when drawn; nothing to act on.
struct Info { std::function<std::string()> get; };
struct Link { std::unique_ptr<Page> page; };

struct Row {
    std::string label;
    std::variant<Toggle, Slider, Choice, Factor, Action, Link, Text, Info> kind;
    std::string description; // what it does, shown under the label and in its detail; may be empty
    Shortcut shortcut = 0;   // switches or runs it with the menu closed (switches, choices of two, actions, texts: kept again as they are)
    bool pinned = false;     // shown in the bar drawn over the game while the menu is closed
};

// The least and the most a number typed in the row may be, as shown ("×1", "×10"); none on a row that takes no number.
std::optional<std::pair<std::string, std::string>> typedBounds(const Row& row);

inline constexpr std::size_t kMaxPinned = 4;

// What a click lands on: the view lists where each is drawn, the menu does what it means.
// (Section: one of the home page's rows on the left; Heading: a list page's section heading.)
// StepBack, StepOn: the arrows on either side of a multiplier's value.
enum class Spot { Close, Section, Row, Group, Tile, Quantity, Command, Shortcut, Heading, StepBack, StepOn };

struct Hotspot {
    float x0, y0, x1, y1;
    Spot spot;
    std::size_t index = 0; // section, row, group, tile (position in visible()), quantity, command (0 Enter, 1 Delete),
                           // the row whose shortcut cap or arrow it is, or a heading's section (in Page::sections())
};

// An item in a grid page: what it shows, and the group it is filed under.
struct Tile {
    std::string title;
    std::string group; // "Potions"; tiles of a group need not be next to each other
    std::string note;  // "x 5"
    std::string badge; // "QUEST"
    bool locked = false; // shown, never checked nor acted on
    void* image = nullptr; // the game's Direct3D texture for its picture, or null
    std::string description; // the game's own text for it, shown in the side panel and on hover; may be empty
};

// What the grid's main command does, on tiles given by their index in fill order.
using GridRun = std::function<void(const std::vector<std::size_t>& tiles, int quantity)>;

inline constexpr std::size_t kGridColumns = 5; // at the menu's own text size
// The grid's columns at a text size's factor: fewer as the text grows, so that a tile keeps about its width, its name
// readable (5 at 100%, 4 at 115% and 130%, 3 at 150%).
std::size_t gridColumns(float zoom);
// Between the titles of a grid's favorites and recent items, in the settings.
inline constexpr std::string_view kTitleSeparator = " | ";
inline constexpr std::size_t kKeptRecent = 12; // tiles acted on, per grid
// The groups a grid adds after "All" when they hold something: tiles marked favorite, tiles acted on lately.
inline constexpr const char* kFavorites = "Favorites";
inline constexpr const char* kRecent = "Recent";
// How a grid orders its tiles: as the module gave them, by name, by the number in their note ("x 17") largest first.
inline constexpr const char* kSorts[] = {"Game order", "Name", "Quantity"};
inline constexpr int kQuantities[] = {1, 2, 3, 5, 10, 20, 50, 99, 999};

// A titled group of a list page's rows (a manifest's section lines), folded open or closed by the player.
struct Section {
    std::string title;             // English, translated when shown
    std::vector<std::size_t> rows; // indices in Page::rows(): values, then sliders and choices, then actions, typed
                                   // amounts and pages, then switches; in the order named within each
};
// One line a list page shows: a section's heading (row kHeading) or a row (with its section; 0 on a page without).
struct ListLine {
    std::size_t section = 0;
    std::size_t row = 0;
};
inline constexpr std::size_t kHeading = SIZE_MAX; // ListLine::row of a section's heading
// On a page with sections, the rows none names go in a last section of this title.
inline constexpr const char* kOtherSection = "Other";

template <class... Ts>
struct Overloaded : Ts... { using Ts::operator()...; };

class Page {
public:
    using Fill = std::function<void(Page&)>;

    explicit Page(std::string title, Fill fill = {});

    // The sub-page of that title, made the first time: modules naming the same page share it (the menu's own).
    Page& page(std::string title);
    // Its sub-pages in this order of titles, whenever they are added (the same in every game, whichever module makes
    // them and when); a page not named stays first, in the order it came (a creator's tools).
    void order(std::vector<std::string> titles);
    // Page rebuilt each time it opens, for long lists.
    Page& dynamic(std::string title, Fill fill);
    void toggle(std::string label, bool* value);
    void slider(std::string label, float* value, float min, float max, float step);
    void choice(std::string label, int* index, std::vector<std::string> options);
    void factor(std::string label, float* value, std::vector<float> steps);
    void action(std::string label, std::function<void()> run);
    void text(std::string label, std::function<std::string()> get, std::function<void(std::string)> set, std::size_t max);
    void info(std::string label, std::function<std::string()> get);
    // A line saying what the last row added does. Ignored on an empty page.
    void describe(std::string text);
    // The page's icon, by name (player, inventory, add, world, settings, status, search, map, radar, summon), and a line
    // under its title.
    void decorate(std::string icon, std::string subtitle);
    // Files the row of that label under the section `title` (made the first time; a title given again adds to it), shown
    // by kind (values, sliders and choices, what acts once, switches), in the order named within a kind. The page then
    // shows its rows under headings the player opens and closes. A label naming no row of this page is ignored (a module
    // gives its sections to each of its pages), so is a row named a second time.
    void section(std::string title, std::string label);
    // Its sections with rows here, in the order they were first named, kOtherSection last; none when no section names a
    // row of this page: it shows no headings.
    std::vector<Section> sections() const;
    // What the list shows, in order: each section's heading, then its rows when it is open; every row without sections.
    std::vector<ListLine> lines(std::span<const Section> sections) const;
    // The focused one among `lines`: the focused heading, else the selected row, else (hidden in a closed section) its
    // section's heading. 0 when there are none.
    std::size_t focus(std::span<const Section> sections, std::span<const ListLine> lines) const;
    // Whether the focus is on a section's heading (no row is then acted on, pinned or given a shortcut).
    bool headingFocused() const;
    bool open(const std::string& section) const { return std::ranges::find(closed_, section) == closed_.end(); }

    // A drawing page (a map): its content is what `draw` draws in the box it is given (the view's draw list, opaque here:
    // the core knows nothing of ImGui), and the keys it gets are given to `nav` (Back closes it, as any page).
    using CanvasDraw = std::function<void(void* drawList, float x0, float y0, float x1, float y1, float scale)>;
    using CanvasNav = std::function<void(Nav)>;
    Page& canvas(std::string title, CanvasDraw draw, CanvasNav nav);
    bool isCanvas() const { return static_cast<bool>(canvasDraw_); }
    const CanvasDraw& canvasDraw() const { return canvasDraw_; }

    // Item grid: a page rebuilt each time it opens, whose fill adds tiles; `verb` names what `run` does ("Add").
    Page& grid(std::string title, std::string verb, Fill fill, GridRun run);
    void tile(Tile tile);
    // The picture of the last tile added (see Tile::image). Ignored without a tile.
    void image(void* texture);
    // What is still loading, from a fill ("Reading the items carried"): a spinner shows with it. Cleared at each fill.
    void loading(std::string text) { loading_ = std::move(text); }
    const std::string& loadingText() const { return loading_; }
    // During a fill: the tiles on screen before it, then those after them in the order shown (group, search, sort), by their
    // index in the fill before; none at the page's opening.
    void firstShown(std::size_t position) const { firstShown_ = position; } // the view's: the first one it draws, in visible()
    std::span<const std::size_t> shown() const { return shown_; }
    // A grid's second command, on the Delete key ("Remove" where Enter adds).
    void alternate(std::string verb, GridRun run);

    const std::string& title() const { return title_; }
    const std::string& icon() const { return icon_; }
    const std::string& subtitle() const { return subtitle_; }
    std::span<const Row> rows() const { return rows_; }
    std::size_t selected() const { return selected_; }

    // Grid state. selected() is a position in visible().
    bool isGrid() const { return static_cast<bool>(run_); }
    const std::string& verb() const { return verb_; }
    const std::string& alternateVerb() const { return verb2_; } // empty without a second command
    std::span<const Tile> tiles() const { return tiles_; }
    std::span<const std::size_t> visible() const { return visible_; } // indices in tiles(), in the group and search
    // "All" then each group, with their tile counts.
    std::span<const std::pair<std::string, std::size_t>> groups() const { return groups_; }
    std::size_t group() const { return group_; }
    const std::string& search() const { return search_; }
    bool checked(std::size_t tile) const { return std::ranges::find(checked_, tile) != checked_.end(); }
    std::span<const std::size_t> checks() const { return checked_; }
    int quantity() const { return kQuantities[quantity_]; }
    const Tile* focused() const { return visible_.empty() ? nullptr : &tiles_[visible_[selected_]]; }
    // Marked favorite (by title: tiles are rebuilt, titles stay).
    bool favorite(const Tile& tile) const { return std::ranges::find(favorites_, tile.title) != favorites_.end(); }
    // One of kSorts.
    const char* sort() const { return kSorts[sort_]; }

private:
    friend class Menu;

    void add(Row row);
    void rebuildOnRow();
    void filter(); // visible_ and groups_ from tiles_, group_ and search_
    void countGroups();
    void sortVisible(bool recent);
    std::ptrdiff_t recentRank(const Tile& tile) const;
    bool isRecent(const Tile& tile) const;
    void handleGrid(Nav nav, std::size_t columns = kGridColumns);
    void rebuild(bool keepState);
    void command(const GridRun& run); // on the checked tiles, or the focused one
    void focusRow(std::size_t row) // the focus on that row, off any heading
    {
        selected_ = row;
        heading_.clear();
    }

    std::string title_;
    std::string icon_;
    std::string subtitle_;
    Fill fill_;
    std::vector<Row> rows_;
    std::size_t added_ = 0; // the last row added: a dynamic page's goes to its rank, not to the end (describe)
    std::size_t selected_ = 0;
    std::vector<std::string> order_; // its sub-pages' titles in their order (order())
    std::vector<std::pair<std::string, std::vector<std::string>>> sectionLabels_; // section(): titles, their rows' labels
    std::vector<std::string> closed_; // the sections the player closed (titles), kept in the settings
    std::string heading_;             // the section whose heading has the focus; empty when a row has it

    std::string loading_;
    CanvasDraw canvasDraw_; // a drawing page's (canvas()); empty for the others
    CanvasNav canvasNav_;
    std::string verb_;
    GridRun run_;
    std::string verb2_;
    GridRun run2_;
    std::vector<Tile> tiles_;
    std::vector<std::size_t> visible_;
    mutable std::size_t firstShown_ = 0; // a position in visible_
    std::vector<std::size_t> shown_;     // visible_ from there, taken at each rebuild
    std::vector<std::pair<std::string, std::size_t>> groups_;
    std::size_t builtIn_ = 1; // groups_ made by the menu: All, then Favorites and Recent when they have tiles
    std::size_t group_ = 0;
    std::string search_;
    std::vector<std::size_t> checked_;
    std::size_t quantity_ = 0;
    std::vector<std::string> favorites_; // titles
    std::vector<std::string> recent_;    // titles, most recent first
    std::size_t sort_ = 0;               // in kSorts
};

class Menu {
public:
    explicit Menu(std::string title);
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    Page& root() { return root_; }
    Page& page(std::string title) { return root_.page(std::move(title)); }

    const Page& current() const { return *path_.back(); }
    std::span<Page* const> path() const { return path_; }
    bool isOpen() const { return open_; }

    void toggleOpen()
    {
        open_ = !open_;
        binding_ = false;
        editing_ = false;
    }
    void handle(Nav nav);
    // A click on `spot`; `alternate` for the right button. A tile: left checks or unchecks it, right only focuses it.
    // A slider or choice: left steps right, right steps left. A multiplier: left types a number, right steps left.
    // Anything else: as Enter.
    void click(Spot spot, std::size_t index, bool alternate);
    // Typed text (UTF-8): the search of an item grid, or the text row being typed in. Ignored elsewhere.
    void type(std::string_view text);
    // A shortcut key pressed. While a shortcut is being given (Nav::Bind), it becomes the focused row's, and leaves any
    // other row that had it, which is returned for a banner ("Ctrl+H moved from Infinite Health"). Menu closed: switches
    // or runs the row it belongs to and returns what happened, for a banner ("Infinite Health: ON"). Empty otherwise.
    std::string press(Shortcut shortcut);
    // Every shortcut given, in page order: the page's path, the row and the key. For the page that lists them.
    struct GivenShortcut {
        std::string page;
        std::string label;
        Shortcut shortcut = 0;
    };
    std::vector<GivenShortcut> shortcuts() const;
    // Takes every shortcut away; returns how many there were.
    std::size_t clearShortcuts();
    // The focused row waits for its shortcut key.
    bool binding() const { return binding_; }
    // Whether a row of the current page can be given a shortcut: a switch or an action, available, on a page that is
    // not rebuilt on opening (its rows come and go).
    bool bindable(const Row& row) const;
    // The focused text row is being typed in: what it holds so far.
    bool editing() const { return editing_; }
    const std::string& draft() const { return draft_; }
    // What was typed on a drawing page since it was last asked (its module asks at each draw).
    std::string takeCanvasTyped() { return std::exchange(canvasTyped_, {}); }
    // The rows pinned to the in-game bar, in menu order (kMaxPinned at most).
    std::vector<const Row*> pinned() const;
    // Whether the bar is drawn while the menu is closed: the player's switch, in the menu's own page.
    bool& showPinned() { return showPinned_; }
    bool showPinned() const { return showPinned_; }
    // The text size the player chose, an index into kTextSizes (for a TV across the room), and its factor.
    int& textSize() { return textSize_; }
    // Opening a section closes the others on its page: the player's switch, in the menu's own page.
    bool& oneSectionOpen() { return oneSectionOpen_; }
    float zoom() const;
    std::size_t gridColumns() const { return xm::gridColumns(zoom()); }
    // Rebuilds the page shown, if it has a fill, keeping the focus, checks, group and search: for lists that
    // change while open (items carried, a level). Not while a text is typed or a shortcut given.
    void refill();
    // For tests: u up, d down, l left, r right, s select, b back, x open or close; in grids c check, n and p next
    // and previous group, + and - quantity, e erase, a second command, /text/ typed; {Page>Row} the menu opened at
    // that row from the root, wherever it was (each name a row's English label, the pages on the way opened; '{'
    // returned if a name is not found); {Page>Row=value} also sets a choice to that option, a switch to on or off.
    // Returns the first unknown letter, or '\0' if the whole script was played.
    char play(std::string_view script);
    // {Page>Row}: see play. False if a name is not found (the menu then stays where the path led).
    bool go(std::string_view path);

    // What the player set, kept between sessions: one "Page/Row<TAB>value" line per switch ("on"/"off"), slider (its
    // number) and choice (the option's words), plus "Page/#quantity" for grids and "Page/#closed" for the sections
    // closed (their titles, between kTitleSeparator). Pages rebuilt on opening hold no
    // switches of their own here: they are left out. Lines sorted, so the text is stable. The lines of `kept` (what was
    // saved before) that no row nor grid of this session owns are kept as they are: a module that did not start this time
    // finds its settings again when it does.
    std::string settings(std::string_view kept = {}) const;

    // Greys out what is shown under these labels (a row, a page's entry, a grid's command), the reason shown in place
    // of its description: what the game version lacks. Acting on it does nothing; a page's entry still opens.
    void setUnavailable(std::map<std::string, std::string> labels) { unavailable_ = std::move(labels); }
    // The reason `label` is unavailable, or null.
    const std::string* unavailable(const std::string& label) const
    {
        const auto found = unavailable_.find(label);
        return label.empty() || found == unavailable_.end() ? nullptr : &found->second;
    }
    // Puts back what settings() wrote. A line naming nothing now (a module gone, a row renamed, an option removed) is
    // skipped. Returns how many values were set.
    int applySettings(std::string_view text);
    // What settings() wrote before some rows took the name they have in the other games, under the names of now: value,
    // shortcut, pin and typed multipliers follow. Only for a row this menu has under its new name and not under the old.
    std::string renamedSettings(std::string_view text) const;

private:
    Page root_;
    std::vector<Page*> path_;
    bool open_ = false;
    void handleBinding(Nav nav);
    void togglePin();
    bool insideFill() const;
    void startBinding();
    std::string assignShortcut(Shortcut shortcut);
    std::string runShortcut(Shortcut shortcut);
    void activate(Page& page, Nav nav);
    void fold(Page& page, const std::string& section, bool open);
    void reveal(Page& page);
    bool handleSections(Page& page, Nav nav);
    static void gridSettings(const Page& page, const std::string& path, std::vector<std::string>& lines);
    static void rowSettings(const Row& row, const std::string& key, std::vector<std::string>& lines);
    static int applyGridSettings(Page& page, const std::string& path, const std::unordered_map<std::string, std::string>& wanted);
    static int applyRowSettings(Row& row, const std::string& key, const std::unordered_map<std::string, std::string>& wanted);
    void handleTyping(Nav nav);
    bool binding_ = false;
    bool editing_ = false;
    std::string draft_;
    std::string canvasTyped_; // typed on a drawing page, not asked yet
    bool showPinned_ = true;
    int textSize_ = 0;
    bool oneSectionOpen_ = false;
    std::map<std::string, std::string> unavailable_;
};

// Turns a held direction into events, with auto-repeat.
class Repeater {
public:
    std::optional<Nav> update(std::optional<Nav> held, double now);

private:
    std::optional<Nav> held_;
    double next_ = 0.0;
};

struct Frame {
    float x;
    float y;
    float width;
    float height;
    float scale; // 1 at 1080 pixels high
};

// The menu's frame: the centered 16:9 area of the screen, so it stays readable on ultrawide screens, less a margin.
// The menu's widest shape (width over height).
constexpr float kFrameAspect = 1.55f;
// The menu is drawn for this many pixels of height, a margin around its frame, at the menu's own text size.
constexpr float kDesignHeight = 1080.0f, kFrameMargin = 24.0f;
// The text sizes offered, the menu's own first: what is drawn grows by that much in the same frame, fewer rows showing.
constexpr std::array<float, 4> kTextSizes{1.0f, 1.15f, 1.3f, 1.5f};
// `zoom` makes what is drawn larger by that factor, the frame staying the same.
Frame frameFor(float screenWidth, float screenHeight, float zoom = 1.0f);

// First row to show so the selection stays visible.
std::size_t firstVisible(std::size_t selected, std::size_t count, std::size_t capacity);

// A name from game data shown to players: words split at underscores and capitals, the first one capitalized, the
// others in small letters but acronyms ("CraftingIngredients": "Crafting ingredients", "Junk_NPC": "Junk NPC").
std::string displayName(std::string_view name);

} // namespace xm
