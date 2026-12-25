// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for games read through their memory (memory/manifest): values found from the executable's own
// code by signatures, then followed through pointers. The counterpart of the other engines' modules, for an engine
// with no names to read.

#include "core/detour.hpp"
#include "core/i18n.hpp"
#include "memory/landing.hpp"
#include "memory/manifest.hpp"
#include "memory/timeact.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/action_choice.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/positions.hpp"
#include "../common/page_rows.hpp"
#include "../common/factor_choice.hpp"
#include "../common/rate_names.hpp"
#include "../common/fov.hpp"
#include "../common/sections.hpp"
#include "../common/title_state.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "catalog.hpp"
#include "free_camera.hpp"
#include "marks.hpp"
#include "world_map.hpp"
#include "game.hpp"

namespace {

using namespace game;

using xm::modules::describedOr;

// Whether the +menuopen lines act at this pass (the worker's): the menu open, but for a moment after something is asked of
// the game (an item given, the character moved): paused by them, it would never do it.
bool g_menuHolds = false;

// ---- Held values (hold lines): kept at the line's value while on, written again at each pass where the game has
// another (a load remakes the object); the game's own given back once when switched off.

struct HeldState {
    bool on = false;                  // the menu's switch (read through atomic_ref)
    bool* follows = nullptr;          // a patch line's switch of the same label, instead
    std::optional<std::uint32_t> own; // the game's own, the first value seen that is not the line's (the worker's)
    bool given = false;               // the line's value is in the game (the worker's)
};
std::unique_ptr<HeldState[]> g_held;

// A bit:<n>[,<n>...] hold: only those bits kept set, their own states given back when off, the byte's others as they are.
void applyBitHold(const xm::memory::Hold& line, HeldState& held, bool on)
{
    const auto now = valueAt(line.place, xm::memory::Kind::Byte);
    if (!now)
        return; // not made yet (a load)
    const std::uint32_t mask = line.bits;
    const std::uint32_t bits = *now & mask;
    if (!on) {
        if (held.given && held.own && bits != *held.own &&
            !setValue(line.place, xm::memory::Kind::Byte, (*now & ~mask) | *held.own))
            return; // the write failed: tried again at the next pass
        held.given = false;
        held.own.reset();
        return;
    }
    if (!held.own && bits != mask) // already all set when switched on: the game's own taken when it differs
        held.own = bits;
    if (bits != mask)
        setValue(line.place, xm::memory::Kind::Byte, *now | mask);
    held.given = true;
}

void applyHolds()
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i) {
        const xm::memory::Hold& line = g_manifest->holds[i];
        HeldState& held = g_held[i];
        const bool on = std::atomic_ref(held.follows ? *held.follows : held.on).load() && (!line.menuOpen || g_menuHolds);
        if (line.bits) {
            applyBitHold(line, held, on);
            continue;
        }
        if (!on) {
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

// Whether a +menuopen line holds the number there now: no new value of the game's.
bool menuHoldsAt(std::uintptr_t address)
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i)
        if (g_manifest->holds[i].menuOpen && g_held[i].given && addressOf(g_manifest->holds[i].place) == address)
            return true;
    return false;
}

// ---- Held at their most (holdmax lines): while on, each int in the row raised back to its most at each pass; off,
// nothing to give back (the game moves them on from there).

struct HoldMaxState {
    bool on = false; // the menu's switch (read through atomic_ref)
};
std::unique_ptr<HoldMaxState[]> g_heldMax;

void applyHoldMaxes()
{
    constexpr std::uint32_t kIntBytes = sizeof(std::int32_t);
    for (std::size_t i = 0; i < g_manifest->holdMaxes.size(); ++i) {
        const xm::memory::HoldMax& line = g_manifest->holdMaxes[i];
        if (!std::atomic_ref(g_heldMax[i].on).load())
            continue;
        const auto first = addressOf(line.place);
        if (!first)
            continue; // not made yet (a load)
        for (std::uint32_t k = 0; k < line.count; ++k) {
            const std::uintptr_t at = *first + static_cast<std::uintptr_t>(k) * kIntBytes;
            const auto now = readAs<std::int32_t>(at), most = readAs<std::int32_t>(at + line.max);
            if (now && most && *now < *most)
                writeBytes(at, &*most, kIntBytes);
        }
    }
}

// ---- Raised tables (raise lines): while on, each field of a table's rows raised to the line's value (or lowered,
// +lower) once the game has the table (its tables stay where they are once loaded); each row's own given back when off.

struct RaisedRow {
    std::uintptr_t address = 0;                     // the field's, in one row
    const xm::memory::TableField* field = nullptr; // its line's (the manifest lives as long as the game)
    std::uint32_t own = 0;
};
struct RaiseState {
    bool on = false;              // the menu's switch (read through atomic_ref)
    std::vector<RaisedRow> given; // the fields raised (the worker's)
    bool applied = false;         // the worker's
    bool saidMissing = false;     // the worker's
};
std::unique_ptr<RaiseState[]> g_raised;

// The line whose switch line i follows: the first with its label (lines of one label make one switch: a raise line a
// table each, a patch line a place each).
template <typename Line>
std::size_t switchOf(const std::vector<Line>& lines, std::size_t i)
{
    for (std::size_t first = 0; first < i; ++first)
        if (lines[first].label == lines[i].label)
            return first;
    return i;
}

std::optional<std::uint32_t> fieldAt(std::uintptr_t address, const xm::memory::TableField& field)
{
    std::uint32_t value = 0;
    if (!readBytes(address, &value, field.size()))
        return std::nullopt;
    return field.mask ? (value & field.mask ? 1u : 0u) : value;
}

