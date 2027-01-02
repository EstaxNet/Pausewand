// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "objects.hpp"
#include "one_request.hpp"

#include "unreal/manifest.hpp"
#include "core/utf16_text.hpp"

#include "unreal/calls.hpp"
#include "unreal/inventory.hpp"
#include "unreal/map_entry.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <thread>
#include <memory>
#include <tuple>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>

namespace objects {
namespace {

// The host's read, as the engine's reader takes it.
xm::unreal::Read readerOf(const PwHost& host)
{
    return [&host](std::uintptr_t address, void* out, std::size_t size) { return host.read(address, out, size); };
}

} // namespace

std::int32_t indexOf(const PwHost& host, std::uintptr_t object)
{
    return xm::unreal::indexOf(host.read, object);
}

bool alive(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::int32_t index)
{
    // A destroyed object stays in the table until the collector runs, marked as garbage: UE5's RF_MirroredGarbage, an
    // object flag no earlier engine uses (seen set on a picked-up item in a UE5 game). shortcut: the table entry's
    // internal flags (UE4's pending kill, unreachable) are not read, their bits' meanings vary between engine versions;
    // there a destroyed object counts as alive until the collector runs.
    constexpr std::uint32_t kMirroredGarbage = 0x40000000;
    std::uint32_t flags = 0;
    return ue.itemOf(object) && indexOf(host, object) == index && host.read(object + 8, &flags, 4) && !(flags & kMirroredGarbage);
}

bool settled(const PwHost& host, std::uintptr_t pawn)
{
    constexpr unsigned long long kSettleMs = 10000;
    static std::uintptr_t last = 0;
    static std::int32_t lastIndex = -1; // a save loaded may make the new character at the old one's address
    static unsigned long long since = 0;
    if (const std::int32_t index = indexOf(host, pawn); pawn != last || index != lastIndex) {
        last = pawn;
        lastIndex = index;
        since = GetTickCount64();
    }
    return GetTickCount64() - since > kSettleMs;
}

std::uintptr_t classNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name)
{
    struct Found {
        std::uintptr_t structure = 0;
        std::int32_t index = -1;
    };
    thread_local std::unordered_map<std::string, Found> known;
    Found& found = known[name];
    if (found.structure && alive(ue, host, found.structure, found.index))
        return found.structure;
    found.structure = ue.findClass(name);
    found.index = found.structure ? indexOf(host, found.structure) : -1;
    return found.structure;
}

bool spells(std::string_view word, std::string_view name)
{
    return std::ranges::equal(name, word, [](char a, char b) { return a == b || (b == '_' && a == ' '); });
}

std::optional<xm::unreal::Field> fieldOf(const xm::unreal::Reader& ue, std::uintptr_t structure, std::string_view name)
{
    // shortcut: a structure freed and another made at its address would get its fields; classes stay while a game runs.
    thread_local std::unordered_map<std::uintptr_t, std::unordered_map<std::string, std::optional<xm::unreal::Field>>> known;
    auto& ofStructure = known[structure];
    if (const auto found = ofStructure.find(std::string(name)); found != ofStructure.end())
        return found->second;
    auto result = ue.fieldWhere(structure, [&](const auto& field) { return field.name == name; });
    if (!result && name.contains('_')) // the exact name first
        result = ue.fieldWhere(structure, [&](const auto& field) { return spells(name, field.name); });
    return ofStructure[std::string(name)] = result;
}

std::uintptr_t engineFieldAddress(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name)
{
    thread_local std::map<std::pair<std::uintptr_t, std::string>, std::int32_t> known; // by class, -1 without one; as in fieldOf
    const std::uintptr_t structure = object ? ue.classOf(object) : 0;
    const auto [kept, fresh] = known.try_emplace({structure, name}, -1);
    if (fresh)
        ue.firstOfChain(structure, [&](std::uintptr_t declaring) {
            for (const xm::unreal::Field& field : ue.fields(declaring))
                if (field.name == name)
                    kept->second = field.offset;
            return false; // to the last
        });
    return kept->second < 0 ? 0 : object + static_cast<std::uintptr_t>(kept->second);
}

