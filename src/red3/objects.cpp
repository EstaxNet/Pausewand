// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Layout found in a REDengine 3 game's memory (2026-12-06): an object holds its class at +0x18 and its scripts'
// block at +0x20, its handle's data at +8 (whose +8 holds the object again); a class all its properties, its bases' too,
// as a (pointer, count) array at +0xd8; a property its name index at +0x10 and at +0x20 its offset (low half) and flags
// (high half, 0x20: kept in the scripts' block). The name pool: an array of entries, each starting with a pointer to its
// text (0x18 further for a name made while the game runs, in the executable for the engine's first ones).
#include "red3/objects.hpp"

#include "core/read_number.hpp"
#include "red3/console.hpp"
#include "red3/image.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace xm::red3::objects {
namespace {

constexpr int kNativeWaitMs = 3000; // the engine ticks many times a second: paused longer, the call is dropped
constexpr std::uintptr_t kClassNameAt = 0x2C;      // a class's CName
constexpr std::uint32_t kMostStored = 1'000'000;   // a storage's elements: more is no count
constexpr std::string_view kTransform = "transform"; // an entity's: a pointer to its x, y, z
constexpr std::uintptr_t kLowestAddress = 0x10000; // below, Windows never maps anything
constexpr std::uintptr_t kClassAt = 0x18, kScriptBlockAt = 0x20, kHandleObjectAt = 8;
constexpr std::uintptr_t kPropertiesAt = 0xd8, kPropertyNameAt = 0x10, kPropertyPlaceAt = 0x20;
constexpr std::uint32_t kScriptProperty = 0x20;
constexpr std::uintptr_t kNamesChecked = 8;
constexpr std::uintptr_t kResourceFileAt = 0x58, kFileNameAt = 0x18; // a resource's file; its name's text
constexpr std::size_t kLongestFileName = 260;
constexpr std::size_t kLongestName = 256, kNamePiece = 16, kPage = 4096;
constexpr std::size_t kLongestCheckedName = 64;
constexpr std::uint32_t kMostProperties = 10000, kMostItems = 100000, kMostStats = 64;
// The abilities' definitions: the object the game's getter gives, its table (record count, then the records), a record's
// name and its attributes' array, an attribute's name and its two bounds (floats: the value is drawn between them).
constexpr std::string_view kDefinitionsGetter = "GetDefinitionsManager";
constexpr std::uintptr_t kDefinitionsTableAt = 0x58, kRecordCountAt = 0x64, kRecordsAt = 0x68, kRecordSize = 0x70;
constexpr std::uintptr_t kAttributesAt = 8, kAttributeSize = 0x18, kAttributeMinAt = 0xC, kAttributeMaxAt = 0x10;
constexpr std::uintptr_t kComponentsAt = 0xF0;        // an entity's components, an array of plain pointers
constexpr std::uint32_t kFewestNames = 1000, kMostNames = 50'000'000;

// `size` bytes at `at` into `out`, all of them; false for an address below kLowestAddress or one that cannot be read.
bool readBytes(std::uintptr_t at, void* out, std::size_t size)
{
    SIZE_T got = 0;
    return at >= kLowestAddress && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), out, size, &got) &&
           got == size;
}

template <class T>
bool readAt(std::uintptr_t at, T& out)
{
    return readBytes(at, &out, sizeof out);
}

std::uintptr_t pointerAt(std::uintptr_t at)
{
    std::uintptr_t value = 0;
    return readAt(at, value) ? value : 0;
}

// The engine's dynamic array: a pointer to its items, then their count. Nothing when unreadable or above `most`.
struct Array {
    std::uintptr_t items = 0;
    std::uint32_t count = 0;
};
constexpr std::uintptr_t kArrayCountAt = 8;

std::optional<Array> arrayAt(std::uintptr_t at, std::uint32_t most)
{
    Array array;
    if (!readAt(at, array.items) || !readAt(at + kArrayCountAt, array.count) || array.count > most ||
        (array.count && !array.items))
        return std::nullopt;
    return array;
}

// An array of pointers' item, and a virtual function of an object by its slot; 0 when unreadable.
std::uintptr_t pointerIn(const Array& array, std::size_t index)
{
    return pointerAt(array.items + sizeof(std::uintptr_t) * index);
}
std::uintptr_t virtualOf(std::uintptr_t object, std::size_t slot)
{
    return pointerAt(pointerAt(object) + sizeof(std::uintptr_t) * slot);
}

// What `find` gives for that name, looked for once (reading the executable each time would take a while): kept in `found`.
template <class Value, class Find>
Value foundOnce(std::map<std::string, Value, std::less<>>& found, std::string_view name, Find find)
{
    auto known = found.find(name);
    if (known == found.end())
        known = found.emplace(std::string(name), find()).first;
    return known->second;
}

// The caches below (names, slots, members) and the install: the module's worker, its free camera and its overlay call in
// from their own threads. Taken at each entry point, never while waiting for a tick.
std::mutex g_lock;

// Set once by install, under g_lock; read without it by the free camera's writer.
std::atomic<std::uintptr_t> g_rootAt{0};  // the global holding the game's object
std::atomic<std::uintptr_t> g_namesAt{0}; // the name pool's (entries, count): read each time, the pool grows
std::map<std::string, std::uint32_t, std::less<>> g_indices; // names already met

// Whether install found where the game keeps its object and its names.
bool installed()
{
    return g_rootAt && g_namesAt;
}


// The text there, "" if it cannot be read or is longer than `longest`: read in pieces that never cross a page's end,
// so that a short text just before memory that is not there still reads.
std::string textAt(std::uintptr_t text, std::size_t longest)
{
    std::string found;
    for (std::uintptr_t at = text; at && found.size() <= longest;) {
        const std::size_t size = std::min<std::size_t>(kNamePiece, kPage - at % kPage);
        char piece[kNamePiece];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), piece, size, &got) || got != size)
            return {};
        const std::size_t end = std::string_view(piece, size).find('\0');
        found.append(piece, end == std::string_view::npos ? size : end);
        if (end != std::string_view::npos)
            return found.size() <= longest ? found : std::string();
        at += size;
    }
    return {};
}

// A name's text, "" if it cannot be read; kept once read (an index names the same text while the game runs).
const std::string& textOf(std::uint32_t index)
{
    static std::map<std::uint32_t, std::string> texts;
    static const std::string unread;
    if (const auto known = texts.find(index); known != texts.end())
        return known->second;
    const std::optional<Array> entries = arrayAt(g_namesAt, kMostNames);
    if (!entries || index >= entries->count)
        return unread;
    std::string text = textAt(pointerAt(pointerIn(*entries, index)), kLongestName);
    return text.empty() ? unread : texts.emplace(index, std::move(text)).first->second;
}

bool named(std::uint32_t index, std::string_view name)
{
    if (const auto known = g_indices.find(name); known != g_indices.end())
        return known->second == index;
    if (textOf(index) != name)
        return false;
    g_indices.emplace(std::string(name), index);
    return true;
}

// The index of a name, looked for once in the whole pool (a fraction of a second); nothing while the pool has none.
std::optional<std::uint32_t> indexOf(std::string_view name)
{
    if (const auto known = g_indices.find(name); known != g_indices.end())
        return known->second;
    const std::optional<Array> entries = arrayAt(g_namesAt, kMostNames);
    for (std::uint32_t i = 0; entries && i < entries->count; ++i)
        if (textAt(pointerAt(pointerIn(*entries, i)), name.size()) == name)
            return g_indices.emplace(std::string(name), i).first->second;
    return std::nullopt;
}

// Whether a name's text is there: letters, digits and underscores, then its zero (names of the engine's start are in
// the executable, the others just after their entry: only the text is checked).
bool isName(std::uintptr_t text)
{
    const std::string name = textAt(text, kLongestCheckedName);
    return !name.empty() && std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

// Whether these are the name pool's entries: each first word points to its text, a name (the first few checked).
bool isNamePool(std::uintptr_t entries)
{
    for (std::uintptr_t k = 1; k <= kNamesChecked; ++k)
        if (!isName(pointerAt(pointerAt(entries + sizeof(std::uintptr_t) * k))))
            return false;
    return true;
}

// The property of that name of an object's class, 0 if it has none.
std::uintptr_t propertyNamed(std::uintptr_t object, std::string_view name)
{
    const std::uintptr_t cls = pointerAt(object + kClassAt);
    const std::optional<Array> properties = cls ? arrayAt(cls + kPropertiesAt, kMostProperties) : std::nullopt;
    for (std::uint32_t i = 0; properties && i < properties->count; ++i) {
        const std::uintptr_t property = pointerIn(*properties, i);
        std::uint32_t index = 0;
        if (readAt(property + kPropertyNameAt, index) && named(index, name))
            return property;
    }
    return 0;
}

// Where an object keeps that property of its class, 0 without one. No name read: no lock needed.
std::uintptr_t keptAt(std::uintptr_t object, std::uintptr_t property)
{
    std::uint64_t place = 0;
    if (!property || !readAt(property + kPropertyPlaceAt, place))
        return 0;
    const std::uintptr_t base = (place >> 32) & kScriptProperty ? pointerAt(object + kScriptBlockAt) : object;
    return base ? base + static_cast<std::uint32_t>(place) : 0;
}

// Where an object keeps the property of that name, 0 if its class has none.
std::uintptr_t propertyAt(std::uintptr_t object, std::string_view name)
{
    return keptAt(object, propertyNamed(object, name));
}

// The x, y, z a transform points to (an entity's place), numbers each; false if not.
bool xyzAt(std::uintptr_t transform, float (&xyz)[3])
{
    return transform && readAt(transform, xyz) && std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2]);
}

