// The manifest's set lines, its choice lines, and the menu's own. While a switch is on, a field of every object of a class (or deriving
// from it) holds the line's value, the objects loaded since too; when it goes off, each object gets back the value it
// had. Objects freed meanwhile are left alone: their memory may hold something else by then. Only memory is read and
// written, but for a choice row's refresh lines, called on the holder's thread: the walks run on a thread of their own,
// with their own reader, rather than in slices on the holder's thread, which other requests keep busy (a walk of 1.9 s
// took 43 s in slices there).

#include "sets.hpp"

#include "descriptions.hpp"
#include "objects.hpp"
#include "rows.hpp"
#include "../common/factor_choice.hpp"

#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sets {
namespace {

const PwHost* g_host = nullptr;

constexpr unsigned long long kEveryMs = 15000;     // a new walk while on: definitions load rarely
constexpr unsigned long long kWatchEveryMs = 1000; // the same for a "watch" line: a menu's widgets, made at each opening
constexpr float kViewMin = 5, kViewMax = 170;      // degrees a camera's view may hold (a game's narrowest zoom, widest)

// Where the field is in one class, and the bytes to write; size 0 when the class has no such field, or it cannot be set.
// Only the mask's bits are the field's: a bool of a bit field shares its byte with others.
struct Target {
    std::int32_t offset = -1;
    std::size_t size = 0;
    std::uint64_t value = 0;
    std::uint64_t mask = ~0ull;
    bool whole = false; // an int: a line that multiplies rounds its product
    bool wide = false;  // a double: a line that multiplies works on its 8 bytes
};

// The field's bits of what is there now, and the bytes with them replaced.
std::uint64_t bitsOf(const Target& target, std::uint64_t now) { return now & target.mask; }
std::uint64_t with(const Target& target, std::uint64_t now, std::uint64_t bits) { return (now & ~target.mask) | (bits & target.mask); }

// The bytes where the field is in the object; nullopt if unreadable.
std::optional<std::uint64_t> fieldOf(std::uintptr_t object, const Target& target)
{
    std::uint64_t now = 0;
    return g_host->read(object + static_cast<std::uintptr_t>(target.offset), &now, target.size) ? std::optional(now) : std::nullopt;
}

// Writes the field's bits, the others in its bytes kept.
void put(std::uintptr_t object, const Target& target, std::uint64_t bits)
{
    if (const auto now = fieldOf(object, target); now && bitsOf(target, *now) != bitsOf(target, bits)) {
        const std::uint64_t replaced = with(target, *now, bits);
        g_host->write(object + static_cast<std::uintptr_t>(target.offset), &replaced, target.size);
    }
}

// An object set, with the value it had and its index in the object table: an object freed and another made at the same
// address has another index, and must not get the first one's value back.
struct Original {
    std::uint64_t value = 0;
    std::int32_t index = -1;
    std::uint64_t written = 0; // a line that adds: what it last wrote
};

struct Line {
    xm::ManifestSet set;
    std::string objectClass, objectName; // "Class:ObjectName": only the object of that name
    bool adds = false;                   // a float field given its own value plus the group's degrees
    // A times choice's factor: an int, float or double field given its own value times it, its own read when first set.
    // shortcut: a value the game writes itself later is overwritten, and not given back; adopt it (as gameWrote does
    // for degrees) once a game's times line needs it.
    float times = 0;
    std::int32_t offset = -1;            // a field by its offset ("0x9D4"), out of reflection: a line that adds, or a choice's
    std::size_t rawSize = 0;             // a choice's field by its offset: its size in bytes (1, 4 or 8)
    std::vector<std::uint64_t> allowed;  // a choice's field by its offset: what it may hold to be written (the label's values)
    std::unordered_map<std::uintptr_t, Target> targets;     // per class
    std::unordered_map<std::uintptr_t, Original> originals; // per object
    // Per class, its templates' own value (its default object, a blueprint's component template "..._GEN_VARIABLE"),
    // from the walk after the one that set them: an object made since copies the value set, and gets this one back.
    std::unordered_map<std::uintptr_t, std::uint64_t> templates;
    bool told = false;
    std::size_t setInWalk = 0; // the objects the walk under way set
};

// The object as it was set: still alive, at the same index.
bool same(const xm::unreal::Reader& ue, std::uintptr_t object, const Original& original)
{
    return objects::alive(ue, *g_host, object, original.index);
}

struct Group {
    std::string label;
    bool on = false;        // the switch, written by the menu
    std::deque<Line> lines;
    unsigned long long lastRun = 0;
    bool applied = false; // some object holds the value: there is something to give back
    bool watch = false;   // a line looks for new objects every second
    // Per class: which lines it is, or derives from, the line's class. Each class named once, its parents too: a name
    // read as text for each class and line slowed the first walk to 26 s.
    std::unordered_map<std::uintptr_t, std::vector<bool>> kinds;
    // Lines that add: the degrees, written by another module (on while not 0), and those last written.
    float* degrees = nullptr;
    float degreesWritten = 0;
    bool toldEmpty = false;
    // A choice's option one of whose fields by offset held none of its known values: not applied at all, its other fields
    // given back (a segment's count without its length would make the clock wrong).
    bool blocked = false;
    // One option of a choice row: on while the row's index, as the thread read it this pass, is this option's.
    int* choice = nullptr;
    int option = 0;
};

float degreesOf(Group& group) { return group.degrees ? std::atomic_ref(*group.degrees).load() : 0; }
bool isOn(Group& group)
{
    if (group.choice) // the row's index as this thread read it, its own copy
        return *group.choice == group.option;
    return group.degrees ? degreesOf(group) != 0 : std::atomic_ref(group.on).load();
}

// A float field's value and its bytes.
float floatOf(std::uint64_t bits) { return std::bit_cast<float>(static_cast<std::uint32_t>(bits)); }
std::uint64_t bitsOfFloat(float value) { return std::bit_cast<std::uint32_t>(value); }

// What the object's field gets: the line's value, the field's own plus the degrees, or its own times the factor.
std::uint64_t valueOf(Group& group, const Line& line, const Target& target, std::uint64_t original)
{
    if (line.times != 0 && target.wide)
        return std::bit_cast<std::uint64_t>(std::bit_cast<double>(original) * line.times);
    if (line.times != 0 && target.whole)
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(static_cast<std::int32_t>(original) * line.times)));
    if (line.times != 0)
        return bitsOfFloat(floatOf(original) * line.times);
    return line.adds ? bitsOfFloat(floatOf(original) + degreesOf(group)) : target.value;
}