std::uintptr_t engineObject(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const std::string& name)
{
    std::uintptr_t held = 0;
    const std::uintptr_t at = engineFieldAddress(ue, object, name);
    return at && host.read(at, &held, sizeof held) ? held : 0;
}

std::uintptr_t addressThrough(const PwHost& host, std::uintptr_t object, const std::vector<std::int32_t>& offsets)
{
    std::uintptr_t at = object;
    for (std::size_t i = 0; i + 1 < offsets.size(); ++i)
        if (!host.read(at + static_cast<std::uintptr_t>(offsets[i]), &at, sizeof at) || !at)
            return 0;
    return at + static_cast<std::uintptr_t>(offsets.back());
}

std::uintptr_t loadedAt(std::uint32_t address)
{
    return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) + address;
}

std::string numberedName(const PwHost& host, std::int32_t number, const xm::NumberedText& text)
{
    constexpr std::int32_t kLongest = 128; // characters: an id
    if (number <= 0)
        return {};
    const std::uintptr_t header = loadedAt(static_cast<std::uint32_t>(text.table));
    std::uintptr_t entries = 0, characters = 0;
    std::int32_t count = 0, length = 0;
    if (!host.read(header, &entries, sizeof entries) || !host.read(header + sizeof entries, &count, sizeof count) || number >= count)
        return {};
    const std::uintptr_t entry = entries + static_cast<std::uintptr_t>(number) * static_cast<std::uintptr_t>(text.stride);
    if (!host.read(entry, &characters, sizeof characters) || !host.read(entry + sizeof characters, &length, sizeof length) ||
        length <= 0 || length > kLongest)
        return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    if (!host.read(characters, wide.data(), wide.size() * sizeof(wchar_t)))
        return {};
    std::string id;
    for (const wchar_t c : wide)
        id += c < 0x80 ? static_cast<char>(c) : '?'; // an id is plain ASCII: any other names nothing
    return id;
}

std::vector<std::uintptr_t> tableEntries(const PwHost& host, std::uintptr_t header, std::int32_t stride)
{
    constexpr std::int32_t kMostEntries = 4096; // more: not a table's count
    std::uintptr_t entries = 0;
    std::int32_t count = 0;
    if (!host.read(header, &entries, sizeof entries) || !host.read(header + sizeof entries, &count, sizeof count) || count <= 0 ||
        count > kMostEntries)
        return {};
    std::vector<std::uintptr_t> found;
    for (std::int32_t i = 0; i < count; ++i)
        found.push_back(entries + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(stride));
    return found;
}

std::vector<std::uintptr_t> namedEntries(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const xm::RawField& field)
{
    std::vector<std::uintptr_t> found;
    for (const std::uintptr_t at : tableEntries(host, object + static_cast<std::uintptr_t>(field.table), field.stride)) {
        std::uint32_t index[2] = {}; // an FName: its index, its number; its case is the first spelling the engine met
        if (!host.read(at, index, sizeof index))
            continue;
        const std::string name = ue.name(index[0], index[1]);
        if (std::ranges::any_of(field.entries, [&](const std::string& wanted) { return _stricmp(name.c_str(), wanted.c_str()) == 0; }))
            found.push_back(at + static_cast<std::uintptr_t>(field.offset));
    }
    return found;
}

std::uintptr_t fieldAddress(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    const auto at = fieldAt(ue, host, object, path);
    return at ? at->address : 0;
}

namespace {

// A path's last step that the engine does not describe, a float by its offset: "+0x1A4" on the object, or behind a native
// pointer of the object's, "+0x230>+0x5C" (a model the engine does not describe).
std::optional<FieldAt> nativeFloat(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t structure,
                                   std::string_view name)
{
    const auto out = xm::unreal::parseLocation(name);
    if (!out)
        return std::nullopt;
    std::uintptr_t address = object + static_cast<std::uintptr_t>(out->offset);
    if (out->inner >= 0) {
        const auto pointed = xm::unreal::pointerAt(readerOf(host), object, ue.structSize(structure), out->offset);
        if (!pointed || !*pointed)
            return std::nullopt;
        address = *pointed + static_cast<std::uintptr_t>(out->inner);
    }
    xm::unreal::Field number;
    number.offset = out->inner >= 0 ? out->inner : out->offset, number.size = 4, number.type = "FloatProperty";
    return FieldAt{address, number};
}

} // namespace

