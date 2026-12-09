#include "factor_rows.hpp"

#include "core/i18n.hpp"
#include "descriptions.hpp"
#include "rows.hpp"
#include "../common/factor_choice.hpp"

#include <pausewand.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

namespace factor_rows {
namespace {

constexpr DWORD kFollowEveryMs = 100; // how soon a factor chosen reaches the value its code reads

struct Row {
    xm::modules::FactorChoice choice;
    int chosen = 0;        // the menu's (read through atomic_ref)
    float* value = nullptr; // the code's (written through atomic_ref)
};

std::mutex g_lock;       // guards g_rows: rows are added while the follower runs
std::deque<Row> g_rows;  // a deque: a row never moves, the host points into it

// A regen's rates and their texts: kept for as long as the module lives, the host points to them.
struct Rates {
    std::vector<float> percents; // 0 first: Off
    std::vector<std::string> names;
    std::vector<const char*> options;
    int chosen = 0;              // the menu's (read through atomic_ref)
    float* value = nullptr;      // the holder's (written through atomic_ref)
};
std::deque<Rates> g_rates; // guarded by g_lock

void follow(); // the thread that keeps every row's value at its choice

} // namespace

void addRates(const PwHost* host, PwPage* page, const std::string& label, float* value, const std::vector<double>& rates)
{
    rows::asSwitch(label);
    std::lock_guard lock(g_lock);
    Rates& row = g_rates.emplace_back();
    row.value = value;
    row.percents.push_back(0.0f);
    // In English, translated when shown (and kept so in the player's settings, whatever the language).
    row.names.push_back("Off");
    for (const double rate : rates) {
        row.percents.push_back(static_cast<float>(rate));
        row.names.push_back(xm::later("{}% a second", rate));
    }
    for (const std::string& name : row.names)
        row.options.push_back(name.c_str());
    host->choice(page, label.c_str(), &row.chosen, row.options.data(), static_cast<int>(row.options.size()));
    host->describe(page, descriptions::of(label, ""));
    if (g_rows.size() + g_rates.size() == 1)
        follow();
}

void addSlider(const PwHost* host, PwPage* page, const std::string& label, float* value, double lowest, double highest, double step)
{
    host->slider(page, label.c_str(), value, static_cast<float>(lowest), static_cast<float>(highest), static_cast<float>(step));
    host->describe(page, descriptions::of(label, xm::later("At 1, the game's own; the game keeps the number set.").c_str()));
}

void add(const PwHost* host, PwPage* page, const std::string& label, float* value, double lowest, double highest, double step)
{
    rows::asSwitch(label);
    std::lock_guard lock(g_lock);
    Row& row = g_rows.emplace_back();
    row.value = value;
    row.choice.add(host, page, label, &row.chosen, xm::modules::rangeFactors(lowest, highest, step));
    host->describe(page, descriptions::of(label, xm::later("At ×1, the game's own; the game keeps the factor chosen.").c_str()));
    if (g_rows.size() + g_rates.size() == 1)
        follow();
}

namespace {

void follow()
{
    std::thread([] {
        for (;; Sleep(kFollowEveryMs)) {
            std::lock_guard lock(g_lock);
            for (Row& row : g_rows)
                std::atomic_ref(*row.value).store(row.choice.factor(std::atomic_ref(row.chosen).load()));
            for (Rates& row : g_rates) {
                const int chosen = std::clamp(std::atomic_ref(row.chosen).load(), 0, static_cast<int>(row.percents.size()) - 1);
                std::atomic_ref(*row.value).store(row.percents[static_cast<std::size_t>(chosen)]);
            }
        }
    }).detach();
}

} // namespace

} // namespace factor_rows