const std::vector<bool>& kindOf(Group& group, const xm::unreal::Reader& ue, std::uintptr_t structure, int depth = 0)
{
    if (const auto known = group.kinds.find(structure); known != group.kinds.end())
        return known->second;
    const std::uintptr_t parent = depth < 64 ? ue.superOf(structure) : 0;
    std::vector<bool> kind = parent ? kindOf(group, ue, parent, depth + 1) : std::vector<bool>(group.lines.size());
    const std::string name = ue.nameOf(structure);
    for (std::size_t l = 0; l < group.lines.size(); ++l)
        kind[l] = kind[l] || name == group.lines[l].objectClass;
    return group.kinds[structure] = std::move(kind);
}
std::deque<Group> g_groups;

// A choice row, and what its refresh lines call once the option the menu shows is set.
struct ChoiceRow {
    std::string label;
    std::vector<std::string> options; // in the order the lines give them, the game's own first
    int index = 0;                    // the menu's
    int seen = 0;                     // the menu's, read once per pass of the thread: its groups and refresh agree
    int refreshed = 0;                // the option the refresh lines were last called for
    std::vector<const char*> names;
    std::vector<xm::ManifestRefresh> refreshes;
    bool factors = false; // a choice of factors (times lines)
};
std::deque<ChoiceRow> g_rows; // lives as long as the game: the menu keeps pointers into it

// Calls the row's refresh lines on every live object of their class (default objects left out), on the holder's thread.
void refresh(const ChoiceRow& row, const xm::unreal::Reader& ue, xm::unreal::Holder& holder)
{
    for (const xm::ManifestRefresh& line : row.refreshes) {
        const std::uintptr_t wanted = objects::classNamed(ue, *g_host, line.objectClass);
        std::vector<std::pair<std::uintptr_t, std::int32_t>> found; // each object and its index in the object table
        for (std::size_t i = 0; wanted && i < ue.objectCount(); ++i)
            if (const std::uintptr_t object = ue.object(i);
                object && ue.classOf(object) == wanted && !ue.nameOf(object).starts_with("Default__"))
                found.emplace_back(object, objects::indexOf(*g_host, object));
        holder.run([line, wanted, found, label = row.label](const xm::unreal::Reader& ue, std::uintptr_t) {
            const auto read = [](std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); };
            const std::uintptr_t function = found.empty() ? 0 : calls::findFunction(ue, wanted, line.function); // one class
            for (const auto& [object, index] : found) {
                if (!objects::alive(ue, *g_host, object, index)) // freed since (a load tore the HUD down)
                    continue;
                std::vector<std::uint8_t> params;
                std::string failed = function ? calls::fillParams(ue, read, function, {}, params) : "no such function";
                if (failed.empty())
                    failed = calls::call(object, function, params.data());
                if (!failed.empty())
                    g_host->log(g_host, std::format("{}: {} on {}: {}", label, line.function, ue.nameOf(object), failed).c_str());
            }
            g_host->log(g_host, std::format("{}: {} called on {} {}", label, line.function, found.size(), line.objectClass).c_str());
        });
    }
}