// The object a property's value names: through its handle's data when it is one, else the pointer itself.
std::uintptr_t objectOf(std::uintptr_t value)
{
    const std::uintptr_t target = pointerAt(value + kHandleObjectAt);
    return target && pointerAt(target + kHandleObjectAt) == value ? target : value;
}

std::vector<std::string_view> split(std::string_view text, std::string_view separator)
{
    std::vector<std::string_view> parts;
    for (std::size_t at; (at = text.find(separator)) != std::string_view::npos; text.remove_prefix(at + separator.size()))
        parts.push_back(text.substr(0, at));
    parts.push_back(text);
    return parts;
}

// The object reached by the path's first `walked` names from the game's object; 0 when a step is missing.
std::uintptr_t walk(const std::vector<std::string_view>& names, std::size_t walked)
{
    std::uintptr_t object = pointerAt(g_rootAt);
    for (std::size_t i = 0; i < walked && object; ++i)
        object = objectOf(pointerAt(propertyAt(object, names[i])));
    return object;
}

// A hexadecimal number's value; none for anything else.
std::optional<std::uint32_t> hexOf(std::string_view text)
{
    std::uint32_t value = 0;
    return readNumber(text, value, 16) ? std::optional(value) : std::nullopt;
}

// Whether the CName kept at `at` is `name`.
bool nameIs(std::uintptr_t at, std::string_view name)
{
    std::uint32_t index = 0;
    return readAt(at, index) && named(index, name);
}

// Where that offset lies in an entity's first component of that very class; 0 without one.
std::uintptr_t componentAt(std::uintptr_t entity, std::string_view className, std::uint32_t offset)
{
    const std::optional<Array> components = arrayAt(entity + kComponentsAt, kMostItems);
    for (std::uint32_t i = 0; components && i < components->count; ++i) {
        const std::uintptr_t component = pointerIn(*components, i);
        if (nameIs(pointerAt(component + kClassAt) + kClassNameAt, className))
            return component + offset;
    }
    return 0;
}

// Where an object's property lies; with "component(<class>):<hex>", that offset in its component (componentAt); with
// "name:<hex>", that offset in the (non-empty) array it holds (its items' size is not known here: the offset is the
// manifest's, made for it); with "name@<size>[<at>=<n>]:<hex>", that offset in the array's item (of that size) whose int
// at <at> is n, the first one (a stat by its type, wherever it lies). 0 when missing.
std::uintptr_t valueAt(std::uintptr_t object, std::string_view name)
{
    const std::size_t colon = name.find(':');
    if (colon == std::string_view::npos)
        return propertyAt(object, name);
    const auto offset = hexOf(name.substr(colon + 1));
    name = name.substr(0, colon);
    if (name.starts_with(kComponent) && name.ends_with(')'))
        return offset ? componentAt(object, name.substr(kComponent.size(), name.size() - kComponent.size() - 1), *offset) : 0;
    std::optional<std::uint32_t> size, field, wanted; // the item's size and the field naming it, when picked by a field
    if (const std::size_t atSign = name.find('@'); atSign != std::string_view::npos) {
        const std::string_view pick = name.substr(atSign + 1); // <size>[<at>=<n>]
        const std::size_t open = pick.find('['), equal = pick.find('='), close = pick.find(']');
        if (open == std::string_view::npos || equal == std::string_view::npos || close != pick.size() - 1 || !(open < equal && equal < close))
            return 0;
        size = hexOf(pick.substr(0, open));
        field = hexOf(pick.substr(open + 1, equal - open - 1));
        std::uint32_t n = 0;
        const std::string_view digits = pick.substr(equal + 1, close - equal - 1);
        if (std::from_chars(digits.data(), digits.data() + digits.size(), n).ec == std::errc{})
            wanted = n;
        if (!size || !*size || !field || !wanted)
            return 0;
        name = name.substr(0, atSign);
    }
    const std::uintptr_t at = offset ? propertyAt(object, name) : 0;
    const std::optional<Array> array = at ? arrayAt(at, kMostItems) : std::nullopt;
    if (!array || array->count == 0)
        return 0;
    if (!size)
        return array->items + *offset;
    for (std::uint32_t i = 0; i < array->count; ++i) {
        const std::uintptr_t item = array->items + std::uintptr_t{i} * *size;
        std::uint32_t value = 0;
        if (readAt(item + *field, value) && value == *wanted)
            return item + *offset;
    }
    return 0;
}

std::uintptr_t memberAt(std::string_view getter); // below

// An ability's record in the game's definitions; 0 when not found.
std::uintptr_t abilityRecord(std::string_view ability)
{
    const std::uintptr_t table = pointerAt(pointerAt(memberAt(kDefinitionsGetter)) + kDefinitionsTableAt);
    const std::uintptr_t records = pointerAt(table + kRecordsAt);
    std::uint32_t count = 0;
    if (!records || !readAt(table + kRecordCountAt, count) || count > kMostItems)
        return 0;
    static std::map<std::string, std::uint32_t, std::less<>> places; // each ability's record, checked before it is used
    if (const auto known = places.find(ability);
        known != places.end() && known->second < count && nameIs(records + known->second * kRecordSize, ability))
        return records + known->second * kRecordSize;
    for (std::uint32_t place = 0; place < count; ++place)
        if (nameIs(records + place * kRecordSize, ability)) {
            places.insert_or_assign(std::string(ability), place);
            return records + place * kRecordSize;
        }
    return 0;
}

// Where a bound of an ability's attribute is defined, "<ability>.<attribute>.min" or ".max" (what follows "ability:");
// 0 when not found. The definitions are the game's data, read from its files at each start: never in a save.
std::uintptr_t definedAt(std::string_view path)
{
    const std::vector<std::string_view> names = split(path, ".");
    if (names.size() != 3 || (names[2] != "min" && names[2] != "max"))
        return 0;
    const std::uintptr_t record = abilityRecord(names[0]);
    const std::optional<Array> attributes = record ? arrayAt(record + kAttributesAt, kMostItems) : std::nullopt;
    for (std::uint32_t i = 0; attributes && i < attributes->count; ++i)
        if (const std::uintptr_t at = attributes->items + i * kAttributeSize; nameIs(at, names[1]))
            return at + (names[2] == "min" ? kAttributeMinAt : kAttributeMaxAt);
    return 0;
}

// Where the last property of a path from the game's object is kept ("player.isGameplayVisible"), or what an ability's
// definition says ("ability:Base_Ability.speed.min"); 0 if not found.
std::uintptr_t propertyAtPath(std::string_view path)
{
    if (path.starts_with(kAbilityPath))
        return definedAt(path.substr(kAbilityPath.size()));
    const std::vector<std::string_view> names = split(path, ".");
    const std::uintptr_t object = walk(names, names.size() - 1);
    return object ? valueAt(object, names.back()) : 0;
}

// The object a whole path names ("player.inv"); 0 when a step is missing.
std::uintptr_t objectAt(std::string_view path)
{
    const std::vector<std::string_view> names = split(path, ".");
    return walk(names, names.size());
}

// An array of handles' object, by its place in it (measured: two enemies at +0 and +8); 0 for an empty handle.
std::uintptr_t listedObject(const Array& list, std::uint32_t index)
{
    return objectOf(pointerIn(list, index));
}

// Where each item of the inventory component `object` is; false if its array cannot be read.
template <class Each>
bool eachItemAt(std::uintptr_t object, const ItemLayout& items, Each each)
{
    const std::optional<Array> array = items.size ? arrayAt(object + items.array, kMostItems) : std::nullopt;
    for (std::uint32_t i = 0; array && i < array->count; ++i)
        each(array->items + std::uintptr_t{i} * items.size);
    return array.has_value();
}

