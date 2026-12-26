// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Player page's rows, from every part of the module (values, calls, sets, blocks, enemies), given to the menu in one
// order: the character's values, then what is done once (buttons, an amount to type), then the switches and factors;
// within each, as the manifest's order lines say, the rows they do not name after in the order they came.

#include "rows.hpp"

#include "../common/action_choice.hpp"
#include "../common/page_rows.hpp"

#include <pausewand.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace rows {
namespace {

// A row's group on the page, in this order.
enum Kind { kValue, kOnce, kSwitch }; // a value shown; a button or a text; a switch

struct Row {
    Kind kind = kValue;
    std::string label;
    std::function<void(const PwHost&, PwPage*)> add;
    std::optional<std::string> description;
};

const PwHost* g_real = nullptr;
PwHost g_recorder{};
std::vector<Row> g_rows;
std::vector<Row> g_world; // the ones the manifest's world lines send to the World page, in the same order
std::unordered_set<std::string> g_switchChoices; // the choices that go with the switches (asSwitch)
std::map<std::string, std::string> g_picks;       // a button label -> its pick (picks())
void (*g_runPicked)(void*, bool) = nullptr;       // a pick's button, done
std::uint64_t (*g_worldNow)() = nullptr;          // the world the player is in
bool (*g_lost)(void*) = nullptr;                  // whether the game put another in a pick's button's place
// A pick's options as the buttons came, and the labels of those buttons (where the row goes: the World page if they do).
struct Picked {
    std::vector<xm::modules::ChoiceAction> actions;
    std::vector<std::string> labels;
};
std::map<std::string, std::shared_ptr<Picked>> g_picked; // by pick
// The rows there were when a pick's option was last recorded: a describe line while still so is the option's, not the
// last row's (any row recorded since makes it that row's).
std::size_t g_rowsAtPick = SIZE_MAX;

// A row, with its line, on `page` of the real host.
void add(const Row& row, PwPage* page)
{
    row.add(*g_real, page);
    if (row.description)
        g_real->describe(page, row.description->c_str());
}

} // namespace

// A host like the module's, whose Player page rows are kept for later; anything else goes through.
const PwHost* recorder(const PwHost* real)
{
    g_real = real;
    std::memcpy(&g_recorder, real, std::min<std::size_t>(real->size, sizeof(PwHost)));
    g_recorder.log = [](const PwHost*, const char* text) { g_real->log(g_real, text); };
    g_recorder.info = [](PwPage*, const char* label, void (*value)(void*, char*, std::size_t), void* user) {
        g_rows.push_back({kValue, label, [label = std::string(label), value, user](const PwHost& h, PwPage* p) { h.info(p, label.c_str(), value, user); }});
    };
    g_recorder.action = [](PwPage*, const char* label, void (*run)(void*), void* user) {
        if (const auto picked = g_picks.find(label); picked != g_picks.end()) {
            auto& group = g_picked[picked->second];
            const xm::syntax::Pick* pick = xm::syntax::pickNamed(picked->second);
            if (!group && pick) { // its row, where its first button is
                group = std::make_shared<Picked>();
                g_rows.push_back({kOnce, pick->label, [group, pick = *pick](const PwHost& h, PwPage* p) {
                                      xm::modules::addActionChoice(&h, p, pick, group->actions, g_worldNow);
                                  }});
            }
            if (group) {
                group->actions.push_back({label, [user](bool again) { g_runPicked(user, again); }});
                if (g_lost)
                    group->actions.back().lost = [user] { return g_lost(user); };
                group->labels.push_back(label);
            }
            g_rowsAtPick = g_rows.size();
            return;
        }
        g_rows.push_back({kOnce, label, [label = std::string(label), run, user](const PwHost& h, PwPage* p) { h.action(p, label.c_str(), run, user); }});
    };
    g_recorder.text = [](PwPage*, const char* label, char* buffer, std::size_t size, void (*changed)(void*), void* user) {
        g_rows.push_back({kOnce, label, [label = std::string(label), buffer, size, changed, user](const PwHost& h, PwPage* p) {
                              h.text(p, label.c_str(), buffer, size, changed, user);
                          }});
    };
    g_recorder.toggle = [](PwPage*, const char* label, bool* value) {
        g_rows.push_back({kSwitch, label, [label = std::string(label), value](const PwHost& h, PwPage* p) { h.toggle(p, label.c_str(), value); }});
    };
    g_recorder.slider = [](PwPage*, const char* label, float* value, float min, float max, float step) { // a scale line's
        g_rows.push_back({kSwitch, label, [label = std::string(label), value, min, max, step](const PwHost& h, PwPage* p) {
                              h.slider(p, label.c_str(), value, min, max, step);
                          }});
    };
    g_recorder.choice = [](PwPage*, const char* label, int* value, const char* const* names, int count) { // a choice line's
        g_rows.push_back({g_switchChoices.contains(label) ? kSwitch : kOnce, label,
                          [label = std::string(label), value, options = std::vector<std::string>(names, names + count)](const PwHost& h, PwPage* p) {
                              xm::modules::addChoice(&h, p, label, value, options);
                          }});
    };
    g_recorder.factor = [](PwPage*, const char* label, float* value, const float* steps, int count) { // a multiplier's
        g_rows.push_back({g_switchChoices.contains(label) ? kSwitch : kOnce, label,
                          [label = std::string(label), value, steps = std::vector<float>(steps, steps + count)](const PwHost& h, PwPage* p) {
                              h.factor(p, label.c_str(), value, steps.data(), static_cast<int>(steps.size()));
                          }});
    };
    g_recorder.describe = [](PwPage*, const char* text) {
        if (!g_rows.empty() && g_rows.size() != g_rowsAtPick)
            g_rows.back().description = text;
    };
    return &g_recorder;
}

void picks(const std::map<std::string, std::string>& byLabel, void (*run)(void* user, bool again), std::uint64_t (*world)(),
           bool (*lost)(void* user))
{
    g_picks = byLabel;
    g_runPicked = run;
    g_worldNow = world;
    g_lost = lost;
}

void asSwitch(const std::string& label)
{
    g_switchChoices.insert(label);
}

// The rows kept, on `page` of the real host; those named by `world` kept for the World page.
void show(PwPage* page, const std::vector<std::string>& order, const std::vector<std::string>& world)
{
    const auto rank = [&](const Row& row) {
        const auto named = std::ranges::find(order, row.label);
        return std::pair(row.kind, named - order.begin()); // not named: order.size(), after the named ones
    };
    std::ranges::stable_sort(g_rows, {}, rank);
    // A pick's row goes where its buttons go.
    const auto onWorld = [&](const Row& row) {
        for (const auto& [pick, group] : g_picked)
            if (const xm::syntax::Pick* shown = xm::syntax::pickNamed(pick); shown && row.label == shown->label)
                return std::ranges::any_of(group->labels, [&](const std::string& label) { return std::ranges::find(world, label) != world.end(); });
        return std::ranges::find(world, row.label) != world.end();
    };
    for (Row& row : g_rows)
        if (onWorld(row))
            g_world.push_back(std::move(row));
        else
            add(row, page);
    g_rows.clear();
}

void showWorld(PwPage* world, bool values)
{
    for (const Row& row : g_world)
        if ((row.kind == kValue) == values)
            add(row, world);
}

} // namespace rows
