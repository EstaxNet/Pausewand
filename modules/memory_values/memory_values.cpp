// "Game values" module for games read through their memory (memory/manifest): values found from the executable's own
// code by signatures, then followed through pointers. The counterpart of the other engines' modules, for an engine
// with no names to read.

#include "core/i18n.hpp"
#include "memory/manifest.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/positions.hpp"
#include "../common/factor_choice.hpp"
#include "../common/fov.hpp"
#include "../common/sections.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "catalog.hpp"
#include "marks.hpp"
#include "game.hpp"

namespace {

using namespace game;

const char* describedOr(const std::string& row, const char* fallback)
{
    return xm::modules::describedOr(g_manifest->descriptions, row, fallback);
}

// ---- Held values (hold lines): kept at the line's value while on, written again at each pass where the game has
// another (a load remakes the object); the game's own given back once when switched off.

struct HeldState {
    bool on = false;                  // the menu's switch (read through atomic_ref)
    std::optional<std::uint32_t> own; // the game's own, the first value seen that is not the line's (the worker's)
    bool given = false;               // the line's value is in the game (the worker's)
};
std::unique_ptr<HeldState[]> g_held;

// A bit:<n> hold: only that bit kept set, its own state (0 or 1) given back when off, the byte's others as they are.
void applyBitHold(const xm::memory::Hold& line, HeldState& held, bool on)
{
    const auto now = valueAt(line.place, xm::memory::Kind::Byte);
    if (!now)
        return; // not made yet (a load)
    const std::uint32_t mask = 1u << *line.bit;
    const std::uint32_t bit = (*now & mask) ? 1 : 0;
    if (!on) {
        if (held.given && held.own && bit != *held.own &&
            !setValue(line.place, xm::memory::Kind::Byte, *held.own ? *now | mask : *now & ~mask))
            return; // the write failed: tried again at the next pass
        held.given = false;
        held.own.reset();
        return;
    }
    if (!held.own && !bit) // already set when switched on: the game's own taken when it differs
        held.own = 0u;
    if (!bit)
        setValue(line.place, xm::memory::Kind::Byte, *now | mask);
    held.given = true;
}

void applyHolds()
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i) {
        const xm::memory::Hold& line = g_manifest->holds[i];
        HeldState& held = g_held[i];
        if (line.bit) {
            applyBitHold(line, held, std::atomic_ref(held.on).load());
            continue;
        }
        if (!std::atomic_ref(held.on).load()) {
            if (held.given && held.own && !setValue(line.place, line.kind, *held.own) && valueAt(line.place, line.kind))
                continue; // there, the write failed: tried again at the next pass
            held.given = false;
            held.own.reset(); // read again at the next switching on: an older one would undo the game's own since
            continue;
        }
        const auto now = valueAt(line.place, line.kind);
        if (!now)
            continue; // not made yet (a load): written once it is there
        if (!held.own && *now != line.value) // already the line's value when switched on: the game's own taken when it differs
            held.own = now;
        if (*now != line.value)
            setValue(line.place, line.kind, line.value);
        held.given = true;
    }
}

// ---- Raised tables (raise lines): while on, each field of a table's rows raised to the line's least once the game has
// the table (its tables stay where they are once loaded); each row's own given back when off.

struct RaisedRow {
    std::uintptr_t address = 0;                     // the field's, in one row
    const xm::memory::RaisedField* field = nullptr; // its line's (the manifest lives as long as the game)
    std::uint32_t own = 0;
};
struct RaiseState {
    bool on = false;              // the menu's switch (read through atomic_ref)
    std::vector<RaisedRow> given; // the fields raised (the worker's)
    bool applied = false;         // the worker's
    bool saidMissing = false;     // the worker's
};
std::unique_ptr<RaiseState[]> g_raised;

// The raise line whose switch line i follows: the first with its label (lines of one label make one switch, a table
// each).
std::size_t switchOf(std::size_t i)
{
    const auto& raises = g_manifest->raises;
    for (std::size_t first = 0; first < i; ++first)
        if (raises[first].label == raises[i].label)
            return first;
    return i;
}

std::optional<std::uint32_t> fieldAt(std::uintptr_t address, const xm::memory::RaisedField& field)
{
    std::uint32_t value = 0;
    return readBytes(address, &value, field.size()) ? std::optional(value) : std::nullopt;
}

bool setField(std::uintptr_t address, const xm::memory::RaisedField& field, std::uint32_t value)
{
    return writeBytes(address, &value, field.size());
}