// Each item's name's index and its quantity; false as eachItemAt.
template <class Each>
bool eachItem(std::uintptr_t object, const ItemLayout& items, Each each)
{
    return eachItemAt(object, items, [&](std::uintptr_t at) {
        std::uint32_t index = 0;
        std::int32_t quantity = 0;
        if (readAt(at + items.name, index) && readAt(at + items.quantity, quantity))
            each(index, quantity);
    });
}

// The quantity of an item in the inventory component `object`, its stacks added.
std::optional<long long> itemCount(std::uintptr_t object, std::string_view item, const ItemLayout& items)
{
    long long total = 0;
    if (!eachItem(object, items, [&](std::uint32_t index, std::int32_t quantity) {
            if (named(index, item))
                total += quantity;
        }))
        return std::nullopt;
    return total;
}

// The int an object's property holds; with "name:<hex>", the int at that offset in the (non-empty) array it holds.
std::optional<long long> intOf(std::uintptr_t object, std::string_view name)
{
    const std::uintptr_t at = valueAt(object, name);
    std::int32_t number = 0;
    if (!at || !readAt(at, number))
        return std::nullopt;
    return number;
}

std::optional<long long> term(std::string_view text, const ItemLayout& items)
{
    std::string_view item;
    if (const std::size_t hash = text.find('#'); hash != std::string_view::npos) {
        item = text.substr(hash + 1);
        text = text.substr(0, hash);
    }
    const std::vector<std::string_view> names = split(text, ".");
    // The last name read as a value, unless the path names an inventory.
    const std::uintptr_t object = walk(names, item.empty() ? names.size() - 1 : names.size());
    if (!object)
        return std::nullopt;
    return item.empty() ? intOf(object, names.back()) : itemCount(object, item, items);
}

} // namespace

std::string install(std::string_view rootClass)
{
    std::lock_guard lock(g_lock);
    if (installed())
        return {};
    const Image image = game();
    void** const table = vtableOf(image, ".?AV" + std::string(rootClass) + "@@");
    if (!table)
        return std::string(rootClass) + "'s virtual table was not found";
    const auto inImage = [&](std::uintptr_t at) {
        return at >= reinterpret_cast<std::uintptr_t>(image.base) && at < reinterpret_cast<std::uintptr_t>(image.base) + image.size;
    };
    for (const Span& data : sections(image, IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE))
        for (std::size_t i = 0; i + 16 <= data.size && !installed(); i += 8) {
            std::uintptr_t value;
            std::uint32_t count;
            std::memcpy(&value, data.from + i, 8);
            std::memcpy(&count, data.from + i + 8, 4);
            if (value < kLowestAddress || value % 8 || inImage(value))
                continue;
            const auto at = reinterpret_cast<std::uintptr_t>(data.from + i);
            // The game's object: its first word the class's virtual table.
            if (!g_rootAt && pointerAt(value) == reinterpret_cast<std::uintptr_t>(table))
                g_rootAt = at;
            if (!g_namesAt && count >= kFewestNames && count <= kMostNames && isNamePool(value))
                g_namesAt = at;
        }
    if (!g_rootAt)
        return "no global holds the game's " + std::string(rootClass);
    if (!g_namesAt)
        return "the name pool was not found";
    return {};
}

std::optional<std::vector<Carried>> carried(std::string_view inventory, const ItemLayout& items)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    const std::uintptr_t object = objectAt(inventory);
    std::map<std::uint32_t, long long> counts; // by name: an item kept in several stacks counted once
    if (!object || !eachItem(object, items, [&](std::uint32_t index, std::int32_t quantity) { counts[index] += quantity; }))
        return std::nullopt;
    std::vector<Carried> found;
    for (const auto& [index, count] : counts)
        if (const std::string& text = textOf(index); !text.empty() && count > 0)
            found.push_back({text, count});
    return found;
}

std::optional<Place> place(std::string_view position, std::string_view world)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    Place found;
    float xyz[3];
    if (!xyzAt(pointerAt(propertyAtPath(position)), xyz))
        return std::nullopt;
    found.x = xyz[0], found.y = xyz[1], found.z = xyz[2];
    // The world: its resource's file, that file's name ("<world>.w2w"), its extension left out.
    const std::uintptr_t worldObject = objectAt(world);
    const std::uintptr_t file = worldObject ? pointerAt(worldObject + kResourceFileAt) : 0;
    found.world = file ? textAt(pointerAt(file + kFileNameAt), kLongestFileName) : "";
    if (const std::size_t dot = found.world.rfind('.'); dot != std::string::npos)
        found.world.resize(dot);
    if (found.world.empty())
        return std::nullopt;
    return found;
}

namespace {

// The virtual function slot a native method's code calls in its object ("call [rax+disp32]"), looked for once; its own
// lock, never g_lock: the first look reads the executable for seconds.
std::optional<int> slotOf(std::string_view method)
{
    static std::mutex lock;
    static std::map<std::string, std::optional<int>, std::less<>> slots;
    std::lock_guard guard(lock);
    return foundOnce(slots, method, [&] { return nativeSlot(game(), method); });
}

} // namespace

bool callNative(std::string_view method, bool on, std::string& why)
{
    std::uintptr_t object = 0, function = 0;
    const std::optional<int> slot = slotOf(method); // its first look before g_lock (seconds)
    {
        std::lock_guard lock(g_lock);
        if (!installed()) {
            why = "the game's object was not found";
            return false;
        }
        object = pointerAt(g_rootAt);
        function = slot ? virtualOf(object, static_cast<std::size_t>(*slot)) : 0;
    }
    if (!function || !inCode(game(), reinterpret_cast<const std::uint8_t*>(function))) {
        why = std::string(method) + " was not found in the game's code";
        return false;
    }
    using Method = void (*)(void*, bool);
    return runNative([object, function, on] { reinterpret_cast<Method>(function)(reinterpret_cast<void*>(object), on); }, why,
                     kNativeWaitMs);
}

bool callNativeNamed(std::string_view method, std::string_view name, std::string& why)
{
    static std::mutex once;
    static std::map<std::string, const std::uint8_t*, std::less<>> functions;
    const std::uint8_t* function = [&] { // before g_lock, as slotOf
        std::lock_guard guard(once);
        return foundOnce(functions, method, [&] { return nativeOfName(game(), method); });
    }();
    std::uintptr_t object = 0;
    std::optional<std::uint32_t> index;
    {
        std::lock_guard lock(g_lock);
        object = installed() ? pointerAt(g_rootAt) : 0;
        index = object ? indexOf(name) : std::nullopt;
    }
    if (!function || !index) {
        why = std::format("{}({}) was not found in the game", method, name);
        return false;
    }
    using Method = void (*)(void*, const std::uint32_t*);
    return runNative([object, function, index] { reinterpret_cast<Method>(function)(reinterpret_cast<void*>(object), &*index); }, why,
                     kNativeWaitMs);
}

