// The manifest's literal lines. While a switch is on, the bool constant a blueprint passes to a function, at each call
// in the blueprint class's functions, is the line's; when it goes off, each gets back the one written there. The
// blueprint class is looked for until it is loaded (a screen's class may load when the screen first opens); a function
// freed meanwhile is left alone.

#include "literals.hpp"

#include "descriptions.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <format>
#include <string>
#include <thread>

namespace literals {
namespace {

const PwHost* g_host = nullptr;

// A constant changed: where, what was written there, and the blueprint function holding it (with its index in the
// object table, so that one freed and another made at its address is not written into).
struct Changed {
    std::uintptr_t address = 0;
    std::uint8_t original = 0;
    std::uintptr_t function = 0;
    std::int32_t index = -1;
};

struct Group {
    std::string label;
    bool on = false; // the switch, written by the menu
    std::vector<xm::ManifestLiteral> lines;
    std::vector<Changed> changed;
    unsigned long long lastRun = 0;
    std::atomic<bool> queued = false;
};
std::deque<Group> g_groups;

std::int32_t indexOf(std::uintptr_t object)
{
    std::int32_t index = -1;
    g_host->read(object + 0xC, &index, sizeof(index)); // UObjectBase::InternalIndex
    return index;
}

bool alive(const xm::unreal::Reader& ue, const Changed& change)
{
    return ue.itemOf(change.function) && indexOf(change.function) == change.index;
}

// The callee and how many parameters follow `parameter` in it; 0 if either is missing.
std::uintptr_t calleeOf(const xm::unreal::Reader& ue, const xm::ManifestLiteral& line, int& following)
{
    const std::size_t dot = line.callee.rfind('.');
    const std::uintptr_t function = ue.findFunction(ue.findClass(line.callee.substr(0, dot)), line.callee.substr(dot + 1));
    std::vector<std::string> parameters;
    for (const auto& field : function ? ue.fields(function) : std::vector<xm::unreal::Field>{})
        if ((field.flags & xm::unreal::kParm) && !(field.flags & xm::unreal::kReturnParm))
            parameters.push_back(field.name);
    const auto at = std::ranges::find(parameters, line.parameter);
    following = static_cast<int>(parameters.end() - at) - 1;
    return at == parameters.end() ? 0 : function;
}

void apply(Group& group, const xm::unreal::Reader& ue)
{
    if (!std::atomic_ref(group.on).load()) {
        for (const Changed& change : group.changed)
            if (alive(ue, change))
                g_host->write(change.address, &change.original, 1);
        if (!group.changed.empty())
            g_host->log(g_host, std::format("{}: {} constant(s) given back", group.label, group.changed.size()).c_str());
        group.changed.clear();
        return;
    }
    std::erase_if(group.changed, [&](const Changed& change) { return !alive(ue, change); });
    for (const xm::ManifestLiteral& line : group.lines) {
        const std::uintptr_t blueprint = ue.findClass(line.blueprintClass);
        int following = 0;
        const std::uintptr_t callee = blueprint ? calleeOf(ue, line, following) : 0;
        if (!callee)
            continue; // not loaded yet, or not in this game version: looked for again later
        const std::uint8_t wanted = line.value ? 0x27 : 0x28;
        for (const std::uintptr_t function : ue.functions(blueprint)) {
            const auto script = ue.script(function);
            const std::uintptr_t data = ue.scriptAddress(function);
            for (std::size_t at = 0; data && at + 8 <= script.size(); ++at) {
                std::uintptr_t word = 0;
                std::memcpy(&word, script.data() + at, 8);
                if (word != callee)
                    continue;
                const auto constant = xm::unreal::boolArgument(script, at + 8, following);
                if (!constant) {
                    g_host->log(g_host, std::format("{}: a call to {} in {} passes no constant there", line.label, line.callee,
                                                    ue.nameOf(function)).c_str());
                    continue;
                }
                const std::uintptr_t address = data + *constant;
                if (!std::ranges::contains(group.changed, address, &Changed::address)) {
                    group.changed.push_back({address, script[*constant], function, indexOf(function)});
                    g_host->log(g_host, std::format("{}: {} in {} passes {}", line.label, line.callee, ue.nameOf(function),
                                                    line.value ? "true" : "false").c_str());
                }
                if (script[*constant] != wanted)
                    g_host->write(address, &wanted, 1);
            }
        }
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestLiteral>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestLiteral& line : lines) {
        auto group = std::ranges::find(g_groups, line.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = line.label;
            group = std::prev(g_groups.end());
            host->toggle(page, line.label.c_str(), &group->on);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
        group->lines.push_back(line);
    }
    // At once when a switch goes on, then every 5 s (a blueprint class loaded since, a constant the game put back), and
    // once after it goes off.
    std::thread([&holder] {
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                const bool on = std::atomic_ref(group.on).load();
                const unsigned long long now = GetTickCount64();
                if (group.queued || (!on && group.changed.empty()) || (on && now - group.lastRun < 5000 && !group.changed.empty()))
                    continue;
                group.queued = true;
                group.lastRun = now;
                holder.run([&group](const xm::unreal::Reader& ue, std::uintptr_t) {
                    apply(group, ue);
                    group.queued = false;
                });
            }
    }).detach();
}

} // namespace literals