// Every row's fields below the line's least (and above its floor) raised, each own kept; false before the game has the
// table.
bool raiseTable(const xm::memory::Raise& line, RaiseState& state)
{
    const auto rows = tableRows(line.table);
    if (!rows || rows->empty())
        return false;
    for (const auto& [id, data] : *rows)
        for (const xm::memory::RaisedField& field : line.fields) {
            const std::uintptr_t address = data + field.at;
            const auto own = fieldAt(address, field);
            if (own && *own > line.above && *own < field.least && setField(address, field, field.least))
                state.given.push_back({address, &field, *own});
        }
    say(std::format("{}: {} fields of {} raised", line.label, state.given.size(), line.table));
    return true;
}

// Each field raised given its own back, unless the game changed it since.
void lowerTable(RaiseState& state)
{
    for (const RaisedRow& row : state.given)
        if (fieldAt(row.address, *row.field) == row.field->least)
            setField(row.address, *row.field, row.own);
    state.given.clear();
}

void applyRaises()
{
    for (std::size_t i = 0; i < g_manifest->raises.size(); ++i) {
        const xm::memory::Raise& line = g_manifest->raises[i];
        RaiseState& state = g_raised[i];
        const bool on = std::atomic_ref(g_raised[switchOf(i)].on).load();
        if (on && !state.applied) {
            state.applied = raiseTable(line, state);
            if (!state.applied && !state.saidMissing) {
                state.saidMissing = true;
                say(line.label + ": no table " + line.table + " among the params yet");
            }
        } else if (!on && state.applied) {
            lowerTable(state);
            state.applied = false;
        }
    }
}

// ---- Field of view (fov line): the Pausewand page's choice of degrees added to a float of every row of a table (each
// camera's view), the rows' own kept the first time and given back at +0°; written again when the choice changes or
// the table is found.

int g_fovChoice = xm::modules::fov::kNone; // the menu keeps the player's choice

// The worker's: each row's address and own view, read once.
struct FieldOfView {
    struct Row {
        std::uintptr_t address = 0;
        float own = 0;
    };
    std::vector<Row> rows;
    bool read = false;                        // the table read (even with no view in it: read and said once)
    int written = xm::modules::fov::kNone;    // the choice last written
};
FieldOfView g_fov;
constexpr double kNarrowest = 1, kWidest = 179; // degrees: a view written stays one

// The table's rows' own views, read once the game has the table; false before.
bool readFovRows()
{
    const auto rows = tableRows(g_manifest->fov->table);
    if (!rows || rows->empty())
        return false; // the tables not loaded yet
    g_fov.read = true;
    for (const auto& [id, data] : *rows)
        if (const auto own = readAs<float>(data + g_manifest->fov->at); own && *own > xm::modules::fov::kLeast && *own < xm::modules::fov::kMost)
            g_fov.rows.push_back({data + g_manifest->fov->at, *own});
    say(std::format("fov: {} views of {}", g_fov.rows.size(), g_manifest->fov->table));
    g_fov.written = xm::modules::fov::kNone;
    return true;
}

void applyFieldOfView()
{
    if (!g_manifest->fov)
        return;
    const int choice = std::atomic_ref(g_fovChoice).load();
    if (!g_fov.read && (choice == xm::modules::fov::kNone || !readFovRows()))
        return; // nothing to add yet (the table left alone), or the table not loaded
    if (choice == g_fov.written || choice < 0 || choice >= static_cast<int>(std::size(xm::modules::fov::kDegrees)))
        return;
    const double degrees = xm::modules::fov::kDegrees[choice];
    for (const FieldOfView::Row& row : g_fov.rows) {
        const float view = static_cast<float>(std::clamp(row.own + degrees, kNarrowest, kWidest));
        writeBytes(row.address, &view, sizeof(view));
    }
    g_fov.written = choice;
}

void addFieldOfView(const PwHost* host)
{
    if (!g_manifest->fov)
        return;
    PwPage* own = host->page(host->root, "Pausewand"); // the menu's own, as in the other engines' games
    namespace fov = xm::modules::fov;
    host->choice(own, "Field of view", &g_fovChoice, fov::kNames, static_cast<int>(std::size(fov::kNames)));
    host->describe(own, describedOr("Field of view", "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept."));
}

// ---- Multipliers (multiplier lines): the float there kept at the game's own times the factor chosen, at each pass;
// ×1 gives the game's own back.

