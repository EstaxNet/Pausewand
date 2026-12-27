// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The manifest's set lines, its choice lines, and the menu's own. While a switch is on, a field of every object of a class (or deriving
// from it) holds the line's value, the objects loaded since too; when it goes off, each object gets back the value it
// had. Objects freed meanwhile are left alone: their memory may hold something else by then. Only memory is read and
// written, but for a choice row's refresh lines, called on the holder's thread: the walks run on a thread of their own,
// with their own reader, rather than in slices on the holder's thread, which other requests keep busy (a walk of 1.9 s
// took 43 s in slices there).

#include "sets.hpp"

#include "held_reader.hpp"
#include "switch_groups.hpp"
#include "objects.hpp"
#include "rows.hpp"
#include "../common/factor_choice.hpp"
#include "../common/module.hpp"
#include "../common/page_rows.hpp"

#include "core/amount.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <DirectXPackedVector.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sets {
namespace {

using DirectX::PackedVector::HALF;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;

using xm::modules::g_host;
using xm::modules::say;

constexpr unsigned long long kEveryMs = 15000;     // a new walk while on: definitions load rarely
constexpr unsigned long long kWatchEveryMs = 1000; // the same for a "watch" line: a menu's widgets, made at each opening
constexpr std::string_view kDefault = "Default__"; // a class's default object is named so, then the class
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
    bool half = false;  // a half float, 2 bytes (in the executable's tables)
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
    std::string objectClass, objectName; // "Class:ObjectName": only the objects so named (xm::nameMatches)
    // Factors for what objects are made from, named so by the line: the objects made since copy the product.
    bool namesDefaults() const { return objectName.starts_with(kDefault); }
    bool adds = false;                   // a float field given its own value plus the group's degrees
    // A times choice's factor: an int, float or double field given its own value times it, its own read when first set.
    // shortcut: a value the game writes itself later is overwritten, and not given back; adopt it (as gameWrote does
    // for degrees) once a game's times line needs it.
    std::optional<float> times;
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
    // A field through containers ("Sets[].Items[].MostHeld"): its steps; the objects walked are kept in originals
    // (their value unused), each instance of the field set in spots, per object, in the order the walk finds them.
    std::vector<std::string> steps;
    struct Spotted {
        std::uintptr_t address = 0; // where it was when written
        std::uint64_t original = 0, written = 0;
    };
    std::unordered_map<std::uintptr_t, std::vector<Spotted>> spots;
    bool templateOnly = false;  // the walk under way met its class's template, which a line through containers leaves
    bool toldTemplate = false;  // said once that only a template holds it
    std::optional<xm::RawField> entry; // a choice's field in named entries of a table out of reflection: a spot in each
    std::optional<xm::ExeField> exe;   // a choice's field in a table of the executable: a spot in each entry
    bool nested() const { return !steps.empty() || entry || exe; }
};

// The object as it was set: still alive, at the same index. A line in the executable has it for its only object.
bool same(const xm::unreal::Reader& ue, const Line& line, std::uintptr_t object, const Original& original)
{
    return line.exe || objects::alive(ue, *g_host, object, original.index);
}

struct Group {
    std::string label;
    bool* on = nullptr;     // the switch, written by the menu
    std::deque<Line> lines;
    unsigned long long lastRun = 0;
    bool applied = false; // some object holds the value: there is something to give back
    bool watch = false;   // a line looks for new objects every second
    // Per class: which lines it is, or derives from, the line's class. Each class named once, its parents too: a name
    // read as text for each class and line slowed the first walk to 26 s.
    struct Kind {
        std::vector<bool> lines;
        std::int32_t index = -1; // the class's in the object table (forgetFreed)
    };
    std::unordered_map<std::uintptr_t, Kind> kinds;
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
    return group.degrees ? degreesOf(group) != 0 : switchedOn(group.on);
}

// A float field's value and its bytes.
float floatOf(std::uint64_t bits) { return std::bit_cast<float>(static_cast<std::uint32_t>(bits)); }
std::uint64_t bitsOfFloat(float value) { return std::bit_cast<std::uint32_t>(value); }