std::optional<FieldAt> fieldAt(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    if (const std::size_t bar = path.find('|'); bar != std::string_view::npos) { // several paths: the first the object has
        const auto first = fieldAt(ue, host, object, path.substr(0, bar));
        return first ? first : fieldAt(ue, host, object, path.substr(bar + 1));
    }
    std::uintptr_t structure = object ? ue.classOf(object) : 0; // where the next name is looked for
    for (std::size_t start = 0; object && structure;) {
        const std::size_t end = std::min(path.find_first_of("/.", start), path.size());
        std::string_view name = path.substr(start, end - start);
        // The last step may be a float kept out of reflection, by its offset: "+0x1A4", or behind a native pointer of the
        // object's: "+0x230>+0x5C" (a model the engine does not describe).
        if (name.starts_with("+0x"))
            return end == path.size() ? nativeFloat(ue, host, object, structure, name) : std::nullopt;
        // The last step may name an entry of a map whose keys are a byte or an int, "Stats[1]", and any an array's object
        // by its place, "Presets[2]".
        int key = -1;
        if (name.find('[') != std::string_view::npos) {
            const auto keyed = xm::unreal::keyedName(name);
            if (!keyed)
                return std::nullopt;
            std::tie(name, key) = *keyed;
        }
        const auto field = fieldOf(ue, structure, name);
        if (!field)
            return std::nullopt;
        const std::uintptr_t at = object + static_cast<std::uintptr_t>(field->offset);
        if (key >= 0) {
            std::uintptr_t elements = 0;
            const xm::unreal::Read read = readerOf(host);
            if (field->type == "ArrayProperty" && field->elementType == "ObjectProperty") {
                const std::uintptr_t place = xm::unreal::objectEntry(read, at, key);
                if (place && end != path.size()) { // on into that object
                    object = 0;
                    host.read(place, &object, 8);
                    structure = path[end] == '/' && object ? ue.classOf(object) : 0;
                    start = end + 1;
                    continue;
                }
                xm::unreal::Field value = *field;
                value.type = field->elementType;
                value.size = field->elementSize;
                return place ? std::optional(FieldAt{place, value}) : std::nullopt;
            }
            const std::uintptr_t entry = field->type == "MapProperty" && end == path.size() ? xm::unreal::mapEntry(read, at, key, elements) : 0;
            if (!entry)
                return std::nullopt;
            // shortcut: its value read as a float, as the stats maps hold; a map of ints or structures would need its
            // value property's type.
            xm::unreal::Field value = *field;
            value.type = "FloatProperty";
            value.size = 4;
            return FieldAt{entry, value};
        }
        if (end == path.size())
            return FieldAt{at, *field};
        if (path[end] == '.') { // into the structure the field holds, in place
            object = at;
            structure = field->structure;
        } else {
            object = 0;
            host.read(at, &object, 8);
            structure = object ? ue.classOf(object) : 0;
        }
        start = end + 1;
    }
    return std::nullopt;
}

namespace {
constexpr std::int32_t kMostElements = 4096; // of one container: more is a misread count

// A TArray in the game's memory: where its elements are, how many, how many it has room for.
struct ArrayHeader {
    std::uintptr_t data;
    std::int32_t count, max;
};
} // namespace

std::optional<float> numberOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    const auto at = fieldAt(ue, host, object, path);
    return at ? numberIn(host, at->address, at->field) : std::nullopt;
}

std::optional<float> numberIn(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field)
{
    const auto read = [&]<typename Number>(Number number, std::uintptr_t at) {
        return host.read(at, &number, sizeof number) ? std::optional(static_cast<float>(number)) : std::nullopt;
    };
    if (field.type == "StructProperty")
        return read(float{}, address + xm::unreal::kAttributeCurrentValue);
    if (field.type == "FloatProperty")
        return read(float{}, address);
    return field.type == "DoubleProperty" ? read(double{}, address) : read(std::int32_t{}, address);
}