struct MultiplierState {
    int chosen = 0;                    // the menu's choice (read through atomic_ref)
    std::optional<std::uint32_t> own;  // the game's own value's bits, read before the first write (the worker's)
    std::uint32_t written = 0;         // the bits last written there, to tell them from a new value of the game's (the worker's)
    xm::modules::FactorChoice row;     // the choice's options, kept for the host
};
std::unique_ptr<MultiplierState[]> g_multipliers;

void applyMultipliers()
{
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::memory::Multiplier& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        const float factor = state.row.factor(std::atomic_ref(state.chosen).load());
        const auto now = valueAt(line.place, xm::memory::Kind::Float);
        if (!now)
            continue; // not made yet (a load): written once it is there
        if (factor == 1.0f) { // the game's own
            // Given back only over the value written: another one there is the game's own since.
            if (state.own && (*now != state.written || setValue(line.place, xm::memory::Kind::Float, *state.own)))
                state.own.reset(); // read again at the next choice: an older one would undo the game's own since
            continue;
        }
        // Neither the game's own known nor the last value written: the game set a new one of its own, multiplied from now.
        if (!state.own || (*now != *state.own && *now != state.written))
            state.own = now;
        const auto wanted = std::bit_cast<std::uint32_t>(std::bit_cast<float>(*state.own) * factor);
        if (*now != wanted && setValue(line.place, xm::memory::Kind::Float, wanted))
            state.written = wanted;
    }
}

// ---- Shown values (show lines), read once a second by the worker.

constexpr auto kShownEvery = std::chrono::seconds(1);
std::mutex g_shownLock;
std::vector<std::string> g_shown; // one per show line: "" while unread (under g_shownLock)

std::string shownText(const xm::memory::Show& show)
{
    const auto bits = valueAt(show.place, show.kind);
    if (!bits)
        return "";
    switch (show.kind) {
    case xm::memory::Kind::Byte:
        return std::to_string(static_cast<std::uint8_t>(*bits)); // the one byte read, the rest 0
    case xm::memory::Kind::Int:
        return std::to_string(static_cast<std::int32_t>(*bits));
    case xm::memory::Kind::Float:
        return std::format("{:.1f}", std::bit_cast<float>(*bits));
    }
    return "";
}

void readShown()
{
    std::vector<std::string> values;
    for (const xm::memory::Show& show : g_manifest->shows)
        values.push_back(shownText(show));
    std::lock_guard lock(g_shownLock);
    g_shown = std::move(values);
}

void shownValue(void* user, char* buffer, std::size_t size)
{
    std::lock_guard lock(g_shownLock);
    const auto i = reinterpret_cast<std::size_t>(user);
    std::snprintf(buffer, size, "%s", i < g_shown.size() ? g_shown[i].c_str() : "");
}

// ---- Amounts (amount lines): the amount typed added to the int there, at each Enter.

struct AmountRow {
    const xm::memory::Amount* line = nullptr;
    std::string file;
    char text[16] = {};
};
std::vector<std::unique_ptr<AmountRow>> g_amounts;

// An int plus an amount, kept between 0 (a negative amount takes away what there is, no more) and the int's most.
std::int32_t added(std::int32_t now, int amount)
{
    const long long sum = std::max(0LL, static_cast<long long>(now) + amount);
    return static_cast<std::int32_t>(std::min<long long>(sum, INT32_MAX));
}

void giveAmount(void* user)
{
    auto* row = static_cast<AmountRow*>(user);
    g_host->fileWrite(row->file.c_str(), row->text, std::strlen(row->text));
    const int count = std::atoi(row->text);
    const auto now = valueAt(row->line->place, xm::memory::Kind::Int);
    // Both read before anything is written: the with int never left behind. A negative int is no save's (garbage).
    const auto other = row->line->with ? valueAt(*row->line->with, xm::memory::Kind::Int) : std::nullopt;
    const std::int32_t before = now ? static_cast<std::int32_t>(*now) : 0;
    if (!count || !now || before < 0 || (row->line->with && !other)) {
        if (count)
            g_host->notify(xm::tr("Load a save first"));
        return;
    }
    const std::int32_t after = added(before, count);
    const std::int32_t delta = after - before; // what was really added: none below 0
    if (!setValue(row->line->place, xm::memory::Kind::Int, static_cast<std::uint32_t>(after)))
        return;
    if (other)
        setValue(*row->line->with, xm::memory::Kind::Int, static_cast<std::uint32_t>(added(static_cast<std::int32_t>(*other), delta)));
    g_host->notify(std::format("{} {:+}", xm::tr(row->line->label.c_str()), delta).c_str());
}

