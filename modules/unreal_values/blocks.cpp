// The manifest's block and answer lines. Each block line names a function by name and the object parameter that, holding the player's
// character (or the object a path of fields leads to from it), makes a call of it dropped while the switch is on
// (calls::block, in the ProcessEvent detour). Nothing of the game's state changes: the calls about the player just
// never arrive, so nothing has to be given back when the switch goes off or a save is loaded. An answer line makes a
// function without parameters answer a fixed value while the switch is on (calls::answer).

#include "blocks.hpp"

#include "descriptions.hpp"

#include "unreal/calls.hpp"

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

const PwHost* g_host = nullptr;

struct Line {
    xm::ManifestBlock block;
    std::atomic<std::uintptr_t> value = 0; // the player's object it compares with, kept up to date
    std::vector<const std::atomic<std::uint64_t>*> dropped;
    std::unordered_set<std::uintptr_t> functions; // the ones given to the detour already
    std::uint64_t told = 0;
};

struct Group {
    std::string label;
    bool on = false;        // the switch, written by the menu, read by the detour
    std::deque<Line> lines; // stable addresses: the detour points into them
};
std::deque<Group> g_groups;
std::uintptr_t g_lastPawn = 0; // the character the functions were last looked for with (holder's thread)

// Every function of the lines' names, in any class (a class deriving from another may declare its own), in one walk
// of the object table. Again with each new character: a blueprint's own (Reaction_HitByPlayer_C.BP_OnReaction)
// loads with the characters that use it. One already given to the detour is left as it is.
void registerFunctions(const xm::unreal::Reader& ue)
{
    std::unordered_set<std::string> names;
    for (const Group& group : g_groups)
        for (const Line& line : group.lines)
            names.insert(line.block.function);
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
        const std::uintptr_t object = ue.object(i);
        if (!object)
            continue;
        const std::string name = ue.nameOf(object);
        if (!names.contains(name) || !ue.isA(object, "Function"))
            continue;
        for (Group& group : g_groups)
            for (Line& line : group.lines) {
                if (line.block.function != name || line.functions.contains(object))
                    continue;
                if (!line.block.answer.empty()) {
                    line.functions.insert(object);
                    const std::string failed = calls::answer(ue, object, line.block.answer, &group.on);
                    g_host->log(g_host, std::format("{}: {}.{} {}", group.label, ue.nameOf(ue.outerOf(object)), name,
                                                    failed.empty() ? "answers " + line.block.answer : "not answered: " + failed).c_str());
                    continue;
                }
                // A location given by hand ("+0x8>+0x10"), or an object parameter by its name.
                std::optional<xm::unreal::Location> at = xm::unreal::parseLocation(line.block.parameter);
                for (const auto& p : at ? decltype(ue.fields(object)){} : ue.fields(object))
                    if (p.name == line.block.parameter && p.type.ends_with("ObjectProperty"))
                        at = xm::unreal::Location{p.offset, -1};
                if (!at)
                    continue;
                line.functions.insert(object);
                if (const auto* counter = calls::block(object, *at, &group.on, &line.value)) {
                    line.dropped.push_back(counter);
                    g_host->log(g_host, std::format("{}: {}.{} at {}", group.label, ue.nameOf(ue.outerOf(object)), name,
                                                    line.block.parameter).c_str());
                } else {
                    g_host->log(g_host, std::format("{}: no room left in the detour for {}.{}", group.label, ue.nameOf(ue.outerOf(object)),
                                                    name).c_str());
                }
            }
    }
}

// The object a line compares with: the player's character, then each field of the path in turn; 0 if one is missing.
std::uintptr_t follow(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::vector<std::string>& path)
{
    std::uintptr_t object = pawn;
    for (const std::string& field : path) {
        const std::int32_t offset = object ? ue.offsetOf(ue.classOf(object), field) : -1;
        std::uintptr_t next = 0;
        if (offset < 0 || !g_host->read(object + static_cast<std::uintptr_t>(offset), &next, sizeof(next)))
            return 0;
        object = next;
    }
    return object;
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestBlock>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestBlock& block : lines) {
        auto group = std::ranges::find(g_groups, block.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = block.label;
            group = std::prev(g_groups.end());
            host->toggle(page, block.label.c_str(), &group->on);
            host->describe(page, descriptions::of(block.label, "The game keeps this while it is on."));
        }
        group->lines.emplace_back().block = block;
    }
    // Twice a second, through the holder (it knows the character of now, after each load): the functions found once,
    // then the objects compared kept up to date; what each line dropped meanwhile said in the log.
    std::thread([&holder] {
        static std::atomic<unsigned long long> queuedAt = 0;
        for (;; Sleep(500)) {
            const unsigned long long now = GetTickCount64();
            if (const unsigned long long asked = queuedAt; asked && now - asked < 2000)
                continue;
            queuedAt = now;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                if (pawn != g_lastPawn) {
                    g_lastPawn = pawn;
                    registerFunctions(ue);
                }
                for (Group& group : g_groups)
                    for (Line& line : group.lines) {
                        line.value = follow(ue, pawn, line.block.fromPlayer);
                        std::uint64_t total = 0;
                        for (const auto* counter : line.dropped)
                            total += counter->load();
                        if (total >= line.told + 100 || (total && !line.told)) {
                            line.told = total;
                            g_host->log(g_host, std::format("{}: {}: {} call(s) about the player dropped", group.label,
                                                            line.block.function, total).c_str());
                        }
                    }
                queuedAt = 0;
            });
        }
    }).detach();
}

} // namespace blocks