namespace {

// A script function as the engine keeps it (read in the console's executor, 2026-12-24): its name, what it returns (a
// property), its parameters, the properties to destroy after a call, its parameters' block; a type's virtual slots.
constexpr std::uintptr_t kBaseClassAt = 0x10, kFunctionsAt = 0x48, kFunctionNameAt = 0x10, kReturnAt = 0x20, kParametersAt = 0x28, kDestroyedAt = 0x40, kBlockSizeAt = 0x58;
constexpr std::uintptr_t kCodeAt = 0x88, kCodeSizeAt = 0x90; // its bytecode: a native method has none
constexpr std::uintptr_t kPropertyTypeAt = 8;
constexpr std::size_t kTypeNameSlot = 1, kTypeSizeSlot = 2, kConstructSlot = 11, kDestroySlot = 12, kCopySlot = 14, kReleaseSlot = 15, kParseSlot = 18;
constexpr std::uint32_t kMostFunctions = 10000, kMostParameters = 64, kLargestBlock = 0x10000;
constexpr int kMostBases = 64;
constexpr std::size_t kSpare = 16; // bytes after a block handed to the engine: never empty, nor written past its end

using Call = bool (*)(std::uintptr_t function, std::uintptr_t object, void* parameters, void* result);

// The engine's call of a script function, where the console's executor makes its own with nothing returned: "xor r9d, r9d;
// mov r8, rsi; xor edx, edx; mov rcx, rbx; call". Null unless there is one such place alone.
Call scriptCall()
{
    static const Call found = []() -> Call {
        constexpr std::string_view kCalled("\x45\x33\xC9\x4C\x8B\xC6\x33\xD2\x48\x8B\xCB\xE8", 12);
        const Image image = game();
        const std::uint8_t* target = nullptr;
        for (const Span& span : sections(image, IMAGE_SCN_MEM_EXECUTE)) {
            const std::string_view code(reinterpret_cast<const char*>(span.from), span.size);
            for (std::size_t at = code.find(kCalled); at != std::string_view::npos; at = code.find(kCalled, at + 1)) {
                if (target || at + kCalled.size() + 4 > code.size())
                    return nullptr;
                std::int32_t rel;
                std::memcpy(&rel, span.from + at + kCalled.size(), 4);
                target = span.from + at + kCalled.size() + 4 + rel;
            }
        }
        return target && inCode(image, target) ? reinterpret_cast<Call>(const_cast<std::uint8_t*>(target)) : nullptr;
    }();
    return found;
}

// The script function of that name an object of class `cls` answers with: its class's own, else its nearest base's.
std::uintptr_t functionOf(std::uintptr_t cls, std::string_view name)
{
    for (int bases = 0; cls && bases < kMostBases; ++bases, cls = pointerAt(cls + kBaseClassAt)) {
        const std::optional<Array> functions = arrayAt(cls + kFunctionsAt, kMostFunctions);
        for (std::uint32_t i = 0; functions && i < functions->count; ++i) {
            const std::uintptr_t function = pointerIn(*functions, i);
            std::uint32_t index = 0;
            if (function && readAt(function + kFunctionNameAt, index) && named(index, name))
                return function;
        }
    }
    return 0;
}

template <class Result, class... Arguments>
Result typeCall(std::uintptr_t property, std::size_t slot, Arguments... arguments)
{
    const std::uintptr_t type = pointerAt(property + kPropertyTypeAt);
    return reinterpret_cast<Result (*)(std::uintptr_t, Arguments...)>(virtualOf(type, slot))(type, arguments...);
}

// A property's place in the parameters' block; null when it is out of it, or kept elsewhere (a script object's).
std::uint8_t* placeIn(std::vector<std::uint8_t>& block, std::uintptr_t property)
{
    std::uint64_t place = 0;
    return property && pointerAt(property + kPropertyTypeAt) && readAt(property + kPropertyPlaceAt, place) &&
                   !((place >> 32) & kScriptProperty) && static_cast<std::uint32_t>(place) < block.size()
               ? block.data() + static_cast<std::uint32_t>(place)
               : nullptr;
}

// The properties of an array, each with its place in the block; nothing when one has none.
using Placed = std::vector<std::pair<std::uintptr_t, std::uint8_t*>>;
std::optional<Placed> placedIn(std::vector<std::uint8_t>& block, const Array& properties)
{
    Placed placed;
    for (std::uint32_t i = 0; i < properties.count; ++i) {
        const std::uintptr_t property = pointerIn(properties, i);
        std::uint8_t* const at = placeIn(block, property);
        if (!at)
            return std::nullopt;
        placed.emplace_back(property, at);
    }
    return placed;
}

// The beginning of what a function gives back: a bool, an int or a float in the first, a vector's x, y, z, w; the rest of a
// shorter answer is zero.
using Returned = std::array<std::uint32_t, 4>;
static_assert(sizeof(Returned) <= kSpare); // read whatever the answer's size

// `function` called with its parameters in `block`, its result made for it and dropped, its beginning in `first`.
void callWith(Call call, std::uintptr_t function, std::uintptr_t object, std::vector<std::uint8_t>& block, Returned* first)
{
    const std::uintptr_t returned = pointerAt(function + kReturnAt);
    if (!returned) {
        call(function, object, block.data(), nullptr);
        return;
    }
    std::vector<std::uint8_t> result(std::min(typeCall<std::uint32_t>(returned, kTypeSizeSlot), kLargestBlock) + kSpare);
    typeCall<void>(returned, kConstructSlot, result.data());
    call(function, object, block.data(), result.data());
    if (first)
        std::memcpy(first, result.data(), sizeof *first);
    typeCall<void>(returned, kDestroySlot, result.data());
}

// What an auto loot call's arguments stand for: {to} the value of a property of the same type, {item} an item's own number.
struct Given {
    std::uintptr_t to = 0, toProperty = 0; // where the value is kept now, and its property
    std::uint32_t item = 0;
};

// `argument` made in a parameter's place when it stands for something; nothing when it does not, false when it cannot be.
std::optional<bool> giveArgument(std::uintptr_t property, std::uint8_t* at, std::string_view argument, const Given& given)
{
    if (argument == "{to}") { // by the type's own copy, which counts one more reference: the same type or nothing
        if (!given.to || pointerAt(property + kPropertyTypeAt) != pointerAt(given.toProperty + kPropertyTypeAt))
            return false;
        typeCall<void>(property, kCopySlot, at, given.to);
        return true;
    }
    if (argument == "{item}") {
        if (typeCall<std::uint32_t>(property, kTypeSizeSlot) != sizeof given.item)
            return false;
        std::memcpy(at, &given.item, sizeof given.item);
        return true;
    }
    return std::nullopt;
}

// One call of `function` (functionOf's for the line, 0: none), on the game's thread, as the console's executor makes its own;
// "" when made, else why not. `returned`: the beginning of what it gives back.
std::string callOne(Call call, std::uintptr_t function, std::uintptr_t object, const ScriptCall& line, const Given& given = {},
                    Returned* returned = nullptr)
{
#pragma pack(push, 4)
    struct Text { // the engine's string: its characters, their count with the final zero
        const char* data;
        std::uint32_t size;
    };
#pragma pack(pop)
    std::uint32_t size = 0, code = 0;
    if (!function || !readAt(function + kBlockSizeAt, size) || size > kLargestBlock)
        return line.method + ": no such method";
    if (!pointerAt(function + kCodeAt) || !readAt(function + kCodeSizeAt, code) || !code)
        return line.method + ": a native method, not a script's";
    const std::optional<Array> parameters = arrayAt(function + kParametersAt, kMostParameters);
    const std::optional<Array> destroyed = arrayAt(function + kDestroyedAt, kMostFunctions);
    if (!parameters || !destroyed || line.arguments.size() > parameters->count)
        return line.method + ": fewer parameters than given";
    std::vector<std::uint8_t> block(size + kSpare); // zero, as the engine's own
    const std::optional<Placed> placed = placedIn(block, *parameters), released = placedIn(block, *destroyed);
    if (!placed || !released) // before anything is made in the block
        return line.method + ": its parameters are kept in a way not known";
    std::string unread; // an argument the engine could not read: the call is not made with a zero in its place
    for (std::size_t i = 0; i < placed->size(); ++i) {
        const auto& [property, at] = (*placed)[i];
        typeCall<void>(property, kConstructSlot, at);
        if (i < line.arguments.size()) {
            const Text text{line.arguments[i].c_str(), static_cast<std::uint32_t>(line.arguments[i].size() + 1)};
            const std::optional<bool> stood = giveArgument(property, at, line.arguments[i], given);
            if (!(stood ? *stood : typeCall<bool>(property, kParseSlot, at, &text)) && unread.empty())
                unread = std::format("{}: {} is not a value of its parameter {}", line.method, line.arguments[i], i + 1);
        }
    }
    if (unread.empty())
        callWith(call, function, object, block, returned);
    for (const auto& [property, at] : *released)
        typeCall<void>(property, kReleaseSlot, at);
    return unread;
}

// An object found on another thread, to call on the game's: its class and its handle's data then. Not there(): passed over.
struct Target {
    std::uintptr_t object = 0, cls = 0, handle = 0;
    std::vector<std::uintptr_t> functions; // one per call: found with the object, the game's thread never waits on g_lock

    static std::uintptr_t handleOf(std::uintptr_t object)
    {
        const std::uintptr_t handle = pointerAt(object + kHandleObjectAt);
        return handle && pointerAt(handle + kHandleObjectAt) == object ? handle : 0;
    }
    // Under g_lock, as functionOf. `methods`: an empty one has no function.
    static Target of(std::uintptr_t object, const std::vector<ScriptCall>& methods)
    {
        Target target{object, pointerAt(object + kClassAt), handleOf(object), {}};
        for (const ScriptCall& line : methods)
            target.functions.push_back(line.method.empty() ? 0 : functionOf(target.cls, line.method));
        return target;
    }
    bool there() const { return cls && handle && pointerAt(object + kClassAt) == cls && handleOf(object) == handle; }
};

} // namespace