// A choice's number (checked by the manifest's reader) in the bytes of its field's size.
std::uint64_t bitsOfNumber(const std::string& text, std::size_t size)
{
    std::uint64_t bits = 0;
    const std::int64_t number = std::stoll(text);
    std::memcpy(&bits, &number, size);
    return bits;
}

// The value's bytes for that field type; size 0 if the text does not fit it.
Target encode(const xm::unreal::Field& field, const std::string& text)
{
    Target target{field.offset, 0, 0};
    if (field.type == "BoolProperty" && field.boolMask && (text == "true" || text == "false")) {
        target.offset += field.boolByte;
        target.size = 1;
        target.mask = field.boolMask;
        target.value = text == "true" ? field.boolMask : 0;
    } else if ((field.type == "ByteProperty" || field.type == "EnumProperty") && (field.size == 1 || field.size == 4)) {
        std::int64_t number = 0; // an enum's value, by its number
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{} && number >= 0 &&
            number < (field.size == 1 ? 256 : 0x80000000ll))
            std::memcpy(&target.value, &number, target.size = static_cast<std::size_t>(field.size));
    } else if (field.type == "IntProperty") {
        std::int32_t number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
            std::memcpy(&target.value, &number, target.size = 4);
    } else if (field.type == "FloatProperty") {
        float number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
            std::memcpy(&target.value, &number, target.size = 4);
    } else if (field.type == "DoubleProperty") {
        double number = 0;
        if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
            std::memcpy(&target.value, &number, target.size = 8);
    } else if ((field.type == "ObjectProperty" || field.type == "ClassProperty") && text == "none") {
        target.size = 8; // no object: what the game would use there is not used
    }
    return target;
}

// The field in this class or a parent, or inside a structure field of it ("Config.RunScale"). A bool of a bit field
// changes its own bit only; one whose bit could not be read is refused.
Target targetOf(Line& line, const xm::unreal::Reader& ue, std::uintptr_t structure)
{
    if (const auto known = line.targets.find(structure); known != line.targets.end())
        return known->second;
    Target target;
    const std::uintptr_t objectClass = structure;
    // A float the game keeps out of reflection, by its offset in the object ("0x9D4"): for lines that add only.
    // Refused past the object's end (a game update that changed the class).
    if (line.offset >= 0) {
        const std::size_t size = line.adds ? 4 : line.rawSize;
        if (line.offset + static_cast<std::int32_t>(size) <= ue.structSize(objectClass)) {
            return line.targets[objectClass] = Target{line.offset, size, line.adds ? 0 : bitsOfNumber(line.set.value, size)};
        }
        if (!std::exchange(line.told, true))
            g_host->log(g_host, std::format("{}: {} is past the end of {} ({} bytes): left alone", line.set.label, line.set.field,
                                            ue.nameOf(objectClass), ue.structSize(objectClass)).c_str());
        return line.targets[objectClass] = Target{};
    }
    std::int32_t base = 0; // where the structure walked into starts
    for (std::size_t start = 0; structure;) {
        const std::size_t dot = line.set.field.find('.', start);
        const std::string name = line.set.field.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        std::optional<xm::unreal::Field> found;
        for (std::uintptr_t c = structure; c && !found; c = ue.superOf(c)) {
            const auto fields = ue.fields(c);
            if (const auto field = std::ranges::find(fields, name, &xm::unreal::Field::name); field != fields.end())
                found = *field;
        }
        if (!found)
            break;
        if (dot != std::string::npos) { // into the structure the field holds
            base += found->offset;
            structure = found->type == "StructProperty" ? found->structure : 0;
            start = dot + 1;
            continue;
        }
        // A line that multiplies: an int, a float or a double, its value its own times the factor (any number encodes the
        // field).
        const bool multiplies = line.times != 0;
        target = encode(*found, multiplies ? "0" : line.set.value);
        target.whole = found->type == "IntProperty";
        target.wide = found->type == "DoubleProperty";
        if ((line.adds && found->type != "FloatProperty") ||
            (multiplies && found->type != "FloatProperty" && !target.whole && !target.wide))
            target.size = 0;
        target.offset += base;
        if (!target.size && !line.told) {
            line.told = true;
            g_host->log(g_host, std::format("{}: {} cannot be set to {} ({}{})", line.set.label, line.set.field, line.set.value,
                                            found->type, found->type == "BoolProperty" && !found->boolMask ? ", its bit unread" : "").c_str());
        }
        break;
    }
    return line.targets[objectClass] = target;
}