std::optional<bool> boolAt(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field)
{
    constexpr std::uint8_t kWholeByte = 0xFF;
    std::uint8_t byte = 0;
    if (!host.read(address + static_cast<std::uintptr_t>(field.boolByte), &byte, 1))
        return std::nullopt;
    return (byte & (field.boolMask ? field.boolMask : kWholeByte)) != 0;
}

bool putBool(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field, bool value)
{
    const std::uintptr_t at = address + static_cast<std::uintptr_t>(field.boolByte);
    std::uint8_t byte = 0;
    if (!field.boolMask || !host.read(at, &byte, 1))
        return false;
    byte = static_cast<std::uint8_t>(value ? byte | field.boolMask : byte & ~field.boolMask);
    return host.write(at, &byte, 1);
}

std::vector<std::string> pathSteps(std::string_view path)
{
    std::vector<std::string> steps;
    for (std::size_t from = 0; from <= path.size();) {
        const std::size_t dot = std::min(path.find('.', from), path.size());
        steps.emplace_back(path.substr(from, dot - from));
        from = dot + 1;
    }
    return steps;
}

Step stepOf(std::string_view text)
{
    using xm::ManifestSet;
    Step step{.eachValue = text.ends_with(ManifestSet::kEachValue), .eachElement = text.ends_with(ManifestSet::kEachElement)};
    const std::size_t marker = step.eachValue ? ManifestSet::kEachValue.size() : step.eachElement ? ManifestSet::kEachElement.size() : 0;
    step.name = text.substr(0, text.size() - marker);
    return step;
}

std::vector<std::uintptr_t> arrayElements(const PwHost& host, std::uintptr_t at, std::int32_t elementSize)
{
    ArrayHeader array{};
    std::vector<std::uintptr_t> out;
    if (elementSize <= 0 || !host.read(at, &array, sizeof(array)) || !array.data)
        return out;
    for (std::int32_t i = 0; i < std::clamp(array.count, 0, kMostElements); ++i)
        out.push_back(array.data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(elementSize));
    return out;
}

// Its sparse array: the elements' TArray (16 bytes), the TBitArray of the slots taken (4 words inline, a pointer to
// more, its bit count and capacity: 32 bytes), then its first free slot and its number of free slots (+0x34).
std::vector<std::uintptr_t> mapElements(const PwHost& host, std::uintptr_t at, std::int32_t stride)
{
    struct {
        ArrayHeader elements;
        std::uint32_t inlineBits[4];
        std::uintptr_t moreBits;
        std::int32_t bitCount, bitMax, firstFree, freeCount;
    } map{};
    std::vector<std::uintptr_t> out;
    if (stride <= 0 || !host.read(at, &map, sizeof(map)) || !map.elements.data)
        return out;
    const std::int32_t count = std::clamp(map.elements.count, 0, kMostElements);
    std::vector<std::uint32_t> taken;
    if (map.freeCount > 0) { // holes: which slots are taken, from the bits
        taken.resize(static_cast<std::size_t>(count + 31) / 32);
        if (map.moreBits)
            host.read(map.moreBits, taken.data(), taken.size() * 4);
        else
            std::memcpy(taken.data(), map.inlineBits, std::min(taken.size(), std::size(map.inlineBits)) * 4);
    }
    for (std::int32_t i = 0; i < count; ++i)
        if (taken.empty() || (taken[static_cast<std::size_t>(i) / 32] >> (i % 32) & 1))
            out.push_back(map.elements.data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(stride));
    return out;
}

std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    const std::uintptr_t at = path.empty() ? 0 : fieldAddress(ue, host, object, path);
    std::uintptr_t next = 0;
    return path.empty() ? object : at && host.read(at, &next, 8) ? next : 0;
}

std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::span<const std::string> path)
{
    for (const std::string& name : path) {
        const auto field = object ? fieldOf(ue, ue.classOf(object), name) : std::nullopt;
        std::uintptr_t next = 0;
        if (!field || !host.read(object + static_cast<std::uintptr_t>(field->offset), &next, 8))
            return 0;
        object = next;
    }
    return object;
}