bool callEach(const std::vector<std::uintptr_t>& objects, const std::vector<ScriptCall>& calls, std::string& why)
{
    const Call call = scriptCall(); // its first look reads the executable, before g_lock
    if (!call) {
        why = "the engine's script call was not found in the game's code";
        return false;
    }
    std::vector<Target> targets;
    {
        std::lock_guard lock(g_lock); // the names' caches
        for (const std::uintptr_t object : objects)
            targets.push_back(Target::of(object, calls));
    }
    bool started = false; // a fault in a call ends the job, not run again either
    std::string failed;   // the first failure; the other objects are called all the same
    const bool ran = runNative([&] {
        started = true;
        for (const Target& target : targets)
            for (std::size_t c = 0; c < calls.size() && target.there(); ++c) { // seen again before each: the one before may have ended it
                if (const std::string error = callOne(call, target.functions[c], target.object, calls[c]); !error.empty()) {
                    if (failed.empty())
                        failed = error;
                    break;
                }
            }
    }, why, kNativeWaitMs);
    if (ran)
        why = failed;
    return started;
}

namespace {

// A property read as true or not (CallEach::Flag); one the object lacks says nothing.
bool flagHolds(std::uintptr_t object, const CallEach::Flag& flag)
{
    const std::uintptr_t at = propertyAt(object, flag.property);
    std::uint8_t set = 0;
    std::uint32_t count = 0;
    if (!at || !(flag.counted ? readAt(at + kArrayCountAt, count) : readAt(at, set)))
        return false;
    // A text's count has its final zero: one alone is an empty one. shortcut: an array of one thing reads as empty too,
    // until a line needs an array here.
    return (flag.counted ? count > 1 : set != 0) != flag.negate;
}

// Whether a script function gives back a value of that type ("Float").
bool gives(std::uintptr_t function, std::string_view type)
{
    const std::uintptr_t returned = function ? pointerAt(function + kReturnAt) : 0;
    std::uint32_t name = 0;
    return returned && readAt(typeCall<std::uintptr_t>(returned, kTypeNameSlot), name) && named(name, type);
}

// An item of a thing's, as read in place.
struct Lot {
    LootItem item;
    std::uint32_t id = 0;
};

std::vector<Lot> lotsOf(std::uintptr_t inventory, const ItemLayout& items)
{
    constexpr std::uint32_t kMostTags = 256;
    std::vector<Lot> lots;
    eachItemAt(inventory, items, [&](std::uintptr_t at) {
        Lot lot;
        std::uint32_t name = 0, category = 0;
        if (!readAt(at + items.name, name) || !readAt(at + items.category, category) || !readAt(at + items.id, lot.id) ||
            !readAt(at + items.quantity, lot.item.count) || lot.item.count <= 0)
            return;
        const std::optional<Array> tags = arrayAt(at + items.tags, kMostTags);
        if (!tags) // a quest's item could not be told: left
            return;
        lot.item.name = textOf(name), lot.item.category = textOf(category);
        for (std::uint32_t i = 0; i < tags->count; ++i)
            if (std::uint32_t tag = 0; readAt(tags->items + sizeof tag * i, tag))
                lot.item.tags.push_back(textOf(tag));
        lots.push_back(std::move(lot));
    });
    return lots;
}

// Whether a lot is still whole there: the take refused by the game's method, which says nothing.
bool stillThere(std::uintptr_t inventory, const ItemLayout& items, const Lot& lot)
{
    bool whole = false;
    eachItemAt(inventory, items, [&](std::uintptr_t at) {
        std::uint32_t id = 0;
        std::int32_t count = 0;
        whole = whole || (readAt(at + items.id, id) && id == lot.id && readAt(at + items.quantity, count) && count >= lot.item.count);
    });
    return whole;
}

} // namespace

bool anyFlag(std::uintptr_t object, const std::vector<CallEach::Flag>& flags)
{
    std::lock_guard lock(g_lock);
    return installed() && std::ranges::any_of(flags, [&](const CallEach::Flag& flag) { return flagHolds(object, flag); });
}

std::optional<Looted> loot(const std::vector<std::uintptr_t>& things, const CallEach& line, const LootCalls& calls, std::string_view bag,
                           const ItemLayout& items, bool stopFull, const Looter& looter, std::string& why)
{
    const Call call = scriptCall(); // before g_lock, as callEach
    if (!call) {
        why = "the engine's script call was not found in the game's code";
        return std::nullopt;
    }
    enum : std::size_t { kTake, kWeight, kQuality }; // the order of an inventory's methods
    const std::vector<std::string> ofItem{"{item}"};
    const std::vector<ScriptCall> methods{calls.take, {calls.weight, ofItem}, {calls.quality, ofItem}};
    struct From {
        Target thing, inventory;
        std::vector<Lot> lots;
    };
    std::vector<From> all;
    Target owner; // whose property the character's inventory is
    // Asked of the character, or of what it holds, before each thing is taken from.
    struct Asked {
        const LootCalls::Asked& line;
        const char* gives;
        Target of;
    };
    Asked full{calls.full, "Bool", {}}, load{calls.load, "Float", {}}, limit{calls.limit, "Float", {}};
    std::uintptr_t bagProperty = 0;
    {
        std::lock_guard lock(g_lock); // the names' caches
        const std::vector<std::string_view> names = split(bag, ".");
        owner = Target::of(installed() ? walk(names, names.size() - 1) : 0, {});
        bagProperty = propertyNamed(owner.object, names.back());
        for (Asked* asked : {&full, &load, &limit})
            if (stopFull && !asked->line.of.empty())
                asked->of = Target::of(objectAt(asked->line.of), {asked->line.call});
        for (const std::uintptr_t thing : things) {
            From from{Target::of(thing, line.calls), Target::of(objectOf(pointerAt(propertyAt(thing, line.from))), methods), {}};
            from.lots = lotsOf(from.inventory.object, items);
            std::erase_if(from.lots, [&](const Lot& lot) { return !looter.takes(lot.item); });
            if (from.lots.empty())
                continue;
            if ((!calls.weight.empty() && !gives(from.inventory.functions[kWeight], "Float")) ||
                (!calls.quality.empty() && !gives(from.inventory.functions[kQuality], "Int32"))) {
                why = calls.weight + ", " + calls.quality + ": not methods giving a number of the kind expected";
                return std::nullopt;
            }
            all.push_back(std::move(from));
        }
        for (const Asked* asked : {&full, &load, &limit})
            if (!all.empty() && !asked->of.functions.empty() && !gives(asked->of.functions[0], asked->gives)) {
                why = asked->line.call.method + ": no method giving a " + asked->gives;
                return std::nullopt;
            }
    }
    Looted looted;
    if (all.empty())
        return looted;
    bool started = false;
    std::string failed; // the first failure; the rest is taken all the same
    const auto made = [&](const std::string& error) {
        if (failed.empty())
            failed = error;
        return error.empty();
    };
    const auto answer = [&](const Asked& asked) {
        Returned bits{};
        const Target& of = asked.of;
        return of.there() && made(callOne(call, of.functions[0], of.object, asked.line.call, {}, &bits)) ? std::optional(bits[0]) : std::nullopt;
    };
    const bool ran = runNative([&] {
        started = true;
        for (From& from : all) {
            if (answer(full).value_or(0) & 0xFF) {
                looted.full = true;
                return;
            }
            const auto held = answer(load), most = answer(limit);
            looter.spare(held && most ? std::optional(std::bit_cast<float>(*most) - std::bit_cast<float>(*held)) : std::nullopt);
            const int before = looted.items;
            for (Lot& lot : from.lots) {
                if (!owner.there() || !from.thing.there() || !from.inventory.there()) // the one before may have ended it
                    break;
                const Given given{keptAt(owner.object, bagProperty), bagProperty, lot.id};
                Returned weight{}, quality{};
                if (!calls.weight.empty() && made(callOne(call, from.inventory.functions[kWeight], from.inventory.object, methods[kWeight], given, &weight)))
                    lot.item.weight = std::bit_cast<float>(weight[0]) / static_cast<float>(lot.item.count);
                if (!calls.quality.empty() && made(callOne(call, from.inventory.functions[kQuality], from.inventory.object, methods[kQuality], given, &quality)))
                    lot.item.quality = static_cast<int>(quality[0]);
                if (!looter.takes(lot.item))
                    continue;
                ScriptCall take = calls.take;
                std::ranges::replace(take.arguments, "{count}", std::to_string(lot.item.count));
                if (!made(callOne(call, from.inventory.functions[kTake], from.inventory.object, take, given)) ||
                    (from.inventory.there() && stillThere(from.inventory.object, items, lot)))
                    continue;
                ++looted.items;
                looter.took(lot.item);
            }
            for (std::size_t c = 0; looted.items > before && c < line.calls.size() && from.thing.there(); ++c)
                if (!made(callOne(call, from.thing.functions[c], from.thing.object, line.calls[c])))
                    break;
        }
    }, why, kNativeWaitMs);
    if (ran)
        why = failed;
    return started ? std::optional(looted) : std::nullopt;
}