bool setField(std::uintptr_t address, const xm::memory::TableField& field, std::uint32_t value)
{
    if (field.mask) { // the byte's other bits as they are
        const auto byte = readAs<std::uint8_t>(address);
        if (!byte)
            return false;
        value = value ? *byte | field.mask : *byte & ~field.mask;
    }
    return writeBytes(address, &value, field.size());
}

// Whether the line changes a field whose own is that: below its value and above the floor, or above it with +lower.
bool changes(const xm::memory::Raise& line, const xm::memory::TableField& field, std::uint32_t own)
{
    if (field.mask)
        return own != field.value; // one bit: set as the line says, 0 or 1
    if (line.lower)
        return xm::memory::below(field, field.value, own);
    return (line.all || xm::memory::below(field, line.above, own)) && xm::memory::below(field, own, field.value);
}

// Every row's fields the line changes set to its value, each own kept; false before the game has the table.
bool raiseTable(const xm::memory::Raise& line, RaiseState& state)
{
    const auto rows = tableRows(line.table);
    if (!rows || rows->empty())
        return false;
    for (const auto& [id, data] : *rows)
        for (const xm::memory::TableField& field : line.fields) {
            const std::uintptr_t address = data + field.at;
            const auto own = fieldAt(address, field);
            if (own && changes(line, field, *own) && setField(address, field, field.value))
                state.given.push_back({address, &field, *own});
        }
    say(std::format("{}: {} fields of {} changed", line.label, state.given.size(), line.table));
    return true;
}

// Each field raised given its own back, unless the game changed it since.
void lowerTable(RaiseState& state)
{
    for (const RaisedRow& row : state.given)
        if (fieldAt(row.address, *row.field) == row.field->value)
            setField(row.address, *row.field, row.own);
    state.given.clear();
}