// What the object's field gets: the line's value, the field's own plus the degrees, or its own times the factor.
std::uint64_t valueOf(Group& group, const Line& line, const Target& target, std::uint64_t original)
{
    if (line.times) {
        const float times = *line.times;
        if (line.exe && line.exe->number == xm::ExeField::Number::Divisor) {
            constexpr float kLeast = 1e-4f; // x0: next to nothing, and no infinite number given to the game
            return bitsOfFloat(floatOf(original) / std::max(times, kLeast));
        }
        if (target.half) {
            constexpr float kMostHalf = 65504; // a half float's most: past it, an infinite number given to the game
            return XMConvertFloatToHalf(std::clamp(XMConvertHalfToFloat(static_cast<HALF>(original)) * times, -kMostHalf, kMostHalf));
        }
        if (target.wide)
            return std::bit_cast<std::uint64_t>(std::bit_cast<double>(original) * times);
        if (target.whole)
            return static_cast<std::uint32_t>(xm::wholeOf(static_cast<double>(static_cast<std::int32_t>(original)) * times));
        return bitsOfFloat(floatOf(original) * times);
    }
    return line.adds ? bitsOfFloat(floatOf(original) + degreesOf(group)) : target.value;
}

const std::vector<bool>& kindOf(Group& group, const xm::unreal::Reader& ue, std::uintptr_t structure, int depth = 0)
{
    if (const auto known = group.kinds.find(structure); known != group.kinds.end())
        return known->second.lines;
    const std::uintptr_t parent = depth < xm::unreal::kMaxClassDepth ? ue.superOf(structure) : 0;
    std::vector<bool> kind = parent ? kindOf(group, ue, parent, depth + 1) : std::vector<bool>(group.lines.size());
    const std::string name = ue.nameOf(structure);
    for (std::size_t l = 0; l < group.lines.size(); ++l)
        kind[l] = kind[l] || name == group.lines[l].objectClass;
    Group::Kind& made = group.kinds[structure] = {std::move(kind), objects::indexOf(*g_host, structure)};
    return made.lines;
}

// What was read of a class the game freed since (a load), another maybe made at its address: read again.
void forgetFreed(Group& group, const xm::unreal::Reader& ue)
{
    std::erase_if(group.kinds, [&](const auto& known) {
        const auto& [structure, kind] = known;
        if (objects::alive(ue, *g_host, structure, kind.index))
            return false;
        for (Line& line : group.lines) {
            line.targets.erase(structure);
            line.templates.erase(structure);
        }
        return true;
    });
}
std::deque<Group> g_groups;

// A choice row, and what its refresh lines call once the option the menu shows is set.
struct ChoiceRow {
    std::string label;
    std::vector<std::string> options; // in the order the lines give them, the game's own first (multiplies(): none)
    int index = 0;                    // the menu's
    int seen = 0;                     // the menu's, read once per pass of the thread: its groups and refresh agree
    int refreshed = 0;                // the option the refresh lines were last called for
    std::vector<xm::ManifestRefresh> refreshes;
    // A choice of factors (times lines): two groups of the same lines take turns, one giving the game its own back as the
    // other sets its product, whatever the factor (typed ones too).
    std::vector<float> steps; // the factors its lines give
    xm::modules::FactorChoice factor;
    float seenFactor = xm::modules::kOwnFactor; // the factor of the group `seen` names
    bool multiplies() const { return !steps.empty(); }
};
std::deque<ChoiceRow> g_rows; // lives as long as the game: the menu keeps pointers into it

constexpr int kTurns = 2; // the groups of a choice of factors

// Another factor chosen: the group that was off takes it and is the one seen, or none at 1.
void takeTurns(ChoiceRow& row)
{
    const float factor = row.factor.factor();
    if (factor == row.seenFactor)
        return;
    row.seenFactor = factor;
    row.seen = factor == xm::modules::kOwnFactor ? 0 : row.seen == 1 ? kTurns : 1;
    for (Group& group : g_groups)
        if (group.choice == &row.seen && group.option == row.seen)
            for (Line& line : group.lines)
                line.times = factor;
}