namespace {

// The free camera object (CGame's, read by the getter's member): its place at +0x10 (x, y, z, w) and its angles at +0x20
// (roll, pitch, yaw, degrees), each again at +0x30 and +0x40 (MoveFreeCamera writes both: measured 2026-12-06).
constexpr std::uintptr_t kViewPlaceAt = 0x10, kViewAnglesAt = 0x20, kViewCopyAfter = 0x20;

// The offset a native getter reads in its object, looked for once; its own lock, never g_lock: the first look reads the
// executable for seconds, which the threads waiting on g_lock (the free camera's) need not wait for.
std::optional<std::uint32_t> memberOffset(std::string_view getter)
{
    static std::mutex lock;
    static std::map<std::string, std::optional<std::uint32_t>, std::less<>> members;
    std::lock_guard guard(lock);
    return foundOnce(members, getter, [&] { return nativeMember(game(), getter); });
}

// The first look of what that path needs, before g_lock (memberOffset).
void prepare(std::string_view path)
{
    if (path.starts_with(kAbilityPath))
        memberOffset(kDefinitionsGetter);
}

// Where the game's object keeps what that native getter reads; 0 when not found.
std::uintptr_t memberAt(std::string_view getter)
{
    const std::optional<std::uint32_t> member = memberOffset(getter);
    const std::uintptr_t object = installed() && member ? pointerAt(g_rootAt) : 0;
    return object ? object + *member : 0;
}

std::uintptr_t freeCameraObject(std::string_view getter)
{
    return pointerAt(memberAt(getter));
}

} // namespace

std::optional<View> freeCamera(std::string_view getter)
{
    memberOffset(getter); // as nativeFlag: its first look before g_lock
    std::lock_guard lock(g_lock);
    const std::uintptr_t camera = freeCameraObject(getter);
    float place[3], angles[3];
    if (!camera || !readAt(camera + kViewPlaceAt, place) || !readAt(camera + kViewAnglesAt, angles))
        return std::nullopt;
    return View{place[0], place[1], place[2], angles[0], angles[1], angles[2]};
}

std::optional<std::uint32_t> value(std::string_view path, std::uint8_t size)
{
    prepare(path);
    std::lock_guard lock(g_lock);
    if (!installed() || size > sizeof(std::uint32_t))
        return std::nullopt;
    const std::uintptr_t at = propertyAtPath(path);
    std::uint32_t read = 0; // little-endian: a bool's one byte is its low byte
    if (!readBytes(at, &read, size))
        return std::nullopt;
    return read;
}

std::optional<bool> flag(std::string_view path)
{
    const std::optional<std::uint32_t> byte = value(path, 1);
    return byte ? std::optional<bool>(*byte != 0) : std::nullopt;
}

bool setValue(std::string_view path, std::uint32_t value, std::uint8_t size)
{
    // Found and written on the game's thread, at its tick: a load (on that thread too) cannot free the object between
    // the walk and the write. No one holds g_lock while waiting for a tick (callNative lets it go first).
    if (size > sizeof value)
        return false;
    bool written = false;
    std::string out;
    const std::string where(path);
    prepare(path);
    const bool ran = runNative([&written, &where, value, size] {
        std::lock_guard lock(g_lock);
        if (!installed())
            return;
        const std::uintptr_t at = propertyAtPath(where);
        SIZE_T done = 0;
        written = at && WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(at), &value, size, &done) &&
                  done == size;
    }, out, kNativeWaitMs);
    return ran && written;
}

std::optional<std::pair<int, int>> copyEach(std::string_view array, std::string_view when, std::string_view field,
                                            std::string_view from)
{
    const std::string arrayPath(array), whenName(when), fieldName(field), fromName(from);
    // One walk of the array (g_lock held): the objects matched, the array's count, and whether one needs the write; the
    // write made only on the game's thread, at its tick, where a load cannot free an object under it.
    struct Walked {
        int matched = 0, total = 0;
        bool differs = false; // a target not at its source: the write is needed
    };
    const auto walk = [&](bool write) -> std::optional<Walked> {
        const std::uintptr_t at = installed() ? propertyAtPath(arrayPath) : 0;
        const std::optional<Array> list = at ? arrayAt(at, kMostItems) : std::nullopt;
        if (!list)
            return std::nullopt;
        int count = 0;
        bool differs = false;
        for (std::uint32_t i = 0; i < list->count; ++i) {
            const std::uintptr_t thing = listedObject(*list, i);
            std::uint8_t yes = 1;
            if (!thing || (!whenName.empty() && (!readAt(propertyAt(thing, whenName), yes) || !yes)))
                continue;
            const std::uintptr_t target = propertyAt(thing, fieldName), source = propertyAt(thing, fromName);
            float value = 0, now = 0;
            if (!target || !source || !readAt(source, value) || !readAt(target, now) || !std::isfinite(value))
                continue;
            ++count;
            differs |= now != value;
            SIZE_T done = 0;
            if (write && now != value)
                WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(target), &value, sizeof value, &done);
        }
        return Walked{count, static_cast<int>(list->count), differs};
    };
    std::optional<Walked> seen;
    {
        std::lock_guard lock(g_lock);
        seen = walk(false); // read here, as value() does: the game's thread asked only when something is to write
    }
    if (seen && seen->differs) {
        std::string out;
        runNative([&] {
            std::lock_guard lock(g_lock);
            seen = walk(true);
        }, out, kNativeWaitMs);
    }
    return seen ? std::optional(std::pair{seen->matched, seen->total}) : std::nullopt;
}

std::optional<bool> nativeFlag(std::string_view getter)
{
    memberOffset(getter); // its first look (seconds) before g_lock: the overlay asks this, the free camera waits on g_lock
    std::lock_guard lock(g_lock);
    std::uint8_t flag = 0;
    const std::uintptr_t at = memberAt(getter);
    if (!at || !readAt(at, flag))
        return std::nullopt;
    return flag != 0;
}

namespace {

// The member a small virtual function returns ("mov rax, [rcx+disp32]; ret": a getter of the object's), read in the
// game's own code; nothing for any other.
std::optional<std::uint32_t> virtualMember(std::uintptr_t function)
{
    constexpr std::uint8_t kMovRaxRcxDisp32[] = {0x48, 0x8B, 0x81}; // mov rax, [rcx+disp32]
    constexpr std::uint8_t kRet = 0xC3;
    std::uint8_t code[8] = {};
    if (!function || !inCode(game(), reinterpret_cast<const std::uint8_t*>(function)) || !readBytes(function, code, sizeof code) ||
        !std::equal(std::begin(kMovRaxRcxDisp32), std::end(kMovRaxRcxDisp32), code) || code[7] != kRet)
        return std::nullopt;
    std::int32_t member = 0;
    std::memcpy(&member, code + 3, sizeof member);
    return member >= 0 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(member)) : std::nullopt;
}

} // namespace

std::optional<std::string> classThrough(std::string_view chain, std::string* why)
{
    const auto failed = [&](std::string text) -> std::optional<std::string> {
        if (why)
            *why = std::move(text);
        return std::nullopt;
    };
    // Each getter's member found first, before g_lock (its first look reads the executable for seconds).
    std::vector<std::string> getters;
    for (const std::string_view step : split(chain, "."))
        if (step.ends_with("()"))
            getters.emplace_back(step.substr(0, step.size() - 2));
        else
            return failed(std::string(step) + " is no getter");
    // Where each getter's object is: the member its native code reads in the object (memberOffset), or, when that
    // code calls one of the object's virtual functions instead ("call [rax+disp32]": GetGuiManager), the member that
    // function reads, found in the object's own table at the walk.
    struct Step {
        std::optional<std::uint32_t> member;
        std::optional<int> slot;
    };
    std::vector<Step> steps;
    for (const std::string& getter : getters) {
        Step step{memberOffset(getter), std::nullopt};
        if (!step.member) {
            step.slot = slotOf(getter);
            if (!step.slot)
                return failed(getter + ": its native code reads no member and calls no virtual function");
        }
        steps.push_back(step);
    }
    std::lock_guard lock(g_lock);
    std::uintptr_t object = installed() ? pointerAt(g_rootAt) : 0;
    for (std::size_t i = 0; i < steps.size() && object; ++i) {
        std::optional<std::uint32_t> member = steps[i].member;
        if (!member) {
            const std::uintptr_t function = virtualOf(object, static_cast<std::size_t>(*steps[i].slot));
            member = virtualMember(function);
            if (!member)
                return failed(std::format("{}: its virtual function at {:#x} reads no member", getters[i], function));
        }
        object = pointerAt(object + *member); // the object itself, not a script property's handle (objectOf)
        if (!object && why) // what held nothing, for the log (no look in the executable here: g_lock is held)
            *why = getters[i] + ": nothing there now";
    }
    std::uint32_t name = 0;
    if (!object)
        return std::string(); // a step holds nothing: no such object now
    if (!readAt(pointerAt(object + kClassAt) + kClassNameAt, name))
        return failed(std::format("the object at {:#x} has no class read", object));
    const std::string& className = textOf(name);
    if (className.empty()) // not an object of the scripts' kind
        return failed(std::format("{} gave {:#x}, its class unnamed", getters.back(), object));
    return className;
}

