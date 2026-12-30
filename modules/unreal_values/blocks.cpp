// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The manifest's block and answer lines. Each block line names a function by name and the object parameter that, holding the player's
// character (or the object a path of fields leads to from it), makes a call of it dropped while the switch is on
// (calls::block, in the ProcessEvent detour). Nothing of the game's state changes: the calls about the player just
// never arrive, so nothing has to be given back when the switch goes off or a save is loaded. An answer line makes a
// function without parameters answer a fixed value while the switch is on (calls::answer).

#include "blocks.hpp"

#include "objects.hpp"
#include "one_request.hpp"
#include "switch_groups.hpp"

#include "unreal/calls.hpp"
#include "../common/module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <atomic>
#include <deque>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>

namespace blocks {
namespace {

using xm::modules::g_host;
using xm::modules::say;

struct Line {
    xm::ManifestBlock block;
    std::atomic<std::uintptr_t> value = 0; // the player's object it compares with, kept up to date
    std::vector<const std::atomic<std::uint64_t>*> dropped;
    std::unordered_set<std::uintptr_t> functions; // the ones given to the detour already
    std::uint64_t told = 0;
};

struct Group {
    std::string label;
    bool* on = nullptr;     // the switch, written by the menu, read by the detour
    std::deque<Line> lines; // stable addresses: the detour points into them
};
std::deque<Group> g_groups;
std::uintptr_t g_lastPawn = 0; // the character the functions were last looked for with, and its place in the object
std::int32_t g_lastIndex = -1; // table: a load may make another at its address (holder's thread)

// Every function of the lines' names, in any class (a class deriving from another may declare its own), in one walk
// of the object table. Again with each new character: a blueprint's own (Reaction_HitByPlayer_C.BP_OnReaction)
// loads with the characters that use it. One already given to the detour is left as it is.
void registerFunctions(const xm::unreal::Reader& ue)
{
    std::unordered_set<std::string> names;
    for (const Group& group : g_groups)
        for (const Line& line : group.lines)
            names.insert(line.block.function);
    ue.eachObject([&](std::uintptr_t object) {
        const std::string name = ue.nameOf(object);
        if (!names.contains(name) || !ue.isA(object, "Function"))
            return;
        for (Group& group : g_groups)
            for (Line& line : group.lines) {
                if (line.block.function != name || line.functions.contains(object))
                    continue;
                if (!line.block.answer.empty()) {
                    line.functions.insert(object);
                    const std::string failed = calls::answer(ue, object, line.block.answer, group.on);
                    say(std::format("{}: {}.{} {}", group.label, ue.nameOf(ue.outerOf(object)), name,
                                                    failed.empty() ? "answers " + line.block.answer : "not answered: " + failed));
                    continue;
                }
                // A location given by hand ("+0x8>+0x10"), or an object parameter by its name.
                std::optional<xm::unreal::Location> at = xm::unreal::parseLocation(line.block.parameter);
                const auto fields = at ? decltype(ue.fields(object)){} : ue.fields(object);
                if (!at && fields.empty())
                    continue; // its class still loading: again at the next character
                for (const auto& p : fields)
                    if (p.name == line.block.parameter && p.type.ends_with("ObjectProperty"))
                        at = xm::unreal::Location{p.offset, -1};
                line.functions.insert(object);
                if (!at) {
                    say(std::format("{}: no object parameter {} in {}.{}", group.label, line.block.parameter, ue.nameOf(ue.outerOf(object)), name));
                    continue;
                }
                if (const auto* counter = calls::block(object, *at, group.on, &line.value)) {
                    line.dropped.push_back(counter);
                    say(std::format("{}: {}.{} at {}", group.label, ue.nameOf(ue.outerOf(object)), name,
                                                    line.block.parameter));
                } else {
                    say(std::format("{}: no room left in the detour for {}.{}", group.label, ue.nameOf(ue.outerOf(object)),
                                                    name));
                }
            }
    });
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestBlock>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    for (const xm::ManifestBlock& block : lines)
        switchNamed(g_groups, host, page, block.label).lines.emplace_back().block = block;
    // Twice a second, through the holder (it knows the character of now, after each load): the functions found once,
    // then the objects compared kept up to date; what each line dropped meanwhile said in the log.
    std::thread([&holder] {
        static OneRequest request;
        for (;; Sleep(500)) {
            if (!request.ask())
                continue;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                if (const std::int32_t index = objects::indexOf(*g_host, pawn); pawn != g_lastPawn || index != g_lastIndex) {
                    g_lastPawn = pawn;
                    g_lastIndex = index;
                    registerFunctions(ue);
                }
                for (Group& group : g_groups)
                    for (Line& line : group.lines) {
                        line.value = objects::follow(ue, *g_host, pawn, std::span<const std::string>(line.block.fromPlayer)); // what the line compares with
                        std::uint64_t total = 0;
                        for (const auto* counter : line.dropped)
                            total += counter->load();
                        if (total >= line.told + 100 || (total && !line.told)) {
                            line.told = total;
                            say(std::format("{}: {}: {} call(s) about the player dropped", group.label,
                                                            line.block.function, total));
                        }
                    }
                request.done();
            });
        }
    }).detach();
}

} // namespace blocks