// A line that adds: whether its field may be written. One by offset must hold what a view could be: after a game update
// moved it, it holds something else (a pointer, a flag). A reflected float is the field named, whatever it holds (0 in a
// mode whose view is off).
bool plausible(Line& line, std::uint64_t bits)
{
    const float view = floatOf(bits);
    if (line.offset < 0 || (view >= kViewMin && view <= kViewMax))
        return true;
    if (!std::exchange(line.told, true))
        g_host->log(g_host, std::format("{}: {} holds {}, not a view: left alone", line.set.label, line.set.field, view).c_str());
    return false;
}

// A line that adds: what the game wrote in the field since our last write (its own change of view), or nullopt if
// the field still holds ours.
std::optional<std::uint64_t> gameWrote(std::uintptr_t object, const Target& target, const Original& original)
{
    const auto now = fieldOf(object, target);
    return now && bitsOf(target, *now) != original.written ? std::optional(bitsOf(target, *now)) : std::nullopt;
}

// The value written on the object if the game put its own back (or the degrees changed): the line's objects known.
// A line that adds: a value the game wrote itself since (its own change of view) becomes the field's own.
void hold(Group& group, Line& line, const xm::unreal::Reader& ue, std::uintptr_t object, Original& original)
{
    const Target target = targetOf(line, ue, ue.classOf(object));
    if (!target.size)
        return;
    if (const auto own = line.adds ? gameWrote(object, target, original) : std::nullopt) {
        if (!plausible(line, *own))
            return;
        original.value = *own;
    }
    original.written = valueOf(group, line, target, original.value);
    put(object, target, original.written);
}

// The objects' own values put back, for every line of the group.
void giveBack(Group& group, const xm::unreal::Reader& ue)
{
    group.applied = false;
    for (Line& line : group.lines) {
        for (const auto& [object, original] : line.originals)
            if (same(ue, object, original))
                if (const Target target = targetOf(line, ue, ue.classOf(object)); target.size) {
                    // A line that adds: a value the game wrote since our last is its own, and stays.
                    if (line.adds && (!fieldOf(object, target) || gameWrote(object, target, original)))
                        continue;
                    put(object, target, original.value);
                }
        line.originals.clear();
        line.templates.clear();
    }
}