// Where one of the game's systems is (its native getter `system`), and the members of it that its native `methods` read, as
// `member` finds them (nativeNameSet, nativeNumber). Found before g_lock, each once: the first look reads the executable for
// seconds. Nothing when one is not found (then `why`).
struct SystemMembers {
    SystemPlace place;
    std::vector<std::uint32_t> members;
};
std::optional<SystemMembers> systemMembers(std::string_view system, const std::vector<std::string>& methods,
                                           std::optional<std::uint32_t> (*member)(const Image&, std::string_view), std::string& why)
{
    static std::mutex lock;
    static std::map<std::string, std::optional<SystemPlace>, std::less<>> systems;
    static std::map<std::string, std::optional<std::uint32_t>, std::less<>> found; // a method is always asked of the same `member`
    std::lock_guard guard(lock);
    const auto place = foundOnce(systems, system, [&] { return nativeSystem(game(), system); });
    if (!place) {
        why = std::string(system) + " was not found in the game's code";
        return std::nullopt;
    }
    SystemMembers all{*place, {}};
    for (const std::string& method : methods) {
        const auto at = foundOnce(found, method, [&] { return member(game(), method); });
        if (!at) {
            why = method + " was not found in the game's code";
            return std::nullopt;
        }
        all.members.push_back(*at);
    }
    return all;
}

// The system itself now, 0 when there is none; under g_lock.
std::uintptr_t systemAt(const SystemPlace& place)
{
    constexpr std::uint32_t kMostSystems = 1000;
    const std::uintptr_t object = installed() ? pointerAt(g_rootAt) : 0;
    const std::optional<Array> all = object ? arrayAt(object + place.array, kMostSystems) : std::nullopt;
    const std::uintptr_t system = all && place.item / sizeof(std::uintptr_t) < all->count ? pointerAt(all->items + place.item) : 0;
    // Its handle in it names it back: anything else is not one.
    return system && pointerAt(pointerAt(system + kHandleObjectAt) + kHandleObjectAt) == system ? system : 0;
}

std::optional<std::vector<PlacedPin>> placedPins(std::string_view system, const std::string& count, const std::string& area, std::string& why)
{
    struct Pin { // the engine's, as its native getter of one reads it
        std::uint32_t id, area;
        float x, y;
        std::int32_t type;
    };
    constexpr std::uint32_t kMostPins = 1000;
    const auto members = systemMembers(system, {count, area}, nativeNumber, why);
    if (!members)
        return std::nullopt;
    std::lock_guard guard(g_lock);
    const std::uintptr_t manager = systemAt(members->place);
    std::uint32_t here = 0;
    const auto pins = manager ? arrayAt(manager + members->members[0] - kArrayCountAt, kMostPins) : std::nullopt;
    if (!pins || !readAt(manager + members->members[1], here))
        return std::nullopt;
    std::vector<PlacedPin> placed;
    for (std::uint32_t i = 0; i < pins->count; ++i)
        if (Pin pin; readAt(pins->items + i * sizeof(Pin), pin) && pin.area == here)
            placed.push_back({pin.x, pin.y});
    return placed;
}

std::optional<std::unordered_set<std::string>> systemNames(std::string_view system, const std::vector<std::string>& methods, std::string& why)
{
    const auto roots = systemMembers(system, methods, nativeNameSet, why);
    if (!roots)
        return std::nullopt;
    // A set is a tree: each node its name's index, then the nodes of the lower and the higher names.
    struct Node {
        std::uint32_t name, unused;
        std::uintptr_t lower, higher;
    };
    constexpr std::size_t kMostNodes = 100'000; // a tree changed while read could send it round
    std::lock_guard guard(g_lock);
    const std::uintptr_t manager = systemAt(roots->place);
    if (!manager)
        return std::nullopt;
    std::unordered_set<std::string> names;
    for (const std::uint32_t root : roots->members) {
        std::vector<std::uintptr_t> left{pointerAt(manager + root)};
        for (std::size_t seen = 0; !left.empty() && seen < kMostNodes; ++seen) {
            const std::uintptr_t at = left.back();
            left.pop_back();
            Node node;
            if (!at || !readAt(at, node))
                continue;
            names.insert(textOf(node.name));
            left.push_back(node.lower), left.push_back(node.higher);
        }
    }
    return names;
}

bool placeFreeCamera(std::string_view getter, const View& view)
{
    // No g_lock: 60 times a second, it must not wait for an overlay's walk of the game's storage.
    const std::uintptr_t camera = freeCameraObject(getter);
    const float place[3] = {view.x, view.y, view.z}, angles[3] = {view.roll, view.pitch, view.yaw};
    const auto write = [](std::uintptr_t at, const float (&values)[3]) {
        SIZE_T done = 0;
        return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(at), values, sizeof values, &done) && done == sizeof values;
    };
    return camera && write(camera + kViewPlaceAt, place) && write(camera + kViewAnglesAt, angles) &&
           write(camera + kViewPlaceAt + kViewCopyAfter, place) && write(camera + kViewAnglesAt + kViewCopyAfter, angles);
}

std::optional<GameCamera> gameCamera(const CameraLayout& layout)
{
    // The world's camera director (its getter's member), then where it keeps its place, angles and field of view.
    const std::optional<std::uint32_t> member = installed() ? memberOffset(layout.getter) : std::nullopt;
    std::lock_guard lock(g_lock);
    const std::uintptr_t world = member ? objectAt(layout.world) : 0;
    const std::uintptr_t director = world && member ? pointerAt(world + *member) : 0;
    float place[3], angles[3], fov = 0;
    if (!director || !readAt(director + layout.place, place) || !readAt(director + layout.angles, angles) ||
        !readAt(director + layout.fov, fov) || !(fov > 0 && fov < 180))
        return std::nullopt;
    return GameCamera{{place[0], place[1], place[2], angles[0], angles[1], angles[2]}, fov};
}

std::optional<std::array<float, 3>> placeKept(std::uintptr_t placeAt)
{
    float xyz[3];
    return xyzAt(placeAt, xyz) ? std::optional(std::to_array(xyz)) : std::nullopt;
}

std::optional<Spot> spot(std::string_view position)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    const std::vector<std::string_view> names = split(position, ".");
    const std::uintptr_t thing = walk(names, names.size() - 1), transform = thing ? pointerAt(valueAt(thing, names.back())) : 0;
    float xyz[3];
    return xyzAt(transform, xyz) ? std::optional(Spot{xyz[0], xyz[1], xyz[2], thing, transform}) : std::nullopt;
}

std::optional<float> headingKept(std::uintptr_t placeAt)
{
    constexpr std::uintptr_t kYawAt = 0x28; // a transform: place, scale, then roll, pitch and yaw (read 2027-01-01)
    float yaw = 0;
    return placeAt && readAt(placeAt + kYawAt, yaw) && std::isfinite(yaw) ? std::optional(yaw) : std::nullopt;
}

std::function<std::optional<std::array<float, 3>>()> boneOf(std::uintptr_t object, const std::string& bone, std::string& why)
{
    const ScriptCall line{"GetBoneWorldPosition", {bone}};
    const Call call = scriptCall(); // before g_lock, as callEach
    std::lock_guard lock(g_lock);
    Target target = Target::of(object, {line});
    if (!call || !target.there() || !target.functions[0]) {
        why = line.method + " was not found on the character";
        return {};
    }
    return [call, line, target = std::move(target)]() -> std::optional<std::array<float, 3>> {
        Returned place{};
        if (!target.there() || !callOne(call, target.functions[0], target.object, line, {}, &place).empty())
            return std::nullopt;
        const auto xyz = std::bit_cast<std::array<float, 4>>(place);
        return xyz[0] == 0 && xyz[1] == 0 && xyz[2] == 0 ? std::nullopt : std::optional(std::array{xyz[0], xyz[1], xyz[2]}); // no such bone
    };
}

