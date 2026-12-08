#include "factor_rows.hpp"

#include "core/i18n.hpp"
#include "descriptions.hpp"
#include "rows.hpp"
#include "../common/factor_choice.hpp"

#include <pausewand.h>

#include <windows.h>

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

} // namespace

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
    if (g_rows.size() > 1)
        return;
    std::thread([] {
        for (;; Sleep(kFollowEveryMs)) {
            std::lock_guard lock(g_lock);
            for (Row& row : g_rows)
                std::atomic_ref(*row.value).store(row.choice.factor(std::atomic_ref(row.chosen).load()));
        }
    }).detach();
}

} // namespace factor_rows