// One walk of the object table for all the lines; the objects already set looked at first.
void work(Group& group, const xm::unreal::Reader& ue)
{
    if (!isOn(group) || group.blocked) {
        giveBack(group, ue);
        return;
    }
    group.applied = true;
    const auto started = std::chrono::steady_clock::now();
    struct SetTemplate {
        Line* line;
        std::uintptr_t structure;
        std::uint64_t value;
    };
    std::vector<SetTemplate> setTemplates; // the templates this walk sets: known to the next walks
    for (Line& line : group.lines) {
        // Objects freed (or replaced at their address) are forgotten; the others keep the value, set again if the game
        // put its own back.
        std::erase_if(line.originals, [&](const auto& entry) { return !same(ue, entry.first, entry.second); });
        for (auto& [object, original] : line.originals)
            hold(group, line, ue, object, original);
    }
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
        const std::uintptr_t object = ue.object(i);
        const std::uintptr_t structure = object ? ue.classOf(object) : 0;
        if (!structure)
            continue;
        const std::vector<bool>& kind = kindOf(group, ue, structure);
        for (std::size_t l = 0; l < group.lines.size(); ++l) {
            Line& line = group.lines[l];
            if (!kind[l] || line.originals.contains(object) || (!line.objectName.empty() && ue.nameOf(object) != line.objectName))
                continue;
            // Degrees go to live objects, not to a template (the class's default object, a blueprint's component
            // template): an object made from it would copy them, and get them twice.
            // Nor fields by their offset (a choice's): the default object holds none of what the game copies at start.
            // Nor factors: an object loaded later from a multiplied default would be multiplied twice.
            const std::string name = ue.nameOf(object); // slow to read: once
            const bool isTemplate = name.starts_with("Default__") || name.ends_with("_GEN_VARIABLE"); // what objects are made from
            if ((line.adds || line.offset >= 0 || line.times != 0) && isTemplate)
                continue;
            const Target target = targetOf(line, ue, structure);
            const auto now = target.size ? fieldOf(object, target) : std::nullopt;
            if (!now || (line.adds && !plausible(line, bitsOf(target, *now))))
                continue;
            // A field by its offset holds one of the values its label knows, or the game moved it: left alone.
            if (!line.allowed.empty() && !std::ranges::contains(line.allowed, bitsOf(target, *now))) {
                g_host->log(g_host, std::format("{}: {} of {} holds {:#x}, none of the values known: the option is left alone",
                                                group.label, line.set.field, ue.nameOf(structure), bitsOf(target, *now)).c_str());
                group.blocked = true;
                giveBack(group, ue);
                return;
            }
            std::uint64_t own = bitsOf(target, *now);
            if (isTemplate)
                setTemplates.push_back({&line, structure, own});
            else if (const auto made = line.templates.find(structure);
                     made != line.templates.end() && own == bitsOf(target, valueOf(group, line, target, own)))
                own = made->second; // made from a template set: its value is ours, the template's own is the object's
            Original& original = line.originals[object] = {own, objects::indexOf(*g_host, object)};
            ++line.setInWalk;
            original.written = valueOf(group, line, target, original.value);
            put(object, target, original.written);
        }
    }
    for (const SetTemplate& set : setTemplates)
        set.line->templates.try_emplace(set.structure, set.value);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    // Degrees given and nothing to give them to (a class an update renamed): said once, the choice would do nothing.
    if (group.degrees && std::ranges::all_of(group.lines, [](const Line& line) { return line.originals.empty(); }) &&
        !std::exchange(group.toldEmpty, true))
        g_host->log(g_host, std::format("{}: no object found for its lines ({} ms): the degrees go nowhere", group.label, ms).c_str());
    for (Line& line : group.lines)
        if (const std::size_t set = std::exchange(line.setInWalk, 0))
            g_host->log(g_host, std::format("{}: {} {} {} ({} in all, walk {} ms)", line.set.label, set, line.set.field,
                                            line.adds    ? std::format("given {:+} degrees", degreesOf(group))
                                            : line.times ? std::format("given their own times {}", line.times)
                                                         : "set to " + line.set.value,
                                            line.originals.size(), ms).c_str());
}

// The group's line for a manifest line, its class split from an object's name ("Class:ObjectName").
Line& lineOf(Group& group, const xm::ManifestSet& line)
{
    Line& added = group.lines.emplace_back();
    added.set = line;
    const std::size_t colon = line.objectClass.find(':');
    added.objectClass = line.objectClass.substr(0, colon);
    if (colon != std::string::npos)
        added.objectName = line.objectClass.substr(colon + 1);
    return added;
}

} // namespace