bool showWorn(std::string_view inventory, const std::vector<std::string>& categories, const ItemLayout& items, bool shown,
              std::vector<Worn>& done, std::string& why)
{
    // The engine's own, behind its scripts' methods: an item's entity by its number, and an entity drawn or not.
    using EntityOf = std::uintptr_t (*)(std::uintptr_t inventory, std::uint32_t item);
    using Hide = void (*)(std::uintptr_t entity, bool hidden, bool atOnce, int reason);
    constexpr int kInGame = 0x10; // the reason its method gives
    static const auto entityOf = reinterpret_cast<EntityOf>(nativeOfName(game(), "GetItemEntityUnsafe"));
    const std::optional<int> hide = slotOf("SetHideInGame");
    if (!entityOf || !hide) {
        why = "the engine's way to hide what is worn was not found";
        return false;
    }
    Target bag;
    std::vector<std::uint32_t> worn;
    {
        std::lock_guard lock(g_lock);
        bag = Target::of(installed() ? objectAt(inventory) : 0, {});
        eachItemAt(bag.object, items, [&](std::uintptr_t at) {
            std::uint32_t category = 0, id = 0;
            if (readAt(at + items.category, category) && readAt(at + items.id, id) &&
                std::ranges::any_of(categories, [&](const std::string& name) { return named(category, name); }))
                worn.push_back(id);
        });
    }
    std::vector<Worn> now;
    const bool ran = runNative([&] {
        for (const std::uint32_t item : worn) {
            const std::uintptr_t entity = bag.there() ? entityOf(bag.object, item) : 0; // none: carried, not worn
            const std::uintptr_t function = entity ? virtualOf(entity, static_cast<std::size_t>(*hide)) : 0;
            if (!function || !inCode(game(), reinterpret_cast<const std::uint8_t*>(function)))
                continue;
            const Worn one{item, entity};
            if (!std::ranges::contains(done, one))
                reinterpret_cast<Hide>(function)(entity, !shown, true, kInGame);
            now.push_back(one);
        }
    }, why, kNativeWaitMs);
    if (ran)
        done = std::move(now);
    return ran;
}

std::optional<std::vector<Spot>> spots(std::string_view array)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    const std::uintptr_t at = propertyAtPath(array);
    const std::optional<Array> list = at ? arrayAt(at, kMostItems) : std::nullopt;
    if (!list)
        return std::nullopt;
    std::vector<Spot> found;
    for (std::uint32_t i = 0; i < list->count; ++i) {
        // Its object's place: its transform's x, y, z.
        const std::uintptr_t thing = listedObject(*list, i);
        const std::uintptr_t transform = thing ? pointerAt(propertyAt(thing, kTransform)) : 0;
        float xyz[3];
        if (xyzAt(transform, xyz))
            found.push_back({xyz[0], xyz[1], xyz[2], thing, transform});
    }
    return found;
}

// An actor's stat, now and at its most (g_lock held); none when it has none of that kind. `kind` none: its health's.
struct StatNow {
    float current = 0, most = 0;
};
static std::optional<StatNow> statOf(std::uintptr_t actor, const HealthLayout& layout, std::optional<std::int32_t> kind)
{
    const std::uintptr_t manager = installed() && actor ? objectOf(pointerAt(propertyAt(actor, layout.manager))) : 0;
    std::int32_t wanted = kind.value_or(-1);
    if (!manager || (!kind && !readAt(propertyAt(manager, layout.kind), wanted)))
        return std::nullopt;
    const std::uintptr_t statsAt = propertyAt(manager, layout.stats);
    const std::optional<Array> stats = statsAt ? arrayAt(statsAt, kMostStats) : std::nullopt;
    for (std::uint32_t i = 0; stats && i < stats->count; ++i) {
        const std::uintptr_t stat = stats->items + std::uintptr_t{i} * layout.size;
        std::int32_t statKind = -1;
        StatNow now;
        if (!readAt(stat + layout.kindAt, statKind) || statKind != wanted)
            continue;
        if (!readAt(stat + layout.current, now.current) || !readAt(stat + layout.most, now.most) || !std::isfinite(now.current) ||
            !std::isfinite(now.most))
            return std::nullopt;
        return now;
    }
    return std::nullopt;
}

std::optional<float> health(std::uintptr_t actor, const HealthLayout& layout)
{
    std::lock_guard lock(g_lock);
    const std::optional<StatNow> now = statOf(actor, layout, std::nullopt);
    if (now && now->current <= 0)
        return 0.0f; // dead, whatever its most (as the Unreal module's bars)
    return now && now->most > 0 ? std::optional(std::min(now->current / now->most, 1.0f)) : std::nullopt;
}

std::optional<float> posture(std::uintptr_t actor, const HealthLayout& layout)
{
    std::lock_guard lock(g_lock);
    std::int32_t drawn = 0;
    if (layout.posture < 0 || !installed() || !actor || !readAt(propertyAt(actor, layout.postureIf), drawn) || drawn != 1)
        return std::nullopt;
    const std::optional<StatNow> now = statOf(actor, layout, layout.posture);
    return now && now->most > 0 ? std::optional(std::clamp(now->current / now->most, 0.0f, 1.0f)) : std::nullopt;
}

namespace {

// Whether an entity meets a stored line's condition (StoredCondition).
bool meets(std::uintptr_t entity, const StoredCondition& condition, const ItemLayout& items)
{
    if (condition.path.empty())
        return true;
    bool holds = false;
    if (condition.holds) {
        const std::uintptr_t inventory = objectOf(pointerAt(propertyAt(entity, condition.path)));
        eachItem(inventory, items, [&](std::uint32_t index, std::int32_t quantity) {
            holds = holds || (quantity > 0 && (!condition.names || condition.names->contains(textOf(index))));
        });
    } else {
        std::uint8_t flag = 0;
        const std::uintptr_t at = propertyAt(entity, condition.path);
        // A handle's: whether it still names an object (its first byte alone may be 0; a bool's says 1).
        const std::uintptr_t handle = at ? pointerAt(at) : 0;
        const bool read = at && readAt(at, flag);
        holds = condition.values.empty() ? (read && flag == 1) || (handle && objectOf(handle) != handle)
                                         : read && std::ranges::contains(condition.values, flag);
    }
    return holds != condition.negate;
}

} // namespace

std::optional<std::vector<Spot>> stored(const StorageLayout& storage, const std::vector<std::string>& classes,
                                        const StoredCondition& condition, const ItemLayout& items, const Near& around)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    // The game object's storage of gameplay entities: a pool of elements, each starting with its entity.
    const std::uintptr_t pool = pointerAt(pointerAt(g_rootAt) + storage.member);
    const std::uintptr_t elements = pool ? pointerAt(pool + storage.elements) : 0;
    std::uint32_t count = 0;
    if (!elements || !readAt(pool + storage.count, count) || count > kMostStored)
        return std::nullopt;
    std::vector<Spot> found;
    // Tens of thousands of entities under g_lock, twice a second: each class's name asked once in a walk.
    std::unordered_map<std::uintptr_t, bool> wanted;
    const auto isWanted = [&](std::uintptr_t cls) {
        const auto [known, fresh] = wanted.try_emplace(cls);
        std::uint32_t name = 0;
        if (fresh && readAt(cls + kClassNameAt, name))
            known->second = std::ranges::any_of(classes, [&](const std::string& each) { return named(name, each); });
        return known->second;
    };
    constexpr std::uint32_t kBlock = 1024; // elements read at once
    std::vector<std::uint8_t> block;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (i % kBlock == 0) {
            block.assign(std::size_t{std::min(kBlock, count - i)} * storage.size, 0);
            if (!readBytes(elements + std::uintptr_t{i} * storage.size, block.data(), block.size()))
                return std::nullopt; // the storage moved meanwhile: the next look
        }
        std::uintptr_t entity = 0;
        std::memcpy(&entity, block.data() + std::size_t{i % kBlock} * storage.size, std::min<std::size_t>(storage.size, sizeof entity));
        if (!entity || !isWanted(pointerAt(entity + kClassAt)))
            continue;
        const std::uintptr_t transform = pointerAt(propertyAt(entity, kTransform));
        float xyz[3];
        if (!xyzAt(transform, xyz) || std::hypot(xyz[0] - around.x, xyz[1] - around.y, xyz[2] - around.z) > around.range ||
            !meets(entity, condition, items))
            continue;
        found.push_back({xyz[0], xyz[1], xyz[2], entity, transform});
    }
    return found;
}

std::optional<long long> value(std::string_view expression, const ItemLayout& items)
{
    std::lock_guard lock(g_lock);
    if (!installed())
        return std::nullopt;
    long long total = 0;
    for (std::string_view text : split(expression, " + ")) {
        const std::optional<long long> part = term(text, items);
        if (!part)
            return std::nullopt;
        total += *part;
    }
    return total;
}

} // namespace xm::red3::objects
