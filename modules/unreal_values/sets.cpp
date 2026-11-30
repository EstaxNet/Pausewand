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
#include <optional>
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

// An object set, with the value it had and its index in the object table: an object freed and another made at the same
// address has another index, and must not get the first one's value back.
struct Original {
    std::uint64_t value = 0;
    std::int32_t index = -1;
};

struct Line {
    xm::ManifestSet set;
    std::string objectClass, objectName; // "Class:ObjectName": only the object of that name
    std::unordered_map<std::uintptr_t, Target> targets;     // per class
    std::unordered_map<std::uintptr_t, bool> ofClass;       // per class: the line's class, or deriving from it
    std::unordered_map<std::uintptr_t, Original> originals; // per object
    bool told = false;
};

// UObjectBase::InternalIndex, after the vtable and the object flags; -1 if unreadable.
std::int32_t indexOf(std::uintptr_t object)
{
    std::int32_t index = -1;
    g_host->read(object + 0xC, &index, sizeof(index));
    return index;
}

// The object as it was set: still alive, at the same index.
bool same(const xm::unreal::Reader& ue, std::uintptr_t object, const Original& original)
{
    return ue.itemOf(object) && indexOf(object) == original.index;
}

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
    } else if ((field.type == "ObjectProperty" || field.type == "ClassProperty") && text == "none") {
        target.size = 8; // no object: what the game would use there is not used
    }
    return target;
}

// The field in this class or a parent, or inside a structure field of it ("Config.RunScale"). A bool
// sharing its byte with another bool (a bit field) is refused: writing the byte would change its neighbors.
Target targetOf(Line& line, const xm::unreal::Reader& ue, std::uintptr_t structure)
{
    if (const auto known = line.targets.find(structure); known != line.targets.end())
        return known->second;
    Target target;
    const std::uintptr_t objectClass = structure;
    std::int32_t base = 0; // where the structure walked into starts
    for (std::size_t start = 0; structure;) {
        const std::size_t dot = line.set.field.find('.', start);
        const std::string name = line.set.field.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        std::optional<xm::unreal::Field> found;
        bool shared = false;
        for (std::uintptr_t c = structure; c && !found; c = ue.superOf(c)) {
            const auto fields = ue.fields(c);
            if (const auto field = std::ranges::find(fields, name, &xm::unreal::Field::name); field != fields.end()) {
                found = *field;
                shared = field->type == "BoolProperty" &&
                         std::ranges::count_if(fields, [&](const auto& f) { return f.offset == field->offset; }) > 1;
            }
        }
        if (!found)
            break;
        if (dot != std::string::npos) { // into the structure the field holds
            base += found->offset;
            structure = found->type == "StructProperty" ? found->structure : 0;
            start = dot + 1;
            continue;
        }
        target = shared ? Target{} : encode(*found, line.set.value);
        target.offset += base;
        if (!target.size && !line.told) {
            line.told = true;
            g_host->log(g_host, std::format("{}: {} cannot be set to {} ({}{})", line.set.label, line.set.field, line.set.value,
                                            found->type, shared ? ", a bit field" : "").c_str());
        }
        break;
    }
    return line.targets[objectClass] = target;
}

void work(Group& group, const xm::unreal::Reader& ue)
{
    const bool on = std::atomic_ref(group.on).load();
    if (!on)
        group.applied = false;
    for (Line& line : group.lines) {
        if (!on) {
            for (const auto& [object, original] : line.originals)
                if (same(ue, object, original))
                    if (const Target target = targetOf(line, ue, ue.classOf(object)); target.size)
                        g_host->write(object + static_cast<std::uintptr_t>(target.offset), &original.value, target.size);
            line.originals.clear();
            continue;
        }
        group.applied = true;
        // Objects freed (or replaced at their address) are forgotten; the others keep the value, set again if the game
        // put its own back.
        std::erase_if(line.originals, [&](const auto& entry) { return !same(ue, entry.first, entry.second); });
        std::size_t set = 0;
        for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
            const std::uintptr_t object = ue.object(i);
            if (!object)
                continue;
            // The class test once per class: a walk of the object table stays a read per object (the holder's thread
            // also keeps the values held).
            const std::uintptr_t structure = ue.classOf(object);
            auto kind = line.ofClass.find(structure);
            if (kind == line.ofClass.end())
                kind = line.ofClass.emplace(structure, ue.isA(object, line.objectClass)).first;
            if (!kind->second || (!line.objectName.empty() && ue.nameOf(object) != line.objectName))
                continue;
            const Target target = targetOf(line, ue, structure);
            std::uint64_t now = 0;
            if (!target.size || !g_host->read(object + static_cast<std::uintptr_t>(target.offset), &now, target.size))
                continue;
            if (!line.originals.contains(object)) {
                line.originals[object] = {now, indexOf(object)};
                ++set;
            }
            if (now != target.value)
                g_host->write(object + static_cast<std::uintptr_t>(target.offset), &target.value, target.size);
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
        Line& added = group->lines.emplace_back();
        added.set = line;
        const std::size_t colon = line.objectClass.find(':');
        added.objectClass = line.objectClass.substr(0, colon);
        if (colon != std::string::npos)
            added.objectName = line.objectClass.substr(colon + 1);
    }
    // At once when a switch goes on, then every 15 s (objects loaded since get the value too: definitions load rarely),
    // and once after it goes off. A request waiting more than 10 s (dropped during a load) no longer blocks the next.
    std::thread([&holder] {
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                const bool on = std::atomic_ref(group.on).load();
                const bool undo = !on && group.applied;
                const unsigned long long now = GetTickCount64(), asked = group.queuedAt;
                if ((!on && !undo) || (asked && now - asked < 10000) || (on && group.applied && !asked && now - group.lastRun < 15000))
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
