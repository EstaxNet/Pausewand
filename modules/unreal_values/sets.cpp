// The manifest's set lines. While a switch is on, a field of every object of a class (or deriving from it) holds the
// line's value, the objects loaded since too; when it goes off, each object gets back the value it had. Objects freed
// meanwhile are left alone: their memory may hold something else by then.

#include "sets.hpp"

#include "descriptions.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <deque>
#include <format>
#include <string>
#include <thread>
#include <unordered_map>

namespace sets {
namespace {

const PwHost* g_host = nullptr;

// Where the field is in one class, and the bytes to write; size 0 when the class has no such field, or it cannot be set.
struct Target {
    std::int32_t offset = -1;
    std::size_t size = 0;
    std::uint64_t value = 0;
};

struct Line {
    xm::ManifestSet set;
    std::unordered_map<std::uintptr_t, Target> targets;         // per class
    std::unordered_map<std::uintptr_t, std::uint64_t> originals; // per object: the value it had
    bool told = false;
};

struct Group {
    std::string label;
    bool on = false;        // the switch, written by the menu
    std::deque<Line> lines;
    std::atomic<unsigned long long> queuedAt = 0, lastRun = 0;
    std::atomic<bool> applied = false; // some object holds the value: there is something to give back
};
std::deque<Group> g_groups;

// The value's bytes for that field type; size 0 if the text does not fit it.
Target encode(const xm::unreal::Field& field, const std::string& text)
{
    Target target{field.offset, 0, 0};
    if (field.type == "BoolProperty" && (text == "true" || text == "false")) {
        target.size = 1;
        target.value = text == "true";
    } else if (field.type == "IntProperty") {
        std::int32_t number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
            std::memcpy(&target.value, &number, target.size = 4);
    } else if (field.type == "FloatProperty") {
        float number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
            std::memcpy(&target.value, &number, target.size = 4);
    }
    return target;
}

// The field in this class or a parent. A bool sharing its byte with another bool (a bit field) is refused: writing the
// byte would change its neighbors.
Target targetOf(Line& line, const xm::unreal::Reader& ue, std::uintptr_t structure)
{
    if (const auto known = line.targets.find(structure); known != line.targets.end())
        return known->second;
    Target target;
    for (std::uintptr_t c = structure; c && !target.size; c = ue.superOf(c)) {
        const auto fields = ue.fields(c);
        for (const auto& field : fields)
            if (field.name == line.set.field) {
                const bool shared = field.type == "BoolProperty" &&
                                    std::ranges::count_if(fields, [&](const auto& f) { return f.offset == field.offset; }) > 1;
                target = shared ? Target{} : encode(field, line.set.value);
                if (!target.size && !line.told) {
                    line.told = true;
                    g_host->log(g_host, std::format("{}: {}.{} cannot be set to {} ({}{})", line.set.label, ue.nameOf(c), field.name,
                                                    line.set.value, field.type, shared ? ", a bit field" : "").c_str());
                }
                break;
            }
    }
    return line.targets[structure] = target;
}

void work(Group& group, const xm::unreal::Reader& ue)
{
    const bool on = std::atomic_ref(group.on).load();
    if (!on)
        group.applied = false;
    for (Line& line : group.lines) {
        if (!on) {
            for (const auto& [object, original] : line.originals)
                if (ue.itemOf(object)) // still alive
                    if (const Target target = targetOf(line, ue, ue.classOf(object)); target.size)
                        g_host->write(object + static_cast<std::uintptr_t>(target.offset), &original, target.size);
            line.originals.clear();
            continue;
        }
        group.applied = true;
        std::size_t set = 0;
        for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
            const std::uintptr_t object = ue.object(i);
            if (!object || line.originals.contains(object) || !ue.isA(object, line.set.objectClass))
                continue;
            const Target target = targetOf(line, ue, ue.classOf(object));
            std::uint64_t original = 0;
            if (!target.size || !g_host->read(object + static_cast<std::uintptr_t>(target.offset), &original, target.size))
                continue;
            line.originals[object] = original;
            g_host->write(object + static_cast<std::uintptr_t>(target.offset), &target.value, target.size);
            ++set;
        }
        if (set)
            g_host->log(g_host, std::format("{}: {} {} set to {} ({} in all)", line.set.label, set, line.set.field, line.set.value,
                                            line.originals.size()).c_str());
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestSet>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestSet& line : lines) {
        auto group = std::ranges::find(g_groups, line.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = line.label;
            group = std::prev(g_groups.end());
            host->toggle(page, line.label.c_str(), &group->on);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
        group->lines.emplace_back().set = line;
    }
    // Every 5 s while a switch is on (objects loaded since get the value too), and once after it goes off. A request
    // waiting more than 10 s (dropped during a load) no longer blocks the next.
    std::thread([&holder] {
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                const bool on = std::atomic_ref(group.on).load();
                const bool undo = !on && group.applied;
                const unsigned long long now = GetTickCount64(), asked = group.queuedAt;
                if ((!on && !undo) || (asked && now - asked < 10000) || (on && !asked && now - group.lastRun < 5000))
                    continue;
                group.queuedAt = now;
                holder.run([&group](const xm::unreal::Reader& ue, std::uintptr_t) {
                    work(group, ue);
                    group.lastRun = GetTickCount64();
                    group.queuedAt = 0;
                });
            }
    }).detach();
}

} // namespace sets