void applyRaises()
{
    for (std::size_t i = 0; i < g_manifest->raises.size(); ++i) {
        const xm::memory::Raise& line = g_manifest->raises[i];
        RaiseState& state = g_raised[i];
        const bool on = std::atomic_ref(g_raised[switchOf(g_manifest->raises, i)].on).load();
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
    const int choice = xm::modules::fov::chosen();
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

// ---- Code patches (patch lines): the bytes written into the game's code while on, its own read first and given back
// when off; the game's code stays where it is, so once each way is enough.

struct PatchState {
    bool on = false;                    // the menu's switch (read through atomic_ref)
    bool applied = false;               // the worker's: the line's bytes are in the code
    bool looked = false;                // the worker's: the switch seen once, as the game starts
    std::vector<std::uint8_t> original; // the worker's: the code's own bytes, read before the first write
};
std::unique_ptr<PatchState[]> g_patches;

void applyPatches()
{
    for (std::size_t i = 0; i < g_manifest->patches.size(); ++i) {
        const xm::memory::CodePatch& line = g_manifest->patches[i];
        PatchState& state = g_patches[i];
        const bool on = std::atomic_ref(g_patches[switchOf(g_manifest->patches, i)].on).load() && (!line.menuOpen || g_menuHolds);
        const bool first = !std::exchange(state.looked, true);
        if (on == state.applied)
            continue;
        const auto at = addressOf(line.place);
        if (!at)
            continue; // its base not found yet
        // shortcut: the game sizes its picture as it starts; one resized later (its resolution changed with the switch
        // changed since) is followed only from the next start.
        if (first && line.fullWidth && on)
            g_fullWidth = true;
        if (state.original.empty()) {
            state.original.resize(line.bytes.size());
            if (!readBytes(*at, state.original.data(), state.original.size())) {
                state.original.clear();
                continue;
            }
        }
        const std::vector<std::uint8_t>& bytes = on ? line.bytes : state.original;
        if (xm::detour::writePatch(*at, bytes.data(), bytes.size())) {
            state.applied = on;
            say(std::format("patch {}: {}", line.label, on ? "written" : "given back"));
        }
    }
}

// ---- Multipliers (multiplier lines): the float there kept at the game's own times the factor chosen, at each pass;
// ×1 gives the game's own back.

struct MultipliedRow {
    std::uintptr_t address = 0;                     // the field's, in one row
    const xm::memory::TableField* field = nullptr;  // which of the line's fields
    std::uint32_t own = 0;
};
struct MultiplierState {
    std::vector<MultipliedRow> rows;   // a table's field: each row's own, read before the first write (the worker's)
    float applied = 1.0f;              // a table's field: the factor written (the worker's; read elsewhere through atomic_ref)
    std::optional<std::uint32_t> own;  // the game's own value's bits, read before the first write (the worker's)
    std::uint32_t written = 0;         // the bits last written there, to tell them from a new value of the game's (the worker's)
    xm::modules::FactorChoice row;     // the factor chosen
    // An events= line's (the worker's): its list's files as last looked at, their events as the files have them.
    std::vector<std::uint64_t> files;
    std::vector<xm::memory::TimedEvent> events;
    struct End {
        float own = 0, written = 0;
    };
    // Each end written, by its address: a file out of the list for a while comes back with it, not with its own.
    std::unordered_map<std::uint64_t, End> ends;
};
std::unique_ptr<MultiplierState[]> g_multipliers;

// Whether a field's bits are a number below 0 (an int's or a float's; bytes and u16 have none).
bool negative(const xm::memory::TableField& field, std::uint32_t bits)
{
    using Width = xm::memory::TableField::Width;
    return (field.width == Width::Int && static_cast<std::int32_t>(bits) < 0) || (field.width == Width::Float && std::bit_cast<float>(bits) < 0);
}

// The ids a from= source names: the int there in each of its table's rows its filters keep; none before it is loaded.
std::optional<std::unordered_set<std::int64_t>> referencedIds(const xm::memory::Multiplier::Source& from)
{
    const auto rows = tableRows(from.table);
    if (!rows || rows->empty())
        return std::nullopt;
    std::unordered_set<std::int64_t> ids;
    for (const auto& [id, data] : *rows) {
        if (holds(from.filters, id, data))
            if (const auto named = readAs<std::int32_t>(data + from.field.at))
                ids.insert(*named);
    }
    return ids;
}

// `size` bytes of `value` stored there; false when the page is not there or not writable. Apart: __try takes no objects to
// unwind.
bool store(std::uintptr_t address, std::uint32_t value, std::size_t size)
{
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every row's own times the factor, each field stored straight in the table: one write call costs some 80 us in a large game
// (2026-12-23), 4.6 s for a table's 55000 fields, the holds waiting meanwhile. Only the fields: a row's other bytes change
// on the game's thread (a summoned foe's team).
void writeRows(const std::vector<MultipliedRow>& rows, float factor)
{
    for (const MultipliedRow& row : rows) {
        const std::uint32_t value = xm::memory::scaled(*row.field, row.own, factor);
        if (!store(row.address, value, row.field->size()))
            setField(row.address, *row.field, value);
    }
}

// A table's fields (its tables stay where they are once loaded): every row's own times the factor, written when the
// choice changes; the rows read the first time, once the game has the table (and from='s).
void multiplyTable(const xm::memory::Multiplier& line, MultiplierState& state, float factor)
{
    if (factor == state.applied)
        return;
    if (state.rows.empty()) {
        const auto rows = tableRows(line.table);
        const auto named = line.from ? referencedIds(*line.from) : std::nullopt;
        if (!rows || rows->empty() || (line.from && !named))
            return; // not loaded yet: written once it is
        for (const auto& [id, data] : *rows) {
            if (named && !named->contains(static_cast<std::int64_t>(id)))
                continue;
            for (const xm::memory::TableField& field : line.fields)
                if (const auto own = fieldAt(data + field.at, field); own && !negative(field, *own))
                    state.rows.push_back({data + field.at, &field, *own}); // below 0: a sentinel (-1: for ever), left as it is
        }
    }
    writeRows(state.rows, factor);
    std::atomic_ref(state.applied).store(factor);
    say(std::format("{}: {} rows of {} times {}", line.label, state.rows.size(), line.table, factor));
}

// What a table's field now is of the game's own: the factor of the line that multiplies it in every row, else 1. Any thread.
float factorOn(const std::string& table, std::uint32_t at)
{
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::memory::Multiplier& line = g_manifest->multipliers[i];
        if (line.table == table && !line.from && std::ranges::contains(line.fields, at, &xm::memory::TableField::at))
            return std::atomic_ref(g_multipliers[i].applied).load();
    }
    return xm::modules::kOwnFactor;
}

// The end of an event lasting that many times as long, its own at ×1.
float endAfter(const xm::memory::TimedEvent& event, float factor)
{
    return factor == xm::modules::kOwnFactor ? event.to : event.from + (event.to - event.from) * factor;
}

// The events an events= line changes in those files, as they hold them now.
std::vector<xm::memory::TimedEvent> eventsIn(const std::vector<std::uint64_t>& files, const xm::memory::Multiplier::Events& wanted)
{
    std::vector<xm::memory::TimedEvent> found;
    for (const std::uint64_t file : files) {
        const auto size = file ? readAs<std::uint32_t>(file + xm::memory::kEventsFileSizeAt) : std::nullopt;
        if (!size || *size < xm::memory::kEventsFileHeader || *size > xm::memory::kEventsMostBytes)
            continue;
        std::vector<std::uint8_t> data(*size);
        if (readBytes(file, data.data(), data.size()))
            found.append_range(xm::memory::timedEvents(data, file, wanted.type, wanted.first));
    }
    return found;
}

// An events= line's: each event's end moved so that it lasts that many times as long, its own back at ×1. The files are
// looked at again when the list changes or one no longer holds what was written (a load).
void multiplyEvents(const xm::memory::Multiplier& line, MultiplierState& state, float factor)
{
    // At its own, looked at until each file has its own ends back: one out of the list then comes back with ours.
    const auto givenBack = [](const auto& end) { return end.second.written == end.second.own; };
    if (factor == xm::modules::kOwnFactor && state.applied == factor && std::ranges::all_of(state.ends, givenBack))
        return;
    const auto list = addressOf(line.place);
    std::vector<std::uint64_t> files(line.events->files);
    if (!list || !readBytes(*list, files.data(), files.size() * sizeof(files[0])))
        return; // no character yet
    const auto holds = [&](const xm::memory::TimedEvent& event) { return readAs<float>(event.endAt) == endAfter(event, state.applied); };
    if (files != state.files || !std::ranges::all_of(state.events, holds)) {
        state.files = files;
        state.events = eventsIn(files, *line.events);
        for (xm::memory::TimedEvent& event : state.events)
            if (const auto found = state.ends.find(event.endAt); found != state.ends.end() && event.to == found->second.written)
                event.to = found->second.own;
    } else if (factor == state.applied) {
        return;
    }
    for (const xm::memory::TimedEvent& event : state.events) {
        const float end = endAfter(event, factor);
        if (writeBytes(event.endAt, &end, sizeof(end)))
            state.ends[event.endAt] = {event.to, end};
    }
    state.applied = factor;
    say(std::format("{}: {} animation events times {}", line.label, state.events.size(), factor));
}

void applyMultipliers()
{
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::memory::Multiplier& line = g_manifest->multipliers[i];
        MultiplierState& state = g_multipliers[i];
        const float factor = g_multipliers[switchOf(g_manifest->multipliers, i)].row.factor();
        if (line.events) {
            multiplyEvents(line, state, factor);
            continue;
        }
        if (!line.table.empty()) {
            multiplyTable(line, state, factor);
            continue;
        }
        if (const auto at = addressOf(line.place); at && (freecamera::holds(*at) || menuHoldsAt(*at)))
            continue; // the free camera's hold there, or the open menu's (its own given back when off) is no new value of the game's
        const auto now = valueAt(line.place, xm::memory::Kind::Float);
        if (!now)
            continue; // not made yet (a load): written once it is there
        if (factor == xm::modules::kOwnFactor) {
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
xm::modules::ShownValues g_shown;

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
    g_shown.set(std::move(values));
}

// ---- Amounts (amount lines): the amount typed added to the int there, at each Enter.

// An int plus an amount, kept between 0 (a negative amount takes away what there is, no more) and the int's most.
std::int32_t added(std::int32_t now, int amount)
{
    const long long sum = std::max(0LL, static_cast<long long>(now) + amount);
    return static_cast<std::int32_t>(std::min<long long>(sum, INT32_MAX));
}

void giveAmount(const xm::memory::Amount& line, int count)
{
    const auto now = valueAt(line.place, xm::memory::Kind::Int);
    // Both read before anything is written: the with int never left behind. A negative int is no save's (garbage).
    const auto other = line.with ? valueAt(*line.with, xm::memory::Kind::Int) : std::nullopt;
    const std::int32_t before = now ? static_cast<std::int32_t>(*now) : 0;
    if (!now || before < 0 || (line.with && !other)) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    const std::int32_t after = added(before, count);
    const std::int32_t delta = after - before; // what was really added: none below 0
    if (!setValue(line.place, xm::memory::Kind::Int, static_cast<std::uint32_t>(after)))
        return;
    if (other)
        setValue(*line.with, xm::memory::Kind::Int, static_cast<std::uint32_t>(added(static_cast<std::int32_t>(*other), delta)));
    g_host->notify(std::format("{} {:+}", xm::tr(line.label.c_str()), delta).c_str());
}

void addAmount(const PwHost* host, PwPage* page, const xm::memory::Amount& line)
{
    xm::modules::addAmount(host, page, line.label, line.amount, xm::modules::kGivesAmount, [&line](int count) { giveAmount(line, count); });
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
    return xm::modules::positions::Place{mapName(*area), (*xyz)[0] + columnOf(*area) * size, (*xyz)[1],
                                         (*xyz)[2] + rowOf(*area) * size};
}

// The position line's coordinates of `place`: as they are, or with a located line or tiles, those of now moved by the
// difference between `place` and where the character stands (the two frames differ); none before it stands somewhere.
std::optional<Coordinates> positionOf(const xm::modules::positions::Place& place)
{
    Coordinates xyz{static_cast<float>(place.x), static_cast<float>(place.y), static_cast<float>(place.z)};
    if (g_manifest->located || g_manifest->tile) {
        const auto here = characterPlace(); // in the same frame as `place`
        const auto moved = coordinatesAt(*g_manifest->position);
        if (!here || !moved)
            return std::nullopt;
        const double difference[kCoordinates] = {place.x - here->x, place.y - here->y, place.z - here->z};
        for (std::size_t i = 0; i < kCoordinates; ++i)
            xyz[i] = static_cast<float>((*moved)[i] + difference[i]);
    }
    return xyz;
}

// The mount moved as its rider will be, from `from` to `to`: ridden, it is what holds the rider's place. Only when the
// character is on it: right under it.
void moveMount(const Coordinates& from, const Coordinates& to)
{
    constexpr float kAside = 1, kUnder = 3; // metres
    const auto at = g_manifest->mount ? addressOf(*g_manifest->mount) : std::nullopt;
    auto mount = at ? coordinatesAt(*g_manifest->mount) : std::nullopt;
    if (!mount || std::abs((*mount)[0] - from[0]) > kAside || std::abs((*mount)[1] - from[1]) > kUnder || std::abs((*mount)[2] - from[2]) > kAside)
        return;
    for (std::size_t i = 0; i < kCoordinates; ++i)
        (*mount)[i] += to[i] - from[i];
    writeBytes(*at, mount->data(), sizeof(*mount));
}

// The character's position line set to `to`, its mount with it.
bool setCharacter(const Coordinates& to)
{
    const auto from = coordinatesAt(*g_manifest->position);
    const auto at = addressOf(*g_manifest->position);
    if (!from || !at)
        return false;
    moveMount(*from, to);
    return writeBytes(*at, to.data(), sizeof(to));
}

std::atomic<unsigned> g_moves = 0; // counted: the landing of a move stops at the next one

// The game kept from saving while a character moved lands (the nosave= place): until it stands, a save has its new place in
// the map it left, and the game never finishes loading that. Given back by the last move alone. A bit the game set itself
// is left to it.
void holdSaves(bool hold, unsigned move)
{
    static std::mutex mutex; // the worker's and the landings' threads
    static bool held = false;
    const std::scoped_lock lock(mutex);
    if (g_moves != move)
        return;
    const auto at = held != hold && g_manifest->noSave ? addressOf(*g_manifest->noSave) : std::nullopt;
    std::uint8_t flags = 0;
    if (!at || !readBytes(*at, &flags, sizeof(flags)) || (hold && flags & g_manifest->noSaveBit))
        return;
    flags = static_cast<std::uint8_t>(hold ? flags | g_manifest->noSaveBit : flags & ~g_manifest->noSaveBit);
    if (writeBytes(*at, &flags, sizeof(flags)))
        held = hold;
}

// Until the ground of `place` is in, the character sent there from `from` by move `move` is lifted back as it falls
// (memory/landing); the game kept running meanwhile, the menu's pause aside: still, it would seem held. On a thread of its
// own: a look at each frame, for a few seconds.
void land(const xm::modules::positions::Place& place, xm::modules::positions::Place from, unsigned move)
{
    constexpr auto kLook = std::chrono::milliseconds(16);
    constexpr auto kTaken = std::chrono::seconds(1); // the game has taken a position written, even one that changes nothing
    auto written = std::chrono::steady_clock::now();
    xm::memory::Lander lander(written);
    while (g_moves == move) {
        askGame();
        std::this_thread::sleep_for(kLook);
        const auto now = std::chrono::steady_clock::now();
        const auto here = characterPlace();
        // Its place in the area's frame is the old one until the game's next frame: counted from it, a lift would be done twice.
        const bool old = here == from && now - written < kTaken;
        if (!here || old) {
            if (lander.gone(now))
                break;
            continue;
        }
        const auto next = lander.look(now, place.y - here->y, std::hypot(place.x - here->x, place.z - here->z));
        if (next == xm::memory::Landing::Done)
            break;
        if (next != xm::memory::Landing::Lift)
            continue;
        from = *here, written = now;
        if (const auto lifted = positionOf({place.map, place.x, place.y + xm::memory::kLandingLift, place.z}))
            setCharacter(*lifted);
    }
    holdSaves(false, move);
}

// The character set at `place` (positionOf), then held there until it stands.
bool moveCharacter(const xm::modules::positions::Place& place, std::string& why)
{
    const auto from = characterPlace();
    // On a map of tiles, never in a dungeon: the character moved there is taken for the open world's at that place, and
    // the dungeon unloads around it (2026-12-14).
    if (const auto area = valueAt(*g_manifest->area, xm::memory::Kind::Int);
        from && area && g_manifest->tile && !g_manifest->worldMaps.empty() && !g_manifest->drawsMap(*area >> kMapShift)) {
        why = "the game cannot move the character in a dungeon";
        return false;
    }
    const auto xyz = positionOf(place);
    if (from && xyz) {
        const unsigned move = ++g_moves;
        holdSaves(true, move);
        if (setCharacter(*xyz)) {
            askGame(); // its place in the area's frame follows only once the game runs: the next move counts from it
            std::thread(land, place, *from, move).detach();
            return true;
        }
        holdSaves(false, move);
    }
    why = "the character is not there yet";
    return false;
}

// The markers the player set on the game's map (the map marker line), the last one set first, each in the first worldmap
// line's map, at the character's height (the map gives none).
std::vector<xm::modules::positions::Place> mapMarkers()
{
    struct Entry {
        std::int32_t number;
        float x, y;
        std::uint32_t layer;
    };
    const auto& line = g_manifest->mapMarker;
    const auto at = line ? addressOf(line->list) : std::nullopt;
    const auto here = at ? characterPlace() : std::nullopt;
    std::vector<Entry> entries(here ? line->count : 0);
    if (entries.empty() || !readBytes(*at, entries.data(), entries.size() * sizeof(Entry)))
        return {};
    std::erase_if(entries, [&](const Entry& entry) { return entry.number < 0 || entry.layer != line->layer; });
    std::ranges::sort(entries, std::greater{}, &Entry::number);
    std::vector<xm::modules::positions::Place> places;
    for (const Entry& entry : entries)
        places.push_back({mapName(g_manifest->worldMaps.front().area << kMapShift), line->x + entry.x, here->y, line->z - entry.y});
    return places;
}

// A place of the Map tab's as a saved position's.
xm::modules::positions::Place placeAt(const worldmap::Where& where)
{
    return {mapName(where.area), where.x, where.y, where.z};
}

// Where the overlay sees `place`; none on another map than the character's.
std::optional<std::array<double, 3>> seenAt(const xm::modules::positions::Place& place)
{
    const auto here = characterPlace();
    const auto xyz = here && here->map == place.map ? positionOf(place) : std::nullopt;
    return xyz && g_manifest->camera ? std::optional(marks::onPage(*xyz)) : std::nullopt;
}

// To the last marker set: the known place nearest to it, for the ground there.
void goToMarker(void*)
{
    later([] {
        const auto markers = mapMarkers();
        if (markers.empty()) {
            g_host->notify(xm::tr("No marker on the map"));
            return;
        }
        const auto nearest = worldmap::nearestPlace(markers.front().x, markers.front().z);
        if (!nearest) {
            g_host->notify(xm::tr("The map is being read: try again in a moment"));
            return;
        }
        xm::modules::positions::teleport(placeAt(nearest->where), nearest->name);
    });
}

// A save is in: the character stands somewhere (without a position line, as soon as the game runs).
bool saveLoaded()
{
    return !g_manifest->position || characterPlace().has_value();
}

// The title screen (title line) told to the menu, for its logo: no save's number there, and no character. Both: a travel
// or a death takes the character away for a while, a new game's number starts at 0. Nothing said while it cannot be read.
void tellTitle()
{
    static xm::modules::TitleState title;
    if (const auto number = g_manifest->title ? valueAt(*g_manifest->title, xm::memory::Kind::Int) : std::nullopt)
        title.tell(g_host, *number == 0 && !saveLoaded());
}

// ---- Write buttons (write lines): the line's numbers written at its place once, by the worker.

void writeNow(const xm::memory::Write& line, bool again)
{
    const auto place = addressOf(line.place);
    if (!place || !saveLoaded()) {
        if (!again)
            g_host->notify(xm::tr("Load a save first"));
        return;
    }
    for (const xm::memory::SummonField& field : line.fields)
        if (!writeBytes(*place + field.at, &field.number, xm::memory::sizeOf(field.kind)))
            say(std::format("{}: field {:X} not written", line.label, field.at));
    askGame();
}

void addWrites(const PwHost* host, PwPage* page, bool world)
{
    static std::vector<xm::memory::Write> lines[2]; // this page's, apart: the page's own (never changed once built)
    auto& here = lines[world ? 1 : 0];
    for (const xm::memory::Write& line : g_manifest->writes)
        if (line.world == world)
            here.push_back(line);
    // The world the player is in: no character while a save, a travel or a death loads.
    const auto inWorld = [] { return std::uint64_t{saveLoaded()}; };
    xm::modules::addActions(host, page, here, inWorld, [](const std::string& label) { return describedOr(label, "Done once, now."); },
                            [](const xm::memory::Write& line, bool again) { later([&line, again] { writeNow(line, again); }); });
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
    if (failed)
        xm::modules::sayRefused(g_host, button.label);
    else
        g_host->notify(xm::tr(button.label.c_str()));
}

// Buttons calling a game function on its thread (flags and talk lines): `run` for the line, once the tick is detoured.
template <typename Line, void (*Run)(const Line&)>
void addGameThreadButtons(const PwHost* host, const std::vector<Line>& lines)
{
    for (const Line& button : lines) {
        PwPage* page = host->page(host->root, button.world ? "World" : "Player");
        host->action(page, button.label.c_str(), [](void* user) {
            const auto* line = static_cast<const Line*>(user);
            if (!tickHooked()) { // onGameThread would run it on the worker, beside the game's thread
                g_host->notify(xm::tr("Load a save first"));
                return;
            }
            onGameThread([line] { Run(*line); });
        }, const_cast<Line*>(&button));
        host->describe(page, describedOr(button.label, "Done through the game's own functions."));
    }
}

// ---- Talk buttons (talk lines): the game's dispatcher of talk events (an NPC's conversation's commands: open the
// chest, a shop...) called on its thread with an event of ours, as The Grand Archives' table does (tga/ezstate.h):
// the dispatcher reads the event's id and numbers through the event's table of functions, and the talk it belongs to
// through a talk event (no character: handle -1; +player: the player's, which selling needs).

struct TalkArg {           // the game's argument: its value, then its kind
    std::uint64_t value = 0;
    std::int32_t kind = 0; // 1 a float, 2 an int
};
constexpr std::int32_t kTalkFloat = 1, kTalkInt = 2;
struct TalkEventOfOurs {   // what the dispatcher reads: a table of functions, then (ours) the arguments
    const void* const* functions = nullptr;
    TalkArg* args = nullptr;
    int count = 0;         // the event's id is the first argument
};
void talkEventNothing(TalkEventOfOurs*) {}
int talkEventId(TalkEventOfOurs* event) { return event->count ? static_cast<int>(event->args[0].value) : 0; }
int talkEventCount(TalkEventOfOurs* event) { return event->count; }
TalkArg g_noTalkArg; // what an index past the line's numbers reads: 0, no kind (never past our arguments)
TalkArg* talkEventArg(TalkEventOfOurs* event, int index)
{
    if (index < 0 || index >= event->count)
        return &(g_noTalkArg = {});
    return event->args + index;
}
// Its destructor, an unknown one, the id, the count, an argument.
const void* const kTalkEventFunctions[] = {reinterpret_cast<const void*>(&talkEventNothing), reinterpret_cast<const void*>(&talkEventNothing),
                                           reinterpret_cast<const void*>(&talkEventId), reinterpret_cast<const void*>(&talkEventCount),
                                           reinterpret_cast<const void*>(&talkEventArg)};

// The talk the event belongs to, zeroed but for the character's handle and the menu job's links (the game's layout).
constexpr std::size_t kTalkFieldSize = 0x38, kTalkFieldHandle = 0x30;
constexpr std::size_t kTalkInsSize = 0xA0, kTalkInsHandle = 0x40, kTalkInsMenuJob = 0x98;
constexpr std::size_t kMenuJobSize = 0x20, kMenuJobParent = 0x18;
constexpr std::uint64_t kNoCharacter = ~0ULL;
constexpr std::size_t kMostTalkArgs = 1 + xm::memory::kMostTalkNumbers; // the event's id and the line's numbers
struct TalkObjects {
    std::uint64_t field[kTalkFieldSize / sizeof(std::uint64_t)]; // 8-byte words: the game's pointers are aligned
    std::uint64_t talk[kTalkInsSize / sizeof(std::uint64_t)];
    std::uint64_t menuJob[kMenuJobSize / sizeof(std::uint64_t)];
    struct {
        const void* functions;
        void* field;
        void* talk;
        std::uint32_t popup;
    } talkEvent;
    TalkArg args[kMostTalkArgs];
    TalkEventOfOurs event;
};
// The game's thread only (talk buttons run there); each kept, not freed: a menu it opened may point to it (a deque:
// they stay where they are). shortcut: one small block per press for the session, bound it if a page sends many.
std::deque<TalkObjects> g_talks;

using TalkDispatch = void (*)(void* talkEvent, void* event);

// The call, an exception in it caught (no C++ object here: __try allows none).
bool callTalk(TalkDispatch dispatch, void* talkEvent, void* event)
{
    __try {
        dispatch(talkEvent, event);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void runTalk(const xm::memory::Manifest::TalkButton& button)
{
    const std::uintptr_t code = baseNamed(button.function);
    if (!code || !saveLoaded()) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    const auto word = [](std::size_t offset) { return offset / sizeof(std::uint64_t); };
    std::uint64_t handle = kNoCharacter;
    if (button.player) {
        const auto at = addressOf(*g_manifest->talkHandle);
        if (!at || !readBytes(*at, &handle, sizeof handle)) {
            g_host->notify(xm::tr("Load a save first"));
            return;
        }
    }
    TalkObjects& t = g_talks.emplace_back(); // new each time: a menu an earlier talk opened may still point to its own
    t.field[word(kTalkFieldHandle)] = handle;
    t.talk[word(kTalkInsHandle)] = handle;
    t.talk[word(kTalkInsMenuJob)] = reinterpret_cast<std::uintptr_t>(t.menuJob);
    t.menuJob[word(kMenuJobParent)] = reinterpret_cast<std::uintptr_t>(t.talk);
    t.talkEvent = {nullptr, t.field, t.talk, 0};
    t.args[0] = {static_cast<std::uint32_t>(button.event), kTalkInt};
    for (std::size_t i = 0; i < button.args.size() && i + 1 < kMostTalkArgs; ++i) {
        const auto& arg = button.args[i];
        t.args[i + 1] = {arg.bits, arg.real ? kTalkFloat : kTalkInt};
    }
    t.event = {kTalkEventFunctions, t.args, static_cast<int>(std::min(button.args.size() + 1, kMostTalkArgs))};
    const bool done = callTalk(reinterpret_cast<TalkDispatch>(code), &t.talkEvent, &t.event);
    say(std::format("talk {}: event {} {}", button.label, button.event, done ? "sent" : "failed"));
    if (!done)
        xm::modules::sayRefused(g_host, button.label);
}

constexpr auto kPass = std::chrono::milliseconds(250);

// Whether a +menuopen line is in the game now.
bool menuLineApplied()
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i)
        if (g_manifest->holds[i].menuOpen && g_held[i].given)
            return true;
    for (std::size_t i = 0; i < g_manifest->patches.size(); ++i)
        if (g_manifest->patches[i].menuOpen && g_patches[i].applied)
            return true;
    return false;
}

// ---- Regenerations (regen lines): while a rate is chosen, the int raised toward its most by that percent of it a
// second, at each pass; the fractions kept from pass to pass (a small rate of a small most is under 1 a pass).

struct RegenState {
    int chosen = 0;                    // the menu's choice, 0 Off (read through atomic_ref)
    double carry = 0;                  // the fraction not written yet (the worker's)
    std::vector<std::string> names;    // the options' texts, kept for the host
    std::vector<const char*> options;
};
std::unique_ptr<RegenState[]> g_regens;

void applyRegens()
{
    constexpr double kPercent = 100.0;
    const double seconds = std::chrono::duration<double>(kPass).count();
    for (std::size_t i = 0; i < g_manifest->regens.size(); ++i) {
        const xm::memory::Regen& line = g_manifest->regens[i];
        RegenState& state = g_regens[i];
        const int chosen = std::atomic_ref(state.chosen).load();
        const auto at = chosen > 0 ? addressOf(line.place) : std::nullopt;
        const auto now = at ? readAs<std::int32_t>(*at) : std::nullopt;
        const auto most = at ? readAs<std::int32_t>(*at + line.max) : std::nullopt;
        if (!now || !most || *now <= 0 || *now >= *most) { // off, not made yet, dead, or full
            state.carry = 0;
            continue;
        }
        state.carry += *most * line.percents[static_cast<std::size_t>(chosen - 1)] / kPercent * seconds;
        const auto whole = static_cast<std::int32_t>(state.carry);
        if (whole < 1)
            continue;
        state.carry -= whole;
        const std::int32_t raised = std::min(*most, *now + whole);
        writeBytes(*at, &raised, sizeof(raised));
    }
}

void work()
{
    setWorkerThread();
    findAllBases(applyPatches); // a patch acting as the game starts does not wait for a base missing elsewhere
    hookTick();
    catalog::hookSummonKeep();
    auto nextShown = std::chrono::steady_clock::now();
    for (;;) {
        xm::modules::g_work.runAll();
        dropStaleGameJobs();
        catalog::pass();
        g_menuHolds = g_host->menuOpen() && !gameAsked();
        applyHolds();
        applyHoldMaxes();
        applyRegens();
        applyPatches();
        g_paused = menuLineApplied();
        applyRaises();
        applyFieldOfView();
        applyMultipliers();
        if (const auto now = std::chrono::steady_clock::now(); now >= nextShown) {
            nextShown = now + kShownEvery;
            readShown();
            tellTitle();
        }
        std::this_thread::sleep_for(kPass);
    }
}

// The switches of lines whose label makes one switch (raise and patch lines): the first line of each label gives it, on
// the page `pageOf` gives for it.
template <typename Line, typename State, typename PageOf>
void addLabelSwitches(const PwHost* host, PageOf pageOf, const std::vector<Line>& lines, State* states)
{
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (switchOf(lines, i) != i)
            continue; // its label's switch already given
        const std::string& label = lines[i].label;
        PwPage* page = pageOf(lines[i]);
        host->toggle(page, label.c_str(), &states[i].on);
        host->describe(page, describedOr(label, xm::modules::kHeldLine));
    }
}

// Whether a line of the manifest is on the World page.
bool hasWorldPage(const xm::memory::Manifest& manifest)
{
    return manifest.position || std::ranges::any_of(manifest.multipliers, &xm::memory::Multiplier::world) ||
           std::ranges::any_of(manifest.flagButtons, &xm::memory::Manifest::FlagButton::world) ||
           std::ranges::any_of(manifest.talkButtons, &xm::memory::Manifest::TalkButton::world) ||
           std::ranges::any_of(manifest.patches, &xm::memory::CodePatch::world) ||
           std::ranges::any_of(manifest.holds, &xm::memory::Hold::world) || std::ranges::any_of(manifest.writes, &xm::memory::Write::world);
}

// The rows of one kind of line, on the Player page or (`world`) the World page; their states made before.
void addHolds(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i) {
        const std::string& label = g_manifest->holds[i].label;
        if (g_manifest->holds[i].world != world || std::ranges::contains(g_manifest->patches, label, &xm::memory::CodePatch::label))
            continue; // a patch line's switch (addPages)
        host->toggle(page, label.c_str(), &g_held[i].on);
        host->describe(page, describedOr(label, xm::modules::kHeldLine));
    }
}

void addMultipliers(const PwHost* host, PwPage* page, bool world)
{
    for (std::size_t i = 0; i < g_manifest->multipliers.size(); ++i) {
        const xm::memory::Multiplier& line = g_manifest->multipliers[i];
        if (line.world != world || switchOf(g_manifest->multipliers, i) != i)
            continue;
        g_multipliers[i].row.add(host, page, line.label, line.factors);
        host->describe(page, describedOr(line.label, xm::modules::kFactorChoiceLine));
    }
}

void addRegens(const PwHost* host, PwPage* player)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    g_regens = std::make_unique<RegenState[]>(manifest.regens.size());
    for (std::size_t i = 0; i < manifest.regens.size(); ++i) {
        RegenState& state = g_regens[i];
        state.names = xm::modules::rateNames(manifest.regens[i].percents);
        for (const std::string& name : state.names)
            state.options.push_back(name.c_str());
        host->choice(player, manifest.regens[i].label.c_str(), &state.chosen, state.options.data(), static_cast<int>(state.options.size()));
        host->describe(player, describedOr(manifest.regens[i].label, ""));
    }
}

