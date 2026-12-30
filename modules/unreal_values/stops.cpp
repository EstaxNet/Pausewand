// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The manifest's stop lines. While a switch is on, a C++ function of the game (a class's virtual function, at its place
// in the class's table) returns at once, doing nothing: its first bytes are "xor eax, eax; ret". When the switch goes
// off, its own bytes are written back. The class's table is read from a live object of it, once one exists.

#include "stops.hpp"

#include "switch_groups.hpp"
#include "unreal/calls.hpp"
#include "../common/module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <thread>

namespace stops {
namespace {

using xm::modules::g_host;
using xm::modules::say;
constexpr std::array<std::uint8_t, 3> kReturnZero{0x31, 0xC0, 0xC3}; // xor eax, eax; ret

struct Stopped {
    std::uintptr_t code = 0; // the function's first byte
    std::array<std::uint8_t, kReturnZero.size()> original{};
};

struct Group {
    std::string label;
    bool* on = nullptr; // the switch, written by the menu
    std::vector<xm::ManifestStop> lines;
    std::vector<Stopped> stopped; // under g_lock
    std::vector<std::uintptr_t> refused; // under g_lock: functions that cannot be written, left until the switch is off
    unsigned long long tried = 0; // under g_lock: when its lines were last looked for (GetTickCount64); 0 not since it went on
    std::string said;             // under g_lock: the last refusal, said when it changes
    std::atomic<bool> queued = false;
};
std::deque<Group> g_groups;
std::mutex g_lock; // the holder's thread stops, the module's own lifts

// The function at the line's place in its class's table of virtual functions; 0 if no object of the class lives yet.
std::uintptr_t codeOf(const xm::unreal::Reader& ue, const xm::ManifestStop& line)
{
    std::uintptr_t code = 0;
    ue.firstObject([&](std::uintptr_t object) {
        std::uintptr_t table = 0;
        return ue.nameOf(ue.classOf(object)) == line.objectClass && g_host->read(object, &table, 8) && table &&
               g_host->read(table + static_cast<std::uintptr_t>(line.offset), &code, 8);
    });
    return code;
}

// Whether the function has its own bytes again; not while a thread runs them.
bool restore(const Stopped& stop)
{
    return calls::patchCode(stop.code, stop.original.data(), stop.original.size()) == xm::detour::Patched::Written;
}

// Every function of the group running again; one that could not be written back is kept, for the next pass. Under g_lock.
void runAgain(Group& group)
{
    if (std::erase_if(group.stopped, restore) && group.stopped.empty())
        say(std::format("{}: running again", group.label));
    group.refused.clear();
    group.tried = 0;
}

void apply(Group& group, const xm::unreal::Reader& ue)
{
    const std::lock_guard lock(g_lock);
    if (!switchedOn(group.on)) {
        runAgain(group);
        return;
    }
    for (const xm::ManifestStop& line : group.lines) {
        const std::uintptr_t code = codeOf(ue, line);
        if (!code || std::ranges::contains(group.stopped, code, &Stopped::code) || std::ranges::contains(group.refused, code))
            continue; // no object of the class yet, stopped already, or never
        Stopped stop{code, {}};
        using xm::detour::Patched;
        const bool read = g_host->read(code, stop.original.data(), stop.original.size());
        const Patched patched = read ? calls::patchCode(code, kReturnZero.data(), kReturnZero.size()) : Patched::Busy;
        if (patched != Patched::Written) {
            if (patched == Patched::Refused)
                group.refused.push_back(code);
            else if (read)
                group.tried = 0; // in use just now: again at the next pass
            xm::modules::sayChanged(group.said, std::format("{}: {} at 0x{:X} cannot be stopped{}", group.label, line.objectClass, line.offset,
                                                            patched == Patched::Refused ? "" : " yet"));
            continue;
        }
        group.stopped.push_back(stop);
        say(std::format("{}: {} at 0x{:X} stopped (0x{:X})", group.label, line.objectClass, line.offset, code));
    }
}

} // namespace

Lift::Lift()
{
    const std::lock_guard lock(g_lock);
    for (const Group& group : g_groups)
        for (const Stopped& stop : group.stopped)
            restore(stop);
}

Lift::~Lift()
{
    const std::lock_guard lock(g_lock);
    for (const Group& group : g_groups)
        for (const Stopped& stop : group.stopped)
            calls::patchCode(stop.code, kReturnZero.data(), kReturnZero.size());
}

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestStop>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    for (const xm::ManifestStop& line : lines) {
        switchNamed(g_groups, host, page, line.label).lines.push_back(line);
    }
    // Twice a second: a switch turned on or off is followed within half a second. Until a character is there (the holder
    // runs requests only then), every switch is kept off. The menu gives the switches of the last session back once all
    // modules have started, before the game draws its first frame, so before any character: a switch given back that
    // way never stops the game, whose stopped function (its clock) would also stop what it does while loading a save (a
    // cutscene passing time waits for it forever). At a later load, the character gone: what is stopped runs again until
    // there is one.
    static std::atomic<bool> playing = false, asked = false;
    std::thread([&holder] {
        for (;; Sleep(500)) {
            // A request at a time keeps the holder looking for the character, idle otherwise.
            const bool wanted = !playing || std::ranges::any_of(g_groups, [](const Group& group) { return switchedOn(group.on); });
            if (wanted && !asked.exchange(true))
                holder.run([](const xm::unreal::Reader&, std::uintptr_t) {
                    playing = true;
                    asked = false;
                });
            for (Group& group : g_groups) {
                if (!playing) {
                    std::atomic_ref(*group.on).store(false);
                    continue;
                }
                const std::lock_guard lock(g_lock);
                if (holder.withoutCharacter()) {
                    runAgain(group);
                    continue;
                }
                const bool on = switchedOn(group.on);
                // Off, one stopped is enough to act: a line whose class never came leaves the others to give back.
                if (group.queued || (on ? group.stopped.size() == group.lines.size() : group.stopped.empty()))
                    continue;
                // A line without its function (no object of its class yet, or never one): the object table is walked again
                // for it now and then only.
                constexpr unsigned long long kLookAgainMs = 5000;
                const unsigned long long now = GetTickCount64();
                if (on && group.tried && now - group.tried < kLookAgainMs)
                    continue;
                group.tried = on ? now : 0;
                applyOnHolder(holder, group, apply);
            }
        }
    }).detach();
}

} // namespace stops