std::uintptr_t defaultOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t structure)
{
    struct Found {
        std::uintptr_t object = 0;
        std::int32_t index = -1;
    };
    thread_local std::unordered_map<std::uintptr_t, Found> known;
    Found& found = known[structure];
    if (found.object && alive(ue, host, found.object, found.index) && ue.classOf(found.object) == structure)
        return found.object;
    found = {};
    if (const std::uintptr_t object = ue.firstObject([&](std::uintptr_t each) { return ue.classOf(each) == structure && isDefault(ue, each); }))
        found = {object, indexOf(host, object)};
    return found.object;
}

std::uintptr_t defaultNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name)
{
    const std::uintptr_t structure = classNamed(ue, host, name);
    return structure ? defaultOf(ue, host, structure) : 0;
}

namespace {

// A function library of the engine: its default object and a function of it; 0 if absent.
std::pair<std::uintptr_t, std::uintptr_t> library(const xm::unreal::Reader& ue, const PwHost& host, std::string_view function,
                                                  const std::string& name = "KismetSystemLibrary")
{
    const std::uintptr_t object = defaultNamed(ue, host, name);
    return {object, object ? ue.findFunction(ue.classOf(object), function) : 0};
}

constexpr const char* kTextLibrary = "KismetTextLibrary";

} // namespace

std::vector<std::uint8_t> returned(const xm::unreal::Reader& ue, std::uintptr_t function, const std::vector<std::uint8_t>& params)
{
    const auto p = ue.returnField(function);
    if (!p || p->offset < 0 || static_cast<std::size_t>(p->offset + p->size) > params.size())
        return {};
    return {params.begin() + p->offset, params.begin() + p->offset + p->size};
}

namespace {

// A library function called with one argument, its bytes copied from `argument`: what it returns, or empty if the call
// failed.
std::vector<std::uint8_t> callWith(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function,
                                   const void* argument)
{
    std::vector<std::uint8_t> params;
    if (!callFilled(ue, host, object, function, {std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(argument))}, params).empty())
        return {};
    return returned(ue, function, params);
}

} // namespace

std::vector<std::uint8_t> softReference(const xm::unreal::Reader& ue, const PwHost& host, const std::string& path, bool isClass)
{
    auto made = softReferences(ue, host, {path}, isClass);
    return made.empty() ? std::vector<std::uint8_t>{} : std::move(made[0]);
}

std::vector<std::vector<std::uint8_t>> softReferences(const xm::unreal::Reader& ue, const PwHost& host, const std::vector<std::string>& paths,
                                                      bool isClass)
{
    const auto [object, make] = library(ue, host, isClass ? "MakeSoftClassPath" : "MakeSoftObjectPath");
    const auto [unused, load] = library(ue, host, isClass ? "LoadClassAsset_Blocking" : "LoadAsset_Blocking"); // only looked at
    if (paths.empty() || !make || !load)
        return {};
    std::vector<std::vector<std::string>> texts;
    for (const std::string& path : paths)
        texts.push_back({"text:" + path});
    std::vector<std::vector<std::uint8_t>> blocks;
    if (!callForEach(ue, host, object, make, texts, blocks).empty())
        return {};
    // The size of a soft reference: the load function's parameter.
    std::int32_t size = 0;
    for (const auto& p : ue.fields(load))
        if (p.flags & xm::unreal::kParm && !(p.flags & xm::unreal::kReturnParm))
            size = p.size;
    std::vector<std::vector<std::uint8_t>> references;
    for (const auto& block : blocks) {
        const std::vector<std::uint8_t> made = returned(ue, make, block);
        if (made.empty() || size < static_cast<std::int32_t>(made.size()))
            return {};
        std::vector<std::uint8_t>& soft = references.emplace_back(static_cast<std::size_t>(size), std::uint8_t{0});
        std::memcpy(soft.data() + soft.size() - made.size(), made.data(), made.size());
    }
    return references;
}