void addHoldMaxes(const PwHost* host, PwPage* player)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    g_heldMax = std::make_unique<HoldMaxState[]>(manifest.holdMaxes.size());
    for (std::size_t i = 0; i < manifest.holdMaxes.size(); ++i) {
        const std::string& label = manifest.holdMaxes[i].label;
        host->toggle(player, label.c_str(), &g_heldMax[i].on);
        host->describe(player, describedOr(label, "Kept at its most while on, after each load too."));
    }
}

void addPages(const PwHost* host)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    PwPage* player = xm::modules::playerPage(host, manifest.game, manifest.sections);
    g_shown.add(host, player, manifest.shows);
    for (const xm::memory::Amount& amount : manifest.amounts)
        addAmount(host, player, amount);
    g_held = std::make_unique<HeldState[]>(manifest.holds.size());
    addHolds(host, player, false);
    addRegens(host, player);
    addHoldMaxes(host, player);
    addWrites(host, player, false);
    g_patches = std::make_unique<PatchState[]>(manifest.patches.size());
    const auto patchPage = [&](const xm::memory::CodePatch& patch) {
        return patch.pausewand ? host->page(host->root, "Pausewand") : patch.world ? host->page(host->root, "World") : player;
    };
    addLabelSwitches(host, patchPage, manifest.patches, g_patches.get());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i)
        if (const auto patch = std::ranges::find(manifest.patches, manifest.holds[i].label, &xm::memory::CodePatch::label); patch != manifest.patches.end())
            g_held[i].follows = &g_patches[static_cast<std::size_t>(patch - manifest.patches.begin())].on;
    g_raised = std::make_unique<RaiseState[]>(manifest.raises.size());
    addLabelSwitches(host, [&](const xm::memory::Raise&) { return player; }, manifest.raises, g_raised.get());
    if (!manifest.kill.empty())
        marks::addKill(host, player);
    g_multipliers = std::make_unique<MultiplierState[]>(manifest.multipliers.size());
    addMultipliers(host, player, false);
    if (!hasWorldPage(manifest))
        return;
    PwPage* world = xm::modules::worldPage(host, manifest.sections);
    addMultipliers(host, world, true);
    addHolds(host, world, true);
    addWrites(host, world, true);
    if (manifest.position)
        xm::modules::positions::add(*host, world, xm::modules::gameFile("teleport", manifest.exe),
                                    {characterPlace, moveCharacter, later});
    if (manifest.mapMarker) {
        host->action(world, "Go to the map marker", goToMarker, nullptr);
        host->describe(world, xm::tr("To the known place nearest the marker set on the game's map: a travel point, a treasure. The toast says how far."));
    }
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    g_manifest = xm::modules::startModule(host, "memory ", xm::memory::parseManifest, xm::modules::engineIs("engine memory"));
    if (!g_manifest)
        return false;
    xm::modules::sayIfUpdated(host, xm::modules::executablePath(), g_manifest->build);
    // Before the rows that read it and the worker that writes it.
    makeBases();
    addPages(host);
    if (g_manifest->fov)
        xm::modules::fov::addRow(host);
    addGameThreadButtons<xm::memory::Manifest::FlagButton, setFlags>(host, g_manifest->flagButtons);
    addGameThreadButtons<xm::memory::Manifest::TalkButton, runTalk>(host, g_manifest->talkButtons);
    catalog::addPages(host, saveLoaded);
    if (g_manifest->characters) // the Overlay page; a camera line alone serves the free camera
        marks::start(host, saveLoaded, [] {
            std::vector<std::array<double, 3>> seen;
            for (const auto& marker : mapMarkers())
                if (const auto at = seenAt(marker))
                    seen.push_back(*at);
            return seen;
        });
    worldmap::add(host, host->root, // a tab of its own, below the Overlay's
                  {[]() -> std::optional<worldmap::Where> {
                       const auto xyz = coordinatesAt(g_manifest->located ? *g_manifest->located : *g_manifest->position);
                       const auto area = valueAt(*g_manifest->area, xm::memory::Kind::Int);
                       return xyz && area ? std::optional(worldmap::Where{*area, (*xyz)[0], (*xyz)[1], (*xyz)[2]}) : std::nullopt;
                   },
                   []() -> std::optional<std::array<double, 3>> {
                       const auto xyz = g_manifest->camera ? coordinatesAt(*g_manifest->position) : std::nullopt;
                       return xyz ? std::optional(marks::onPage(*xyz)) : std::nullopt;
                   },
                   [](const worldmap::Where& where, std::string& why) {
                       return moveCharacter(placeAt(where), why);
                   },
                   [](const worldmap::Where& where) -> std::optional<std::array<double, 3>> {
                       return seenAt(placeAt(where)); // another map: no way to it
                   },
                   later, factorOn});
    freecamera::start(host);
    std::thread(work).detach();
    return true;
}
