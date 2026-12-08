// The manifest's tablescale lines. Every second, on the holder's thread (memory only, a few rows per table), each row's
// field is written from the game's own value, kept the first time it is seen: times the slider's factor while it is
// off 1, given back once when it comes back to 1.

#include "tables.hpp"

#include "core/i18n.hpp"
#include "descriptions.hpp"
#include "objects.hpp"

#include <pausewand.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>

namespace tables {
namespace {

const PwHost* g_host = nullptr;
constexpr std::size_t kFieldSize = 4;         // an IntProperty's or a FloatProperty's bytes

// One line: its table and field, and the slider it follows (shared by the lines of its label).
struct Table {
    xm::ManifestTableScale line; // a copy: the manifest is not kept
    float* factor = nullptr;
    std::uintptr_t table = 0;       // the DataTable loaded, 0 until it is
    std::int32_t tableIndex = -1;   // its slot in the object table: another object there means it was unloaded
    std::unordered_map<std::uintptr_t, double> own; // each row's own value, by where the field is
    bool written = false;           // values of ours are in the game
    unsigned long long missedAt = 0; // when it was last looked for in vain: each look loads through the engine
    std::string told;               // the last thing said in the log, said again only when it changes
};

std::deque<Table> g_tables;
std::deque<float> g_factors; // the sliders: the menu points to them

void say(Table& table, std::string text)
{
    if (text != table.told)
        g_host->log(g_host, (table.told = std::move(text)).c_str());
}

// The table, loaded once and kept while it lives (a collected one's memory may still show its index); 0 if it cannot be (said in the log).
std::uintptr_t tableOf(const xm::unreal::Reader& ue, Table& table)
{
    if (table.table && objects::alive(ue, *g_host, table.table, table.tableIndex))
        return table.table;
    constexpr unsigned long long kLookAgainMs = 10000;
    if (table.missedAt && GetTickCount64() - table.missedAt < kLookAgainMs)
        return 0;
    table.table = objects::loadAsset(ue, *g_host, table.line.table, false);
    table.missedAt = table.table ? 0 : GetTickCount64();
    table.tableIndex = table.table ? objects::indexOf(*g_host, table.table) : -1;
    table.own.clear(); // another table object: its rows are its own
    if (!table.table)
        say(table, std::format("tablescale {}: not loaded", table.line.table));
    return table.table;
}

// One row's field at its own value (kept the first time it is read) times `factor`: true when it was written.
bool writeField(Table& table, std::uintptr_t at, bool isInt, float factor)
{
    std::int32_t whole = 0;
    float real = 0;
    if (!g_host->read(at, isInt ? static_cast<void*>(&whole) : &real, kFieldSize))
        return false;
    const double own = table.own.try_emplace(at, isInt ? static_cast<double>(whole) : real).first->second;
    const double wanted = own * factor;
    if (!isInt) {
        const auto value = static_cast<float>(wanted);
        return value != real && g_host->write(at, &value, kFieldSize);
    }
    // clamped: a product past the int's range would wrap to a negative amount
    const double kept = std::clamp(wanted, static_cast<double>(std::numeric_limits<std::int32_t>::min()),
                                   static_cast<double>(std::numeric_limits<std::int32_t>::max()));
    const auto value = static_cast<std::int32_t>(std::llround(kept));
    return value != whole && g_host->write(at, &value, kFieldSize);
}

void work(const xm::unreal::Reader& ue, Table& table)
{
    const float factor = std::atomic_ref(*table.factor).load();
    const bool on = xm::offOne(factor, table.line.step);
    if (!on && !table.written)
        return;
    const std::uintptr_t object = tableOf(ue, table);
    if (!object)
        return;
    const std::uintptr_t rowStruct = objects::follow(ue, *g_host, object, std::string_view("RowStruct"));
    const auto field = rowStruct ? objects::fieldOf(ue, rowStruct, table.line.field) : std::nullopt;
    const bool isInt = field && field->type == "IntProperty", isFloat = field && field->type == "FloatProperty";
    if (!isInt && !isFloat)
        return say(table, std::format("tablescale {}: no int or float field {}", table.line.table, table.line.field));
    const auto rows = objects::tableRows(ue, *g_host, object);
    const float applied = on ? factor : 1.0f; // back at 1: the game's own given back
    std::size_t written = 0;
    for (const objects::TableRow& row : rows)
        written += writeField(table, row.row + static_cast<std::uintptr_t>(field->offset), isInt, applied);
    table.written = on;
    say(table, std::format("tablescale {} {}: {} rows, x{}, {} written", table.line.table, table.line.field, rows.size(), applied, written));
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestTableScale>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    std::unordered_map<std::string, float*> sliders; // by label: lines of one label share it
    for (const xm::ManifestTableScale& line : lines) {
        auto [slider, added] = sliders.try_emplace(line.label, nullptr);
        if (added) {
            slider->second = &g_factors.emplace_back(1.0f);
            host->slider(page, line.label.c_str(), slider->second, static_cast<float>(line.lowest), static_cast<float>(line.highest),
                         static_cast<float>(line.step));
            host->describe(page, descriptions::of(line.label, xm::later("At 1, the game's own; the game keeps the number set.").c_str()));
        }
        g_tables.push_back({.line = line, .factor = slider->second});
    }
    objects::everySecond(holder, [](const xm::unreal::Reader& ue, std::uintptr_t) {
        for (Table& table : g_tables)
            work(ue, table);
    });
}

} // namespace tables