std::uintptr_t loadAsset(const xm::unreal::Reader& ue, const PwHost& host, const std::string& path, bool isClass)
{
    if (!calls::worldSettled(ue))
        return 0; // a travel maybe under way (calls::worldSettled)
    const std::vector<std::uint8_t> soft = softReference(ue, host, path, isClass);
    if (soft.empty())
        return 0;
    const xm::unreal::Read read = readerOf(host);
    const std::uintptr_t system = library(ue, host, "").first;
    // One that did not come is only looked at for a while: waited for at each try, it would stall the holder for good.
    constexpr unsigned long long kWaitAgainMs = 60000;
    thread_local std::unordered_map<std::string, unsigned long long> failedAt;
    const void* const data = soft.data();
    if (const auto failed = failedAt.find(path); failed != failedAt.end() && GetTickCount64() - failed->second < kWaitAgainMs)
        // A class there may still be loading what it needs: waited for below (calls::loadSoft).
        if (const std::uintptr_t there = calls::loadedSoft(ue, read, system, std::span<const void* const>(&data, 1), isClass)[0]; !there || !isClass)
            return there;
    const std::uintptr_t loaded = calls::loadSoft(ue, read, system, data, isClass);
    if (loaded)
        failedAt.erase(path);
    else
        failedAt[path] = GetTickCount64();
    return loaded;
}

void askSoft(const xm::unreal::Reader& ue, const PwHost& host, std::span<const void* const> softs)
{
    const xm::unreal::Read read = readerOf(host);
    if (!softs.empty() && calls::worldSettled(ue))
        calls::askSoft(ue, read, library(ue, host, "").first, softs, false);
}

std::vector<std::uintptr_t> loadedSoft(const xm::unreal::Reader& ue, const PwHost& host, std::span<const void* const> softs)
{
    const xm::unreal::Read read = readerOf(host);
    return calls::loadedSoft(ue, read, library(ue, host, "").first, softs, false);
}

std::vector<std::size_t> shownTiles(const PwHost& host, PwPage* page)
{
    std::vector<std::size_t> tiles(kShownTiles);
    tiles.resize(PW_HAS(&host, tilesShown) ? host.tilesShown(page, tiles.data(), tiles.size()) : 0);
    return tiles;
}

std::string textOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t address)
{
    const auto [texts, toString] = library(ue, host, "Conv_TextToString", kTextLibrary);
    const std::vector<std::uint8_t> returned = toString ? callWith(ue, host, texts, toString, reinterpret_cast<const void*>(address))
                                                        : std::vector<std::uint8_t>{};
    constexpr std::int32_t kLongest = 4095;
    return returned.size() >= 16 ? stringOf(host, returned.data(), kLongest) : std::string{};
}

// shortcut: the string returned is never freed (a name, once per session).
std::string textBy(const xm::unreal::Reader& ue, const PwHost& host, const std::string& function, const std::string& key)
{
    constexpr std::int32_t kLongest = 1024; // characters: a name
    const std::size_t dot = function.rfind('.');
    const std::uintptr_t library = dot == std::string::npos ? 0 : defaultNamed(ue, host, function.substr(0, dot));
    const std::uintptr_t called = library ? calls::findFunction(ue, ue.classOf(library), function.substr(dot + 1)) : 0;
    std::vector<std::uint8_t> params;
    if (!called || !callFilled(ue, host, library, called, {"text:" + key}, params).empty())
        return {};
    const auto p = ue.returnField(called, "StrProperty");
    std::string text = p ? stringOf(host, params.data() + p->offset, kLongest) : std::string{};
    return xm::unreal::untranslated(text, key) ? std::string{} : text;
}

std::string keyedTextOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t address, std::int32_t space, std::int32_t key)
{
    constexpr std::int32_t kLongestKey = 255;
    std::uint8_t spaceBytes[kFStringBytes]{}, keyBytes[kFStringBytes]{};
    if (space < 0 || key < 0 || !host.read(address + static_cast<std::uintptr_t>(space), spaceBytes, 16) ||
        !host.read(address + static_cast<std::uintptr_t>(key), keyBytes, 16))
        return {};
    return keyedText(ue, host, stringOf(host, spaceBytes, kLongestKey), stringOf(host, keyBytes, kLongestKey)).value_or(std::string{});
}

