// The Player page's rows, from every part of the module (values, calls, sets, blocks, enemies), given to the menu in one
// order: the character's values, then what is done once (buttons, an amount to type), then the switches and factors;
// within each, as the manifest's order lines say, the rows they do not name after in the order they came.

#include "rows.hpp"

#include <pausewand.h>

#include <algorithm>
#include <cstring>
#include <functional>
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
    g_recorder.choice = [](PwPage*, const char* label, int* value, const char* const* names, int count) { // a choice line's, or a factor's
        g_rows.push_back({g_switchChoices.contains(label) ? kSwitch : kOnce, label, [label = std::string(label), value, names, count](const PwHost& h, PwPage* p) {
                              h.choice(p, label.c_str(), value, names, count);
                          }});
    };
    g_recorder.describe = [](PwPage*, const char* text) {
        if (!g_rows.empty())
            g_rows.back().description = text;
    };
    return &g_recorder;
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
    for (Row& row : g_rows)
        if (std::ranges::find(world, row.label) != world.end())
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