void add(const PwHost* host, const std::vector<xm::ManifestSet>& lines, PwPage* page)
{
    g_host = host;
    for (const xm::ManifestSet& line : lines) {
        auto group = std::ranges::find(g_groups, line.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = line.label;
            group = std::prev(g_groups.end());
            host->toggle(page, line.label.c_str(), &group->on);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
        group->watch |= line.watch;
        lineOf(*group, line);
    }
}

void addDegrees(const PwHost* host, const std::vector<xm::ManifestSet>& lines, float* degrees)
{
    if (lines.empty())
        return;
    g_host = host;
    Group& group = g_groups.emplace_back();
    group.label = lines.front().label;
    group.degrees = degrees;
    group.watch = true; // a camera mode is made when the game first takes it (sprinting, a fight)
    for (const xm::ManifestSet& line : lines) {
        Line& added = lineOf(group, line);
        added.set.value = "0"; // a float field: the degrees are added to its own value
        added.adds = true;
        if (const std::string& field = line.field; field.starts_with("0x")) // checked by the manifest's reader
            std::from_chars(field.data() + 2, field.data() + field.size(), added.offset, 16);
    }
}

void addChoices(const PwHost* host, const std::vector<xm::ManifestChoice>& lines, const std::vector<xm::ManifestRefresh>& refreshes,
                PwPage* page)
{
    g_host = host;
    for (const xm::ManifestChoice& choice : lines) {
        auto row = std::ranges::find(g_rows, choice.set.label, &ChoiceRow::label);
        if (row == g_rows.end()) {
            g_rows.emplace_back().label = choice.set.label;
            row = std::prev(g_rows.end());
            // A choice of factors: its options "×1", "×1.5"..., with the switches as a scale's (the manifest's reader
            // checked that its label's lines give the same).
            for (const float factor : choice.factors)
                row->options.push_back(xm::syntax::factorName(factor));
            row->factors = !choice.factors.empty();
            if (row->factors)
                rows::asSwitch(row->label);
        }
        if (choice.factors.empty() && !std::ranges::contains(row->options, choice.option))
            row->options.push_back(choice.option);
    }
    for (const xm::ManifestRefresh& line : refreshes)
        if (auto row = std::ranges::find(g_rows, line.label, &ChoiceRow::label); row != g_rows.end())
            row->refreshes.push_back(line);
        else
            host->log(host, std::format("refresh {}: no choice row of that label", line.label).c_str());
    for (ChoiceRow& row : g_rows) {
        for (const std::string& option : row.options)
            row.names.push_back(option.c_str());
        // Each option but the game's own: a group of set lines, on while the row shows it.
        for (int option = 1; option < static_cast<int>(row.options.size()); ++option) {
            Group& group = g_groups.emplace_back();
            group.label = row.label + ": " + row.options[option];
            group.choice = &row.seen;
            group.option = option;
            for (const xm::ManifestChoice& choice : lines) {
                const bool times = !choice.factors.empty(); // every line of its label, each in every option's group
                if (choice.set.label != row.label || (!times && choice.option != row.options[option]))
                    continue;
                Line& added = lineOf(group, choice.set);
                if (times)
                    added.times = choice.factors[static_cast<std::size_t>(option)];
                if (const auto raw = xm::rawField(choice.set.field)) { // checked by the manifest's reader
                    added.offset = raw->offset;
                    added.rawSize = raw->size;
                    // What the field may hold: the values the label's lines give it, the game's own among them.
                    for (const xm::ManifestChoice& other : lines)
                        if (other.set.label == row.label && other.set.objectClass == choice.set.objectClass &&
                            other.set.field == choice.set.field)
                            added.allowed.push_back(bitsOfNumber(other.set.value, added.rawSize));
                }
            }
        }
        host->choice(page, row.label.c_str(), &row.index, row.names.data(), static_cast<int>(row.names.size()));
        host->describe(page, descriptions::of(row.label, row.factors ? xm::modules::kFactorChoiceLine
                                                                     : "The game's own value first; another one is set while chosen."));
    }
}

void start(xm::unreal::Holder& holder)
{
    if (g_groups.empty())
        return;
    // The holder's reader, copied once a character is there (the holder runs requests only then).
    static std::optional<xm::unreal::Reader> reader;
    static std::atomic<bool> ready = false;
    holder.run([](const xm::unreal::Reader& ue, std::uintptr_t) {
        reader = ue;
        ready = true;
    });
    // At once when a switch goes on, then every kEveryMs or kWatchEveryMs (objects loaded since get the value too), and
    // once after it goes off.
    std::thread([&holder] { // the holder lives until the game exits
        for (;; Sleep(100)) {
            if (!ready)
                continue;
            for (ChoiceRow& row : g_rows)
                row.seen = std::atomic_ref(row.index).load();
            // Groups going off first: one option of a choice gives the game its values back before another sets its own,
            // which then keeps the game's as what to give back.
            std::vector<Group*> order;
            for (Group& group : g_groups)
                if (!isOn(group))
                    order.push_back(&group);
            for (Group& group : g_groups)
                if (isOn(group))
                    order.push_back(&group);
            for (Group* each : order) {
                Group& group = *each;
                const bool on = isOn(group);
                const unsigned long long now = GetTickCount64();
                const bool changed = degreesOf(group) != group.degreesWritten; // other degrees: written at once
                if ((!on && !group.applied) ||
                    (on && group.applied && !changed && now - group.lastRun < (group.watch ? kWatchEveryMs : kEveryMs)))
                    continue;
                group.degreesWritten = degreesOf(group);
                work(group, *reader);
                group.lastRun = GetTickCount64();
            }
            // The option now set: what the game drew once from the value drawn again.
            for (ChoiceRow& row : g_rows)
                if (row.seen != row.refreshed) {
                    row.refreshed = row.seen;
                    refresh(row, *reader, holder);
                }
        }
    }).detach();
}

} // namespace sets