void addAmount(const PwHost* host, PwPage* page, const xm::memory::Amount& line)
{
    auto row = std::make_unique<AmountRow>();
    row->line = &line;
    row->file = xm::modules::amountFile(g_manifest->exe, line.label);
    std::snprintf(row->text, sizeof(row->text), "%s", line.amount.c_str());
    char kept[sizeof(row->text)] = {};
    if (const std::size_t size = host->fileRead(row->file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
        std::memcpy(row->text, kept, sizeof(kept));
    host->text(page, line.label.c_str(), row->text, sizeof(row->text), giveAmount, row.get());
    host->describe(page, describedOr(line.label, "Enter, then Enter again, gives this amount; another one typed is kept."));
    g_amounts.push_back(std::move(row));
}

// ---- Saved positions (position and area lines): the World page's, read and moved on the worker.

constexpr std::size_t kCoordinates = 3; // x, y, z: floats one after the other

using Coordinates = std::array<float, kCoordinates>;

std::optional<Coordinates> coordinatesAt(const xm::memory::Place& place)
{
    Coordinates xyz{};
    const auto at = addressOf(place);
    return at && readBytes(*at, xyz.data(), sizeof(xyz)) ? std::optional(xyz) : std::nullopt;
}

// An area line's int with tiles: its bytes, high to low, the map, the tile's column and row, a part.
constexpr unsigned kMapShift = 24, kColumnShift = 16, kRowShift = 8, kByteMask = 0xFF;

// Where the character stands in the area's frame: the located line's coordinates, else the position line's; with
// tiles, the map alone and coordinates from its corner (column and row times the tile's size added).
std::optional<xm::modules::positions::Place> characterPlace()
{
    const auto xyz = coordinatesAt(g_manifest->located ? *g_manifest->located : *g_manifest->position);
    const auto area = valueAt(*g_manifest->area, xm::memory::Kind::Int);
    if (!xyz || !area)
        return std::nullopt;
    if (!g_manifest->tile)
        return xm::modules::positions::Place{std::format("{:08X}", *area), (*xyz)[0], (*xyz)[1], (*xyz)[2]};
    const double size = g_manifest->tile;
    const unsigned column = (*area >> kColumnShift) & kByteMask, row = (*area >> kRowShift) & kByteMask;
    return xm::modules::positions::Place{std::format("{:02X}", *area >> kMapShift), (*xyz)[0] + column * size, (*xyz)[1],
                                         (*xyz)[2] + row * size};
}

// The position line's coordinates set so that the character stands at `place`: written as they are, or with a
// located line or tiles, moved by the difference between `place` and where it stands now (the two frames differ).
bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    const Coordinates target{static_cast<float>(place.x), static_cast<float>(place.y), static_cast<float>(place.z)};
    auto xyz = target;
    if (g_manifest->located || g_manifest->tile) {
        const auto here = characterPlace(); // in the same frame as `place`
        const auto moved = coordinatesAt(*g_manifest->position);
        if (!here || !moved) {
            why = "the character is not there yet";
            return false;
        }
        const double difference[kCoordinates] = {place.x - here->x, place.y - here->y, place.z - here->z};
        for (std::size_t i = 0; i < kCoordinates; ++i)
            xyz[i] = static_cast<float>((*moved)[i] + difference[i]);
    }
    const auto at = addressOf(*g_manifest->position);
    if (at && writeBytes(*at, xyz.data(), sizeof(xyz)))
        return true;
    why = "the character is not there yet";
    return false;
}

// A save is in: the character stands somewhere (without a position line, as soon as the game runs).
bool saveLoaded()
{
    return !g_manifest->position || characterPlace().has_value();
}

// ---- Flag buttons (flags lines): the game's function setting each event flag listed, on its thread.

using SetFlagFunction = void (*)(void* manager, const std::uint32_t* flag, std::uint8_t value);

// The call, an exception in it caught (no C++ object here: __try allows none).
bool callSetFlag(SetFlagFunction function, void* manager, std::uint32_t flag)
{
    __try {
        function(manager, &flag, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void setFlags(const xm::memory::Manifest::FlagButton& button)
{
    const auto set = gameFunction(button.function, button.manager);
    if (!set || !saveLoaded()) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    int failed = 0;
    for (const std::uint32_t flag : button.flags)
        if (!callSetFlag(reinterpret_cast<SetFlagFunction>(set->code), set->object, flag))
            ++failed;
    say(std::format("flags {}: {} set, {} calls failed", button.label, button.flags.size() - static_cast<std::size_t>(failed), failed));
    g_host->notify(failed ? xm::trf("{}: the game refused it", xm::tr(button.label.c_str())).c_str() : xm::tr(button.label.c_str()));
}

void addFlagButtons(const PwHost* host)
{
    for (const xm::memory::Manifest::FlagButton& button : g_manifest->flagButtons) {
        PwPage* page = host->page(host->root, button.world ? "World" : "Player");
        host->action(page, button.label.c_str(), [](void* user) {
            const auto* line = static_cast<const xm::memory::Manifest::FlagButton*>(user);
            if (!tickHooked()) { // onGameThread would run it on the worker, beside the game's thread
                g_host->notify(xm::tr("Load a save first"));
                return;
            }
            onGameThread([line] { setFlags(*line); });
        }, const_cast<xm::memory::Manifest::FlagButton*>(&button));
        host->describe(page, describedOr(button.label, "Done through the game's own functions."));
    }
}

constexpr auto kPass = std::chrono::milliseconds(250);

void work()
{
    setWorkerThread();
    findAllBases();
    hookTick();
    catalog::hookSummonKeep();
    auto nextShown = std::chrono::steady_clock::now();
    for (;;) {
        runLater();
        dropStaleGameJobs();
        catalog::pass();
        applyHolds();
        applyRaises();
        applyFieldOfView();
        applyMultipliers();
        if (const auto now = std::chrono::steady_clock::now(); now >= nextShown) {
            nextShown = now + kShownEvery;
            readShown();
        }
        std::this_thread::sleep_for(kPass);
    }
}

void addPages(const PwHost* host)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    PwPage* player = host->page(host->root, "Player");
    host->decorate(player, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    xm::modules::giveSections(host, player, manifest.sections);
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(player, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    for (const xm::memory::Amount& amount : manifest.amounts)
        addAmount(host, player, amount);
    g_held = std::make_unique<HeldState[]>(manifest.holds.size());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i) {
        const std::string& label = manifest.holds[i].label;
        host->toggle(player, label.c_str(), &g_held[i].on);
        host->describe(player, describedOr(label, "Kept while on, after each load too; the game's own given back when off."));
    }
    g_raised = std::make_unique<RaiseState[]>(manifest.raises.size());
    for (std::size_t i = 0; i < manifest.raises.size(); ++i) {
        if (switchOf(i) != i)
            continue; // its label's switch already given
        const std::string& label = manifest.raises[i].label;
        host->toggle(player, label.c_str(), &g_raised[i].on);
        host->describe(player, describedOr(label, "Kept while on, after each load too; the game's own given back when off."));
    }
    if (!manifest.kill.empty())
        marks::addKill(host, player);
    g_multipliers = std::make_unique<MultiplierState[]>(manifest.multipliers.size());
    const auto addMultipliers = [&](PwPage* page, bool world) {
        for (std::size_t i = 0; i < manifest.multipliers.size(); ++i) {
            const xm::memory::Multiplier& line = manifest.multipliers[i];
            if (line.world != world)
                continue;
            g_multipliers[i].row.add(host, page, line.label, &g_multipliers[i].chosen, line.factors);
            host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
        }
    };
    addMultipliers(player, false);
    if (!manifest.position && std::ranges::none_of(manifest.multipliers, &xm::memory::Multiplier::world) &&
        std::ranges::none_of(manifest.flagButtons, &xm::memory::Manifest::FlagButton::world))
        return;
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    xm::modules::giveSections(host, world, manifest.sections);
    addMultipliers(world, true);
    if (manifest.position)
        xm::modules::positions::add(*host, world, "teleport/" + std::filesystem::path(manifest.exe).stem().string() + ".txt",
                                    {characterPlace, moveCharacter, [](std::function<void()> job) { later(std::move(job)); }});
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR || !PW_HAS(host, info))
        return false;
    g_host = host;
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto manifest = xm::modules::findManifest(
        host, xm::memory::parseManifest, [](std::string_view text) { return text.find("engine memory") != std::string_view::npos; },
        sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no memory manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::memory::Manifest(std::move(*manifest));
    xm::modules::giveTheme(host, sealedTheme, g_manifest->theme);
    xm::modules::giveTranslations(host, sealedTranslations, g_manifest->translations);
    xm::modules::sayIfUpdated(host, xm::modules::executablePath(), g_manifest->build);
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    // Before the rows that read it and the worker that writes it.
    makeBases();
    addPages(host);
    addFieldOfView(host);
    addFlagButtons(host);
    catalog::addPages(host, saveLoaded);
    if (g_manifest->camera)
        marks::start(host, saveLoaded);
    std::thread(work).detach();
    return true;
}