// Calls the row's refresh lines on every live object of their class (default objects left out), on the holder's thread.
void refresh(const ChoiceRow& row, const xm::unreal::Reader& ue, xm::unreal::Holder& holder)
{
    for (const xm::ManifestRefresh& line : row.refreshes) {
        const std::uintptr_t wanted = objects::classNamed(ue, *g_host, line.objectClass);
        std::vector<std::pair<std::uintptr_t, std::int32_t>> found; // each object and its index in the object table
        if (wanted)
            ue.eachObject([&](std::uintptr_t object) {
                if (ue.classOf(object) == wanted && !objects::isDefault(ue, object))
                    found.emplace_back(object, objects::indexOf(*g_host, object));
            });
        holder.run([line, wanted, found, label = row.label](const xm::unreal::Reader& ue, std::uintptr_t) {
            const std::uintptr_t function = found.empty() ? 0 : calls::findFunction(ue, wanted, line.function); // one class
            for (const auto& [object, index] : found) {
                if (!objects::alive(ue, *g_host, object, index)) // freed since (a load tore the HUD down)
                    continue;
                if (const std::string failed = function ? objects::callBare(ue, *g_host, object, function) : "no such function"; !failed.empty())
                    say(std::format("{}: {} on {}: {}", label, line.function, ue.nameOf(object), failed));
            }
            say(std::format("{}: {} called on {} {}", label, line.function, found.size(), line.objectClass));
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

// `text` as the target's number; the target left as it is (size 0) if it is none.
template <typename Number>
void numberInto(Target& target, const std::string& text)
{
    Number number{};
    if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{})
        std::memcpy(&target.value, &number, target.size = sizeof(number));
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
        numberInto<std::int32_t>(target, text);
    } else if (field.type == "FloatProperty") {
        numberInto<float>(target, text);
    } else if (field.type == "DoubleProperty") {
        numberInto<double>(target, text);
    } else if ((field.type == "ObjectProperty" || field.type == "ClassProperty") && text == "none") {
        target.size = 8; // no object: what the game would use there is not used
    }
    return target;
}

// The bytes to write in the line's last field (at its offset in its structure); size 0, said once, when it cannot be.
// A line that multiplies: an int, a float or a double, its value its own times the factor (any number encodes it).
Target encodeLast(Line& line, const xm::unreal::Field& found)
{
    const bool multiplies = line.times.has_value();
    Target target = encode(found, multiplies ? "0" : line.set.value);
    target.whole = found.type == "IntProperty";
    target.wide = found.type == "DoubleProperty";
    if ((line.adds && found.type != "FloatProperty") || (multiplies && found.type != "FloatProperty" && !target.whole && !target.wide))
        target.size = 0;
    if (!target.size && !std::exchange(line.told, true))
        say(std::format("{}: {} cannot be set to {} ({}{})", line.set.label, line.set.field, line.set.value, found.type,
                                        found.type == "BoolProperty" && !found.boolMask ? ", its bit unread" : ""));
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
            say(std::format("{}: {} is past the end of {} ({} bytes): left alone", line.set.label, line.set.field,
                                            ue.nameOf(objectClass), ue.structSize(objectClass)));
        return line.targets[objectClass] = Target{};
    }
    std::int32_t base = 0; // where the structure walked into starts
    for (std::size_t start = 0; structure;) {
        const std::size_t dot = line.set.field.find('.', start);
        const std::string name = line.set.field.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        // Not objects::fieldOf: it keeps its answers by address, and a class freed by a load is read again here (forgetFreed).
        const auto found = ue.fieldWhere(structure, [&](const auto& field) { return field.name == name; });
        if (!found)
            break;
        if (dot != std::string::npos) { // into the structure the field holds
            base += found->offset;
            structure = found->type == "StructProperty" ? found->structure : 0;
            start = dot + 1;
            continue;
        }
        target = encodeLast(line, *found);
        target.offset += base;
        break;
    }
    return line.targets[objectClass] = target;
}

// A field reached through containers: where one of its instances is, and its bytes (offset 0 from there).
struct Spot {
    std::uintptr_t address;
    Target target;
};

// The key of the map whose value an element is: where it is, and its property's type; none (0) out of a map.
struct MapKey {
    std::uintptr_t address = 0;
    std::string type;
};

// The name the element at `at` (a `structure`, maybe a map's value under `key`) gives its where field: an object's, an
// FName's or a gameplay tag's (an FName first), a text key's; "" if none.
std::string whereName(const Line& line, const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, const MapKey& key)
{
    constexpr std::int32_t kMostKeyCharacters = 256;
    if (line.set.whereField == xm::ManifestSet::kWhereKey && key.type == "StrProperty") { // an FString key: its text
        std::uint8_t fstring[objects::kFStringBytes] = {};
        return key.address && g_host->read(key.address, fstring, sizeof(fstring)) ? objects::stringOf(*g_host, fstring, kMostKeyCharacters) : std::string{};
    }
    std::uintptr_t there = key.address;
    std::string type = key.type;
    if (line.set.whereField != xm::ManifestSet::kWhereKey) {
        const auto field = objects::fieldOf(ue, structure, line.set.whereField);
        if (!field || field->offset < 0)
            return {};
        there = at + static_cast<std::uintptr_t>(field->offset);
        type = field->type;
    }
    const bool object = type == "ObjectProperty";
    if (!object && type != "NameProperty" && type != "StructProperty") // a number's key names nothing
        return {};
    std::uint64_t held = 0; // an object's address, or an FName: its index, then its number ("Coin_1")
    if (!there || !g_host->read(there, &held, sizeof(held)) || !held)
        return {};
    return object ? ue.nameOf(static_cast<std::uintptr_t>(held))
                  : ue.name(static_cast<std::uint32_t>(held), static_cast<std::uint32_t>(held >> 32));
}

// Whether the line's where (none: every element) keeps the element at `at`, as whereName names it.
bool chosen(const Line& line, const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, const MapKey& key)
{
    return line.set.whereField.empty() || std::ranges::contains(line.set.whereNames, whereName(line, ue, at, structure, key));
}

// The elements themselves of an array or a map of numbers at `fieldAt` ("Cooldowns{}"): each a spot, a map's values among
// those whose key its where line chooses.
void elementSpots(Line& line, const xm::unreal::Reader& ue, const xm::unreal::Field& container, std::uintptr_t fieldAt, std::vector<Spot>& out)
{
    const bool isMap = container.type == "MapProperty";
    const xm::unreal::Field element{.offset = 0, .type = container.elementType, .name = container.name, .size = container.elementSize};
    const auto elements = isMap ? objects::mapElements(*g_host, fieldAt, container.mapStride)
                                : objects::arrayElements(*g_host, fieldAt, container.elementSize);
    for (const std::uintptr_t each : elements) {
        if (!chosen(line, ue, 0, 0, isMap ? MapKey{each, container.keyType} : MapKey{}))
            continue;
        if (Target target = encodeLast(line, element); target.size)
            out.push_back({each + static_cast<std::uintptr_t>(isMap ? container.valueOffset : 0), target});
    }
}

// Every instance of the line's field the steps lead to from `at`, a `structure`: "Name[]" each element of an array,
// "Name{}" each value of a map, "Name" a structure held; the last the field itself, in elements its where line chooses.
void spotsIn(Line& line, const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, std::span<const std::string> steps,
             const MapKey& key, std::vector<Spot>& out)
{
    const objects::Step step = objects::stepOf(steps.front());
    const auto field = objects::fieldOf(ue, structure, step.name);
    if (!field || field->offset < 0)
        return;
    const std::uintptr_t fieldAt = at + static_cast<std::uintptr_t>(field->offset);
    if (steps.size() == 1 && (step.eachValue || step.eachElement)) {
        const bool fits = field->type == "MapProperty" ? step.eachValue : step.eachElement && field->type == "ArrayProperty";
        if (fits && !field->elementStructure)
            elementSpots(line, ue, *field, fieldAt, out);
        return;
    }
    if (steps.size() == 1) {
        if (!chosen(line, ue, at, structure, key))
            return;
        Target target = encodeLast(line, *field);
        if (target.size) {
            const std::uintptr_t address = at + static_cast<std::uintptr_t>(target.offset);
            target.offset = 0;
            out.push_back({address, target});
        }
        return;
    }
    // A structure held keeps the key of the map value it is in.
    objects::throughStep(*g_host, step, *field, fieldAt, [&](std::uintptr_t place, std::uintptr_t within, std::uintptr_t element) {
        spotsIn(line, ue, place, within, steps.subspan(1),
                step.eachValue ? MapKey{element, field->keyType} : step.eachElement ? MapKey{} : key, out);
    });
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
        say(std::format("{}: {} holds {}, not a view: left alone", line.set.label, line.set.field, view));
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

// Where the field's lists lead from what a table's entry points to: that place itself without lists.
std::vector<std::uintptr_t> throughLists(const xm::ExeField& field, std::uintptr_t pointed)
{
    std::vector<std::uintptr_t> places{pointed};
    for (const xm::ExeField::List& list : field.lists) {
        std::vector<std::uintptr_t> elements;
        for (const std::uintptr_t place : places)
            for (const std::uintptr_t element : objects::tableEntries(*g_host, place + static_cast<std::uintptr_t>(list.at), list.stride)) {
                std::int32_t kind = 0;
                if (list.kindAt < 0 || (g_host->read(element + static_cast<std::uintptr_t>(list.kindAt), &kind, sizeof kind) && list.takes(kind)))
                    elements.push_back(element);
            }
        places = std::move(elements);
    }
    return places;
}

// Where the field is for each entry it takes of the executable's table. A block two entries share is one place: never
// multiplied twice.
std::vector<std::uintptr_t> exePlaces(const xm::ExeField& field, std::uintptr_t executable)
{
    std::vector<std::uintptr_t> places;
    std::unordered_set<std::uintptr_t> met;
    const auto entries = objects::tableEntries(*g_host, executable + static_cast<std::uintptr_t>(field.table), field.stride);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::uintptr_t pointed = 0;
        if (!field.takes(static_cast<std::int32_t>(i)) ||
            !g_host->read(entries[i] + static_cast<std::uintptr_t>(field.pointer), &pointed, sizeof pointed) || !pointed)
            continue;
        for (const std::uintptr_t holder : throughLists(field, pointed))
            if (const std::uintptr_t place = holder + static_cast<std::uintptr_t>(field.inner); met.insert(place).second)
                places.push_back(place);
    }
    return places;
}

// The line's spots in the executable's table (exePlaces). One that is no factor (not a number, below 0 or past
// kMostFactor) says the table is not the one meant: none is written, said once. What we wrote there ourselves is not
// asked (its own times the factor may be past kMostFactor).
std::vector<Spot> exeSpots(Line& line, std::uintptr_t executable)
{
    constexpr float kMostFactor = 1000; // a game's own factor, or what a weapon hits for, at most
    const auto kept = line.spots.find(executable);
    const auto ours = [&](std::uintptr_t address, std::uint64_t bits) {
        return kept != line.spots.end() &&
               std::ranges::any_of(kept->second, [&](const Line::Spotted& spot) { return spot.address == address && spot.written == bits; });
    };
    using Number = xm::ExeField::Number;
    const Number number = line.exe->number;
    const Target target{.offset = 0, .size = number == Number::Half ? sizeof(HALF) : sizeof(float), .whole = number == Number::Int, .half = number == Number::Half};
    const auto factorIn = [&](std::uint64_t bits) {
        return target.whole ? static_cast<float>(static_cast<std::int32_t>(bits)) : target.half ? XMConvertHalfToFloat(static_cast<HALF>(bits)) : floatOf(bits);
    };
    std::vector<Spot> found;
    for (const std::uintptr_t place : exePlaces(*line.exe, executable)) {
        const auto bits = fieldOf(place, target);
        const float factor = bits ? factorIn(*bits) : -1.0f;
        if (!(factor >= 0 && factor <= kMostFactor) && !(bits && ours(place, *bits))) {
            found.clear();
            break;
        }
        found.push_back({place, target});
    }
    if (found.empty() && !std::exchange(line.told, true))
        say(std::format("{}: no factors at {}: left alone", line.set.label, line.set.field));
    return found;
}

// The field in each entry of these names of the object's table (RawField's); none when there is no such entry.
std::vector<Spot> entrySpots(const Line& line, const xm::unreal::Reader& ue, std::uintptr_t object)
{
    std::vector<Spot> found;
    for (const std::uintptr_t at : objects::namedEntries(ue, *g_host, object, *line.entry))
        found.push_back({at, Target{0, line.entry->size, bitsOfNumber(line.set.value, line.entry->size)}});
    return found;
}

// Each instance of a line through containers in the object, where it is now: a container the game grew or rebuilt
// holds its elements elsewhere, the old addresses freed (never written to again).
std::vector<Spot> spotsOf(Line& line, const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t structure)
{
    if (line.exe)
        return exeSpots(line, object);
    if (line.entry)
        return entrySpots(line, ue, object);
    std::vector<Spot> found;
    spotsIn(line, ue, object, structure, line.steps, MapKey{}, found);
    return found;
}

// Which element kept before each one found now is: the one at the same address (an element added or removed elsewhere
// moves no other in a map, nor those before it in an array), or, when no address is left (the container rebuilt or
// grown elsewhere), the one at the same place in the walk. None: an element new to us.
std::vector<std::optional<std::size_t>> matchSpots(const std::vector<Spot>& found, const std::vector<Line::Spotted>& kept)
{
    std::unordered_map<std::uintptr_t, std::size_t> at;
    for (std::size_t k = 0; k < kept.size(); ++k)
        at.emplace(kept[k].address, k);
    const bool moved = std::ranges::none_of(found, [&](const Spot& spot) { return at.contains(spot.address); });
    std::vector<std::optional<std::size_t>> match(found.size());
    for (std::size_t i = 0; i < found.size(); ++i)
        if (const auto same = at.find(found[i].address); same != at.end())
            match[i] = same->second;
        else if (moved && i < kept.size())
            match[i] = i;
    return match;
}

// A line through containers: the object's own values put back where the walk finds them still holding what was
// written (matched as matchSpots says). False: the executable's table is unread this time, to be asked again.
bool giveSpotsBack(Line& line, const xm::unreal::Reader& ue, std::uintptr_t object)
{
    const auto kept = line.spots.find(object);
    if (kept == line.spots.end())
        return true;
    const std::vector<Spot> found = spotsOf(line, ue, object, ue.classOf(object));
    if (line.exe && found.empty())
        return false;
    const std::vector<std::optional<std::size_t>> match = matchSpots(found, kept->second);
    for (std::size_t i = 0; i < found.size(); ++i)
        if (const auto now = fieldOf(found[i].address, found[i].target);
            match[i] && now && bitsOf(found[i].target, *now) == bitsOf(found[i].target, kept->second[*match[i]].written))
            put(found[i].address, found[i].target, kept->second[*match[i]].original);
    return true;
}

// The objects' own values put back, for every line of the group.
void giveBack(Group& group, const xm::unreal::Reader& ue)
{
    group.applied = false;
    for (Line& line : group.lines) {
        bool given = true;
        for (const auto& [object, original] : line.originals)
            if (line.nested() && same(ue, line, object, original))
                given &= giveSpotsBack(line, ue, object);
        if (!given) { // its own values kept, given back at a next pass (applied asks for one)
            group.applied = true;
            continue;
        }
        line.spots.clear();
        for (const auto& [object, original] : line.originals)
            if (!line.nested() && same(ue, line, object, original))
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

// A line through containers: each instance of its field in the object set, walked again at each pass (elements moved,
// added). Matched as matchSpots says: one still holding what was written keeps its own value, another is the game's (a
// new element, a container rebuilt).
void setSpots(Group& group, Line& line, const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t structure)
{
    const std::vector<Spot> found = spotsOf(line, ue, object, structure);
    if (line.exe && found.empty()) // unread this time: the own values stay known, or ours would pass for them next time
        return;
    std::vector<Line::Spotted>& kept = line.spots[object];
    const std::vector<std::optional<std::size_t>> match = matchSpots(found, kept);
    std::vector<Line::Spotted> spots(found.size());
    for (std::size_t i = 0; i < found.size(); ++i) {
        const Spot& spot = found[i];
        spots[i].address = spot.address;
        const auto now = fieldOf(spot.address, spot.target);
        if (!now)
            continue; // left as 0, 0: unread, so never given back over
        const std::uint64_t own = bitsOf(spot.target, *now);
        const bool ours = match[i] && own == bitsOf(spot.target, kept[*match[i]].written);
        // An entry's field holds one of the values its label knows (ours is one), or the game moved it: left alone, said
        // once. Asked even of a field matched: one left alone is kept as 0, and would pass for ours while it holds 0.
        if (!line.allowed.empty() && !std::ranges::contains(line.allowed, own)) {
            if (!std::exchange(line.told, true))
                say(std::format("{}: {} holds {:#x}, none of the values known: left alone", group.label, line.set.field, own));
            continue;
        }
        spots[i].original = ours ? kept[*match[i]].original : own;
        spots[i].written = valueOf(group, line, spot.target, spots[i].original);
        put(spot.address, spot.target, spots[i].written);
        if (!match[i])
            ++line.setInWalk;
    }
    kept = std::move(spots);
}

// The objects the group's lines already set, looked at again without a walk.
void holdKnown(Group& group, const xm::unreal::Reader& ue)
{
    for (Line& line : group.lines) {
        // Objects freed (or replaced at their address) are forgotten; the others keep the value, set again if the game
        // put its own back.
        std::erase_if(line.originals, [&](const auto& entry) { return !same(ue, line, entry.first, entry.second); });
        if (line.nested()) {
            std::erase_if(line.spots, [&](const auto& entry) { return !line.originals.contains(entry.first); });
            for (const auto& [object, original] : line.originals)
                setSpots(group, line, ue, object, ue.classOf(object));
            continue;
        }
        for (auto& [object, original] : line.originals)
            hold(group, line, ue, object, original);
    }
}

// What a walk of `ms` milliseconds did, in the log: a line's objects set in it, and once, a line that sets nothing.
void sayWalk(Group& group, long long ms)
{
    // A line through containers whose class has only its template (settings read from their default object): said
    // once, it sets nothing.
    for (Line& line : group.lines)
        if (std::exchange(line.templateOnly, false) && line.originals.empty() && !std::exchange(line.toldTemplate, true))
            say(std::format("{}: only the default object of {} holds {}, and a line through containers leaves it alone",
                                            line.set.label, line.objectClass, line.set.field));
    // Degrees given and nothing to give them to (a class an update renamed): said once, the choice would do nothing.
    if (group.degrees && std::ranges::all_of(group.lines, [](const Line& line) { return line.originals.empty(); }) &&
        !std::exchange(group.toldEmpty, true))
        say(std::format("{}: no object found for its lines ({} ms): the degrees go nowhere", group.label, ms));
    for (Line& line : group.lines)
        if (const std::size_t set = std::exchange(line.setInWalk, 0))
            say(std::format("{}: {} {} {} ({} in all, walk {} ms)", line.set.label, set, line.set.field,
                                            line.adds    ? std::format("given {:+} degrees", degreesOf(group))
                                            : line.times ? std::format("given their own times {}", *line.times)
                                                         : "set to " + line.set.value,
                                            line.originals.size(), ms));
}

// A factor's line: a default object's own value, which reads `now`. That of a class loaded since its parent's was
// multiplied copied the product: its own is the parent's, or it would be multiplied twice.
std::uint64_t ownOfTemplate(Group& group, const Line& line, const xm::unreal::Reader& ue, std::uintptr_t structure, const Target& target,
                            std::uint64_t now)
{
    const std::uintptr_t parent = ue.firstOfChain(ue.superOf(structure), [&](std::uintptr_t c) { return line.templates.contains(c); });
    if (!parent)
        return now;
    const std::uint64_t made = line.templates.at(parent);
    return now == bitsOf(target, valueOf(group, line, target, made)) ? made : now;
}

// One walk of the object table for all the lines; the objects already set looked at first.
void work(Group& group, const xm::unreal::Reader& ue)
{
    if (!isOn(group) || group.blocked) {
        giveBack(group, ue);
        return;
    }
    group.applied = true;
    forgetFreed(group, ue);
    const auto started = std::chrono::steady_clock::now();
    struct SetTemplate {
        Line* line;
        std::uintptr_t structure;
        std::uint64_t value;
    };
    std::vector<SetTemplate> setTemplates; // the templates this walk sets: known to the next walks
    holdKnown(group, ue);
    // Lines in the executable: known at once, no object to look for.
    const auto executable = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    for (Line& line : group.lines)
        if (line.exe && line.originals.try_emplace(executable).second)
            setSpots(group, line, ue, executable, 0);
    const bool walks = !std::ranges::all_of(group.lines, [](const Line& line) { return line.exe.has_value(); });
    for (std::size_t i = 0, count = walks ? ue.objectCount() : 0; i < count; ++i) {
        const std::uintptr_t object = ue.object(i);
        const std::uintptr_t structure = object ? ue.classOf(object) : 0;
        if (!structure)
            continue;
        const std::vector<bool>& kind = kindOf(group, ue, structure);
        for (std::size_t l = 0; l < group.lines.size(); ++l) {
            Line& line = group.lines[l];
            if (!kind[l] || line.originals.contains(object) || (!line.objectName.empty() && !xm::nameMatches(line.objectName, ue.nameOf(object))))
                continue;
            // Degrees go to live objects, not to a template (the class's default object, a blueprint's component
            // template): an object made from it would copy them, and get them twice.
            // Nor fields by their offset (a choice's): the default object holds none of what the game copies at start.
            // Nor factors: an object loaded later from a multiplied default would be multiplied twice (a line that
            // names the default objects sets them alone; one of a class loaded later: ownOfTemplate).
            const std::string name = ue.nameOf(object); // slow to read: once
            const bool isTemplate = name.starts_with(kDefault) || name.ends_with("_GEN_VARIABLE"); // what objects are made from
            if ((line.adds || line.offset >= 0 || (line.times && !line.namesDefaults()) || line.nested()) && isTemplate) {
                line.templateOnly |= line.nested();
                continue;
            }
            if (line.nested()) { // each instance of the field in the object's containers
                line.originals[object] = {0, objects::indexOf(*g_host, object)};
                setSpots(group, line, ue, object, structure);
                continue;
            }
            const Target target = targetOf(line, ue, structure);
            const auto now = target.size ? fieldOf(object, target) : std::nullopt;
            if (!now || (line.adds && !plausible(line, bitsOf(target, *now))))
                continue;
            // A field by its offset holds one of the values its label knows, or the game moved it: left alone.
            if (!line.allowed.empty() && !std::ranges::contains(line.allowed, bitsOf(target, *now))) {
                say(std::format("{}: {} of {} holds {:#x}, none of the values known: the option is left alone",
                                                group.label, line.set.field, ue.nameOf(structure), bitsOf(target, *now)));
                group.blocked = true;
                giveBack(group, ue);
                return;
            }
            std::uint64_t own = bitsOf(target, *now);
            if (isTemplate) {
                if (line.times)
                    own = ownOfTemplate(group, line, ue, structure, target, own);
                setTemplates.push_back({&line, structure, own});
            } else if (const auto made = line.templates.find(structure);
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
    sayWalk(group, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
}

// The group's line for a manifest line, its class split from an object's name ("Class:ObjectName").
Line& lineOf(Group& group, const xm::ManifestSet& line)
{
    Line& added = group.lines.emplace_back();
    added.set = line;
    if (line.nested())
        added.steps = objects::pathSteps(line.field);
    const std::size_t colon = line.objectClass.find(':');
    added.objectClass = line.objectClass.substr(0, colon);
    if (colon != std::string::npos)
        added.objectName = line.objectClass.substr(colon + 1);
    return added;
}

} // namespace

void add(const PwHost* host, const std::vector<xm::ManifestSet>& lines, PwPage* page)
{
    for (const xm::ManifestSet& line : lines) {
        Group& group = switchNamed(g_groups, host, page, line.label);
        group.watch |= line.watch;
        lineOf(group, line);
    }
}

void addDegrees(const std::vector<xm::ManifestSet>& lines, float* degrees)
{
    if (lines.empty())
        return;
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
    for (const xm::ManifestChoice& choice : lines) {
        ChoiceRow& row = rowNamed(g_rows, choice.set.label, [&](ChoiceRow& made) {
            // A choice of factors: its steps, with the switches as a scale's (the manifest's reader
            // checked that its label's lines give the same).
            made.steps = choice.factors;
            if (made.multiplies())
                rows::asSwitch(made.label);
        });
        if (choice.factors.empty() && !std::ranges::contains(row.options, choice.option))
            row.options.push_back(choice.option);
    }
    for (const xm::ManifestRefresh& line : refreshes)
        if (auto row = std::ranges::find(g_rows, line.label, &ChoiceRow::label); row != g_rows.end())
            row->refreshes.push_back(line);
        else
            host->log(host, std::format("refresh {}: no choice row of that label", line.label).c_str());
    for (ChoiceRow& row : g_rows) {
        // Each option but the game's own: a group of set lines, on while the row shows it. Factors: the two groups that
        // take turns (takeTurns).
        const int groups = row.multiplies() ? kTurns : static_cast<int>(row.options.size()) - 1;
        for (int option = 1; option <= groups; ++option) {
            Group& group = g_groups.emplace_back();
            group.label = row.multiplies() ? row.label : row.label + ": " + row.options[option];
            group.choice = &row.seen;
            group.option = option;
            for (const xm::ManifestChoice& choice : lines) {
                // A multiplier's lines go in both its groups.
                if (choice.set.label != row.label || (!row.multiplies() && choice.option != row.options[option]))
                    continue;
                Line& added = lineOf(group, choice.set);
                if (row.multiplies())
                    added.times = xm::modules::kOwnFactor; // the one chosen, given by takeTurns
                if (choice.set.inExe())
                    added.exe = xm::exeField(choice.set.field); // checked by the manifest's reader
                if (const auto raw = xm::rawField(choice.set.field)) { // checked by the manifest's reader
                    if (raw->table >= 0)
                        added.entry = raw;
                    else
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
        if (row.multiplies())
            row.factor.add(host, page, row.label, row.steps);
        else
            xm::modules::addChoice(host, page, row.label, &row.index, row.options);
        const char* const line = row.multiplies() ? xm::modules::kFactorChoiceLine : "The game's own value first; another one is set while chosen.";
        host->describe(page, xm::modules::describedOr(row.label, line));
    }
}

void start(xm::unreal::Holder& holder)
{
    if (g_groups.empty())
        return;
    static HeldReader reader(holder);
    // At once when a switch goes on, then every kEveryMs or kWatchEveryMs (objects loaded since get the value too), and
    // once after it goes off.
    std::thread([&holder] { // the holder lives until the game exits
        for (;; Sleep(100)) {
            const xm::unreal::Reader* ue = reader.get();
            if (!ue)
                continue;
            for (ChoiceRow& row : g_rows)
                if (row.multiplies())
                    takeTurns(row);
                else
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
                if (!on)
                    group.blocked = false; // chosen again: looked at again
                if ((!on && !group.applied) ||
                    (on && group.applied && !changed && now - group.lastRun < (group.watch ? kWatchEveryMs : kEveryMs)))
                    continue;
                group.degreesWritten = degreesOf(group);
                work(group, *ue);
                group.lastRun = GetTickCount64();
            }
            // The option now set: what the game drew once from the value drawn again.
            for (ChoiceRow& row : g_rows)
                if (row.seen != row.refreshed) {
                    row.refreshed = row.seen;
                    refresh(row, *ue, holder);
                }
        }
    }).detach();
}

} // namespace sets
