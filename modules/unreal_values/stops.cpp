// The manifest's stop lines. While a switch is on, a C++ function of the game (a class's virtual function, at its place
// in the class's table) returns at once, doing nothing: its first bytes are "xor eax, eax; ret". When the switch goes
// off, its own bytes are written back. The class's table is read from a live object of it, once one exists.

#include "stops.hpp"

#include "descriptions.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <format>
#include <string>
#include <thread>

namespace stops {
namespace {

const PwHost* g_host = nullptr;
constexpr std::array<std::uint8_t, 3> kReturnZero{0x31, 0xC0, 0xC3}; // xor eax, eax; ret

struct Stopped {
    std::uintptr_t code = 0; // the function's first byte
    std::array<std::uint8_t, kReturnZero.size()> original{};
};

struct Group {
    std::string label;
    bool on = false; // the switch, written by the menu
    std::vector<xm::ManifestStop> lines;
    std::vector<Stopped> stopped; // read and written on the holder's thread only
    std::atomic<bool> queued = false;
};
std::deque<Group> g_groups;

// The function at the line's place in its class's table of virtual functions; 0 if no object of the class lives yet.
std::uintptr_t codeOf(const xm::unreal::Reader& ue, const xm::ManifestStop& line)
{
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
        const std::uintptr_t object = ue.object(i);
        if (!object || ue.nameOf(ue.classOf(object)) != line.objectClass)
            continue;
        std::uintptr_t table = 0, code = 0;
        if (g_host->read(object, &table, 8) && table && g_host->read(table + static_cast<std::uintptr_t>(line.offset), &code, 8))
            return code;
    }
    return 0;
}

void restore(const Stopped& stop)
{
    calls::patchCode(stop.code, stop.original.data(), stop.original.size());
}

void apply(Group& group, const xm::unreal::Reader& ue)
{
    const bool on = std::atomic_ref(group.on).load();
    if (!on) {
        for (const Stopped& stop : group.stopped)
            restore(stop);
        if (!group.stopped.empty())
            g_host->log(g_host, std::format("{}: running again", group.label).c_str());
        group.stopped.clear();
        return;
    }
    for (const xm::ManifestStop& line : group.lines) {
        const std::uintptr_t code = codeOf(ue, line);
        if (!code || std::ranges::contains(group.stopped, code, &Stopped::code))
            continue; // no object of the class yet, or stopped already
        Stopped stop{code, {}};
        if (!g_host->read(code, stop.original.data(), stop.original.size()) ||
            !calls::patchCode(code, kReturnZero.data(), kReturnZero.size())) {
            g_host->log(g_host, std::format("{}: {} at 0x{:X} cannot be stopped", group.label, line.objectClass, line.offset).c_str());
            continue;
        }
        group.stopped.push_back(stop);
        g_host->log(g_host, std::format("{}: {} at 0x{:X} stopped (0x{:X})", group.label, line.objectClass, line.offset, code).c_str());
    }
}

} // namespace

Lift::Lift()
{
    for (const Group& group : g_groups)
        for (const Stopped& stop : group.stopped)
            restore(stop);
}

Lift::~Lift()
{
    for (const Group& group : g_groups)
        for (const Stopped& stop : group.stopped)
            calls::patchCode(stop.code, kReturnZero.data(), kReturnZero.size());
}

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestStop>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestStop& line : lines) {
        auto group = std::ranges::find(g_groups, line.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = line.label;
            group = std::prev(g_groups.end());
            host->toggle(page, line.label.c_str(), &group->on);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
        group->lines.push_back(line);
    }
    // Twice a second: a switch turned on or off is followed within half a second. Until a character is there (the holder
    // runs requests only then), every switch is kept off. The menu gives the switches of the last session back once all
    // modules have started, before the game draws its first frame, so before any character: a switch given back that
    // way never stops the game, whose stopped function (its clock) would also stop what it does while loading a save (a
    // cutscene passing time waits for it forever).
    static std::atomic<bool> playing = false;
    holder.run([](const xm::unreal::Reader&, std::uintptr_t) { playing = true; });
    std::thread([&holder] {
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                if (!playing) {
                    std::atomic_ref(group.on).store(false);
                    continue;
                }
                const bool on = std::atomic_ref(group.on).load();
                if (group.queued || on == (group.stopped.size() == group.lines.size()))
                    continue;
                group.queued = true;
                holder.run([&group](const xm::unreal::Reader& ue, std::uintptr_t) {
                    apply(group, ue);
                    group.queued = false;
                });
            }
    }).detach();
}

} // namespace stops