std::optional<std::string> keyedText(const xm::unreal::Reader& ue, const PwHost& host, const std::string& space, const std::string& key)
{
    const auto [texts, find] = library(ue, host, "FindTextInLocalizationTable", kTextLibrary);
    std::int32_t out = -1;
    for (const auto& p : find ? ue.fields(find) : std::vector<xm::unreal::Field>{})
        if (p.name == "OutText")
            out = p.offset;
    const xm::unreal::Read read = readerOf(host);
    bool unasked = false;
    const auto params = calls::findKeyedText(ue, read, texts, find, out, space, key, &unasked);
    if (unasked)
        return std::nullopt;
    return params ? textOf(ue, host, reinterpret_cast<std::uintptr_t>(params->data() + out)) : std::string{}; // in this process
}

std::string stringOf(const PwHost& host, const void* fstring, std::int32_t most)
{
    struct {
        std::uintptr_t data;
        std::int32_t count, capacity;
    } text{};
    std::memcpy(&text, fstring, sizeof(text));
    if (!text.data || text.count <= 1 || text.count - 1 > most)
        return {};
    std::wstring wide(static_cast<std::size_t>(text.count - 1), L'\0'); // without its final zero
    if (!host.read(text.data, wide.data(), wide.size() * sizeof(wchar_t)))
        return {};
    return xm::narrowed(wide);
}

std::vector<TableRow> tableRows(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t table)
{
    std::vector<TableRow> rows;
    const std::int32_t rowStruct = ue.offsetOf(ue.classOf(table), "RowStruct");
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    if (rowStruct < 0 || !host.read(table + static_cast<std::uintptr_t>(rowStruct) + 8, &data, 8) ||
        !host.read(table + static_cast<std::uintptr_t>(rowStruct) + 16, &count, 4))
        return rows;
    for (std::int32_t r = 0; r < std::clamp(count, 0, 100000); ++r) {
        std::uint32_t name[2]{}; // FName: its index, then its number (n > 0 is the suffix "_n-1": "Wolf_1")
        std::uintptr_t row = 0;
        const std::uintptr_t at = data + 24 * static_cast<std::uintptr_t>(r);
        if (host.read(at, name, 8) && host.read(at + 8, &row, 8) && row)
            rows.push_back({ue.name(name[0], name[1]), at, row});
    }
    return rows;
}

std::uintptr_t nativeOf(const PwHost& host, std::uintptr_t texture, std::span<const std::int32_t> offsets)
{
    std::uintptr_t native = texture;
    for (const std::int32_t offset : offsets)
        if (!native || !host.read(native + static_cast<std::uintptr_t>(offset), &native, 8))
            native = 0;
    return native;
}

bool namesHold(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t at, const std::string& name)
{
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    if (!host.read(at, &data, 8) || !host.read(at + 8, &count, 4))
        return false;
    for (std::int32_t i = 0; data && i < std::min(count, 256); ++i) {
        std::uint32_t each[2]{}; // its index, then its number (n > 0 is the suffix "_n-1")
        if (host.read(data + 8 * static_cast<std::uintptr_t>(i), each, 8) &&
            ue.name(each[0], each[1]) == name)
            return true;
    }
    return false;
}

namespace {

// Where a component's field of three numbers is kept.
std::optional<KeptThree> keptThree(const xm::unreal::Reader& ue, std::uintptr_t component, std::string_view name)
{
    const auto field = fieldOf(ue, ue.classOf(component), name);
    return field ? std::optional(KeptThree{component + static_cast<std::uintptr_t>(field->offset), field->size == sizeof(std::array<double, 3>)})
                 : std::nullopt;
}

// A component's three numbers (a place, a rotation, a scale): floats on Unreal 4, doubles on Unreal 5.
std::optional<std::array<double, 3>> threeOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t component, std::string_view name)
{
    const auto kept = keptThree(ue, component, name);
    return kept ? threeAt(host, *kept) : std::nullopt;
}

// Whether an attached component's place is kept in world coordinates all the same (bAbsoluteLocation). Not when its bit
// was not read: its byte holds other flags.
bool placedInWorld(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t component)
{
    const auto field = fieldOf(ue, ue.classOf(component), "bAbsoluteLocation");
    std::uint8_t flags = 0;
    return field && host.read(component + static_cast<std::uintptr_t>(field->offset + field->boolByte), &flags, 1) && (flags & field->boolMask);
}

} // namespace

std::optional<xm::unreal::Attachment> attachmentOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t component)
{
    const auto location = threeOf(ue, host, component, "RelativeLocation"), rotation = threeOf(ue, host, component, "RelativeRotation"),
               scale = threeOf(ue, host, component, "RelativeScale3D");
    return location && rotation && scale ? std::optional(xm::unreal::Attachment{*location, *rotation, *scale}) : std::nullopt;
}

std::optional<std::array<double, 3>> threeAt(const PwHost& host, const KeptThree& kept)
{
    std::array<double, 3> numbers{};
    if (kept.doubles)
        return host.read(kept.address, numbers.data(), sizeof(numbers)) ? std::optional(numbers) : std::nullopt;
    float f[3] = {};
    if (!host.read(kept.address, f, sizeof(f)))
        return std::nullopt;
    return std::array<double, 3>{f[0], f[1], f[2]};
}

std::optional<KeptThree> placeKept(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor)
{
    const std::uintptr_t root = follow(ue, host, actor, std::string_view("RootComponent"));
    const bool attached = root && !placedInWorld(ue, host, root) && follow(ue, host, root, std::string_view("AttachParent"));
    return root && !attached ? keptThree(ue, root, "RelativeLocation") : std::nullopt;
}

std::uintptr_t controllerOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t pawn)
{
    const std::uintptr_t controller = pawn ? follow(ue, host, pawn, std::string_view("Controller")) : 0;
    return controller ? controller : ue.playerController();
}

// shortcut: a component attached to a bone (a socket) is placed at its parent's own place: read the component's
// ComponentToWorld if a game's marks need it.
std::optional<std::array<double, 3>> placeOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor)
{
    constexpr int kMostParents = 16; // more: a damaged chain
    std::uintptr_t component = follow(ue, host, actor, std::string_view("RootComponent"));
    auto at = component ? threeOf(ue, host, component, "RelativeLocation") : std::nullopt;
    for (int depth = 0; at && depth < kMostParents && !placedInWorld(ue, host, component); ++depth) {
        component = follow(ue, host, component, std::string_view("AttachParent"));
        if (!component)
            break;
        const auto attachment = attachmentOf(ue, host, component);
        if (!attachment)
            return std::nullopt;
        at = xm::unreal::outOf(*attachment, *at);
    }
    return at;
}

std::optional<Placed> placed(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object)
{
    for (const std::uintptr_t actor : {object, ue.outerOf(object)})
        if (const auto at = placeOf(ue, host, actor))
            return Placed{actor, *at};
    return std::nullopt;
}

void everySecond(xm::unreal::Holder& holder, std::function<void(const xm::unreal::Reader& ue, std::uintptr_t pawn)> pass)
{
    constexpr DWORD kPassEveryMs = 1000;
    std::thread([&holder, pass = std::move(pass)] {
        const auto request = std::make_shared<OneRequest>(); // shared with the pass, run on the holder's thread
        for (;; Sleep(kPassEveryMs)) {
            if (!request->ask())
                continue;
            holder.run([&pass, request](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                pass(ue, pawn);
                request->done();
            });
        }
    }).detach();
}

std::string callFilled(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function,
                       const std::vector<std::string>& args, std::vector<std::uint8_t>& params)
{
    if (std::string failed = calls::fillParams(ue, readerOf(host), function, args, params); !failed.empty())
        return failed;
    return calls::call(object, function, params.data());
}

std::string callBare(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function)
{
    std::vector<std::uint8_t> none; // all zero, in a block of its own size: the call may write past a fixed one
    return callFilled(ue, host, object, function, {}, none);
}

std::string callForEach(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function,
                        const std::vector<std::vector<std::string>>& argLists, std::vector<std::vector<std::uint8_t>>& blocks)
{
    return calls::callForEach(ue, readerOf(host), object, function, argLists, blocks);
}

std::uintptr_t rowStructOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t table)
{
    const std::uintptr_t at = table ? fieldAddress(ue, host, table, "RowStruct") : 0;
    std::uintptr_t structure = 0;
    if (at)
        host.read(at, &structure, sizeof structure);
    return structure;
}

} // namespace objects
