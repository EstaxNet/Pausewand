// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/reader.hpp"

#include "core/text_pieces.hpp"

#include <algorithm>
#include <cstring>

namespace xm::unreal {
namespace {

// UObjectBase (its InternalIndex and OuterPrivate, kInternalIndex and kOuter, are in the header)
constexpr std::size_t kClass = 0x10;
constexpr std::size_t kName = 0x18;
// FUObjectArray::ObjObjects, its fields relative to the chunk table's: max elements, elements, max chunks, chunks; and
// in an item, the object and its flags.
struct ArrayLayout {
    std::ptrdiff_t maxElements, elements, maxChunks, chunks;
    std::size_t object, flags;
};
constexpr ArrayLayout kLayouts[] = {
    {0x10, 0x14, 0x18, 0x1C, 0, 8}, // Unreal's: the chunk table, preallocated objects, then the counts
    {0x0C, 0x08, -8, -4, 8, 4},     // a studio's engine: the chunk counts first; flags, then the object
};
constexpr std::size_t kChunkSize = 65536;
constexpr std::uint32_t kMostNameBlocks = 8192; // the engine's own bound (FNameMaxBlocks)
constexpr std::uint32_t kMostNameCursor = 0x40000; // FNamePool's cursor, the bytes used in its current block: more is no pool
constexpr int kMostTriedFields = 512;  // a chain looked at to find the fields' layout: enough of it to trust
constexpr int kMostFields = 4096;      // a structure's fields: more is a chain that loops
constexpr std::string_view kDefaultPrefix = "Default__"; // a class's default object: its name's start
constexpr std::int32_t kMaxChunks = 4096; // a plausible table's bound: 268 million objects
// FNamePool::Blocks
constexpr std::size_t kBlocks = 0x10;

template <class T>
T at(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool plausiblePointer(std::uint64_t value)
{
    return value >= 0x10000 && value < 0x800000000000 && value % 8 == 0;
}

std::vector<std::uint8_t> readRange(const Read& read, std::uintptr_t begin, std::uintptr_t end)
{
    std::vector<std::uint8_t> bytes(end > begin ? end - begin : 0);
    if (!bytes.empty() && !read(begin, bytes.data(), bytes.size()))
        bytes.clear();
    return bytes;
}

// An FName entry's 2-byte header: its length in characters (shifted by 6), bit 0 set for UTF-16.
std::size_t entryLength(std::uint16_t header)
{
    return header >> 6;
}

bool entryWide(std::uint16_t header)
{
    return header & 1;
}

// A game's wide name (its own names in Chinese, its item ids) in UTF-8; a lone surrogate becomes U+FFFD.
std::string utf8Of(const std::u16string& wide)
{
    std::string text;
    for (std::size_t i = 0; i < wide.size(); ++i) {
        char32_t c = wide[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < wide.size() && wide[i + 1] >= 0xDC00 && wide[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (wide[++i] - 0xDC00); // a surrogate pair
        else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD; // a lone surrogate
        if (c < 0x80) {
            text += static_cast<char>(c);
        } else if (c < 0x800) {
            text += static_cast<char>(0xC0 | (c >> 6));
            text += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            text += static_cast<char>(0xE0 | (c >> 12));
            text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            text += static_cast<char>(0xF0 | (c >> 18));
            text += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return text;
}

// Whether a chunk's first two items, `stride` bytes apart (the object at `object` in each), hold the objects of index
// 0 and 1: the object table's start.
bool startsTable(const Read& read, std::uint64_t chunk, std::size_t object, std::size_t stride)
{
    std::uint64_t first = 0, second = 0;
    std::int32_t index0 = -1, index1 = -1;
    return read(chunk + object, &first, 8) && read(chunk + stride + object, &second, 8) && plausiblePointer(first)
           && plausiblePointer(second) && read(first + kInternalIndex, &index0, 4) && read(second + kInternalIndex, &index1, 4)
           && index0 == 0 && index1 == 1;
}

// An object table's counts: its objects within their room, and the chunks they fill, or every one (an engine may
// allocate them all at its start).
bool plausibleCounts(std::int32_t count, std::int32_t maxElements, std::int32_t maxChunks, std::int32_t numChunks)
{
    const auto filled = static_cast<std::int32_t>((count + kChunkSize - 1) / kChunkSize);
    return count >= 2 && count <= maxElements && maxChunks <= kMaxChunks && numChunks <= maxChunks
           && (numChunks == filled || numChunks == maxChunks);
}

} // namespace

std::uintptr_t findNamePool(const Read& read, std::uintptr_t begin, std::uintptr_t end)
{
    // Other structures also start with the first block (an open-world game keeps one in its data, before the pool, with a
    // single block): of every candidate, the pool is the one with the most blocks, each allocated, the one after not yet.
    const auto bytes = readRange(read, begin, end);
    std::uintptr_t best = 0;
    std::uint32_t bestBlocks = 0;
    for (std::size_t k = kBlocks; k + 8 <= bytes.size(); k += 8) {
        const auto block = at<std::uint64_t>(bytes, k);
        const auto currentBlock = at<std::uint32_t>(bytes, k - 8);
        const auto cursor = at<std::uint32_t>(bytes, k - 4);
        if (!plausiblePointer(block) || currentBlock >= kMostNameBlocks || cursor > kMostNameCursor || (best && currentBlock < bestBlocks))
            continue;
        bool blocks = k + (currentBlock + 2) * 8 <= bytes.size();
        for (std::uint32_t i = 1; blocks && i <= currentBlock; ++i)
            blocks = plausiblePointer(at<std::uint64_t>(bytes, k + i * 8));
        if (!blocks || at<std::uint64_t>(bytes, k + (currentBlock + 1) * 8) != 0)
            continue;
        char entry[6] = {};
        std::uint16_t header = 0;
        if (read(block, entry, sizeof(entry)) && (std::memcpy(&header, entry, 2), entryLength(header)) == 4
            && std::memcmp(entry + 2, "None", 4) == 0 && (!best || currentBlock > bestBlocks)) {
            best = begin + k - kBlocks;
            bestBlocks = currentBlock;
        }
    }
    return best;
}

ObjectArray findObjectArray(const Read& read, std::uintptr_t begin, std::uintptr_t end)
{
    const auto bytes = readRange(read, begin, end);
    for (std::size_t k = 8; k + 0x20 <= bytes.size(); k += 8) {
        const auto chunks = at<std::uint64_t>(bytes, k);
        std::uint64_t chunk = 0;
        if (!plausiblePointer(chunks))
            continue;
        for (const ArrayLayout& layout : kLayouts) {
            const auto field = [&](std::ptrdiff_t offset) { return at<std::int32_t>(bytes, k + offset); };
            const std::int32_t count = field(layout.elements), maxChunks = field(layout.maxChunks), numChunks = field(layout.chunks);
            if (!plausibleCounts(count, field(layout.maxElements), maxChunks, numChunks))
                continue;
            if (!chunk && (!read(chunks, &chunk, 8) || !plausiblePointer(chunk)))
                break;
            for (const std::size_t stride : {16, 24})
                if (startsTable(read, chunk, layout.object, stride))
                    return {begin + k, begin + k + layout.elements, stride, layout.object, layout.flags};
        }
    }
    return {};
}

Reader::Reader(Read read, std::uintptr_t namePool, const ObjectArray& objects)
    : read_(std::move(read)), names_(namePool), objects_(objects)
{
}

std::string Reader::name(std::uint32_t index) const
{
    const auto block = get<std::uint64_t>(names_ + kBlocks + (index >> 16) * 8);
    if (!block)
        return {};
    const std::uintptr_t entry = block + (index & 0xFFFF) * 2;
    const auto header = get<std::uint16_t>(entry);
    const std::size_t length = entryLength(header);
    if (length == 0 || length > 1024)
        return {};
    if (!entryWide(header)) {
        std::string text(length, '\0');
        return read_(entry + 2, text.data(), length) ? text : std::string{};
    }
    // A wide name: UTF-16.
    std::u16string wide(length, u'\0');
    if (!read_(entry + 2, wide.data(), length * 2))
        return {};
    return utf8Of(wide);
}

void Reader::forEachName(const std::function<bool(std::uint32_t, const std::string&)>& each) const
{
    // FNamePool: the current block and the cursor (bytes used in it), then the blocks. A block's entries follow each
    // other, each a 2-byte header (length << 6, bit 0 wide) and its characters, kept at even offsets.
    constexpr std::size_t kBlockBytes = 0x20000;
    const auto current = get<std::uint32_t>(names_ + kBlocks - 8);
    const auto cursor = get<std::uint32_t>(names_ + kBlocks - 4);
    std::vector<std::uint8_t> bytes(kBlockBytes);
    for (std::uint32_t b = 0; b <= current && b < kMostNameBlocks; ++b) {
        const auto block = get<std::uint64_t>(names_ + kBlocks + b * 8);
        std::size_t used = b == current ? std::min<std::size_t>(cursor, kBlockBytes) : kBlockBytes;
        // In 64 KB pieces: what can be read of the block (its end may not be committed yet).
        std::size_t read = 0;
        for (constexpr std::size_t kPiece = 0x10000; block && read < used; read += kPiece)
            if (!read_(block + read, bytes.data() + read, std::min(kPiece, used - read)))
                break;
        used = std::min(used, read);
        for (std::size_t at = 0; at + 2 <= used;) {
            std::uint16_t header = 0;
            std::memcpy(&header, bytes.data() + at, 2);
            const std::size_t length = entryLength(header), size = length * (entryWide(header) ? 2 : 1);
            if (length == 0 || at + 2 + size > used)
                break; // the rest of a block not filled
            const auto index = static_cast<std::uint32_t>(b << 16 | at / 2);
            if (!each(index, name(index)))
                return;
            at += (2 + size + 1) & ~std::size_t{1};
        }
    }
}

std::size_t Reader::objectCount() const
{
    return static_cast<std::size_t>(std::max(get<std::int32_t>(objects_.count), 0));
}

std::uintptr_t Reader::itemAt(std::size_t index) const
{
    const auto chunk = get<std::uint64_t>(get<std::uint64_t>(objects_.chunks) + index / kChunkSize * 8);
    return chunk ? chunk + index % kChunkSize * objects_.stride : 0;
}

std::uintptr_t Reader::object(std::size_t index) const
{
    const std::uintptr_t item = itemAt(index);
    return item ? get<std::uint64_t>(item + objects_.object) : 0;
}

std::vector<std::uintptr_t> Reader::objectsFrom(std::size_t from) const
{
    constexpr std::size_t kAtOnce = 256;
    const std::size_t count = objectCount();
    if (from >= count)
        return {};
    std::vector<std::uintptr_t> found(std::min({kAtOnce, count - from, kChunkSize - from % kChunkSize}));
    const std::uintptr_t items = itemAt(from);
    std::vector<std::uint8_t> bytes(found.size() * objects_.stride);
    if (items && read_(items, bytes.data(), bytes.size())) {
        for (std::size_t i = 0; i < found.size(); ++i)
            std::memcpy(&found[i], bytes.data() + i * objects_.stride + objects_.object, sizeof(found[i]));
    } else {
        for (std::size_t i = 0; items && i < found.size(); ++i) // not readable whole: what can be, one by one
            found[i] = object(from + i);
    }
    return found;
}

std::uintptr_t Reader::itemOf(std::uintptr_t object) const
{
    const std::int32_t index = indexOf(read_, object);
    if (index < 0 || static_cast<std::size_t>(index) >= objectCount())
        return 0;
    const std::uintptr_t item = itemAt(static_cast<std::size_t>(index));
    return item && get<std::uint64_t>(item + objects_.object) == object ? item : 0;
}

std::uintptr_t Reader::flagsOf(std::uintptr_t object) const
{
    const std::uintptr_t item = itemOf(object);
    return item ? item + objects_.flags : 0;
}

std::uintptr_t Reader::classOf(std::uintptr_t object) const
{
    return object ? get<std::uint64_t>(object + kClass) : 0;
}

std::uintptr_t Reader::outerOf(std::uintptr_t object) const
{
    return object ? get<std::uint64_t>(object + kOuter) : 0;
}

std::string Reader::name(std::uint32_t index, std::uint32_t number) const
{
    std::string text = name(index);
    if (number > 0 && !text.empty())
        text += "_" + std::to_string(number - 1);
    return text;
}

std::string Reader::nameOf(std::uintptr_t object) const
{
    return object ? name(get<std::uint32_t>(object + kName), get<std::uint32_t>(object + kName + 4)) : std::string{};
}

bool Reader::isNamed(std::uintptr_t object, std::string_view text) const
{
    const auto id = object ? get<std::uint64_t>(object + kName) : 0; // the name's index, then its number
    const auto index = static_cast<std::uint32_t>(id);
    const auto block = get<std::uint64_t>(names_ + kBlocks + (index >> 16) * 8);
    const auto header = block ? get<std::uint16_t>(block + (index & 0xFFFF) * 2) : std::uint16_t{0};
    // A number or a wide text: the text's length is not the entry's.
    return (id >> 32 || entryWide(header) || entryLength(header) == text.size()) && nameOf(object) == text;
}

std::pair<std::uint32_t, std::uint32_t> Reader::rawNameOf(std::uintptr_t object) const
{
    return {get<std::uint32_t>(object + kName), get<std::uint32_t>(object + kName + 4)};
}

std::string Reader::propertyName(std::uintptr_t property) const
{
    return fieldName_ && property ? name(get<std::uint32_t>(property + fieldName_)) : std::string{};
}

void Reader::findFieldLayout(std::uintptr_t structure) const
{
    // A field is a property: its class (FField::ClassPrivate at 8) named "...Property", its name readable. The class's
    // name is FFieldClass's first member, or after its construct function and flags (a studio's engine: 0x30).
    const auto isField = [this](std::uintptr_t field, std::size_t nameOffset, std::size_t typeName) {
        const auto fieldClass = plausiblePointer(field) ? get<std::uint64_t>(field + 8) : 0;
        const std::string type = fieldClass ? name(get<std::uint32_t>(fieldClass + typeName)) : std::string{};
        const std::string fieldName = type.ends_with("Property") ? name(get<std::uint32_t>(field + nameOffset)) : std::string{};
        // No space: a looser test let a wrong layout pass at a menu (buttons' texts and fields then not found).
        return !fieldName.empty() && std::ranges::all_of(fieldName, [](char c) { return c > 0x20 && c < 0x7F; });
    };
    for (std::size_t child = 0x30; child < 0x80; child += 8) {
        const auto first = get<std::uint64_t>(structure + child);
        for (const std::size_t nameOffset : {0x20, 0x28, 0x30}) {
            // FField::Next right before the name, or before the owner (a studio's engine swaps them).
            const std::size_t beforeName = nameOffset - 8, beforeOwner = nameOffset - 0x10;
            for (const std::size_t next : {beforeName, beforeOwner})
                for (const std::size_t typeName : {std::size_t{0}, std::size_t{0x30}}) {
                    // The whole chain must hold, not only the first field: a word read at the wrong offset can pass
                    // for one field by chance, and the layout is kept for the session.
                    bool holds = isField(first, nameOffset, typeName);
                    int count = 0;
                    for (std::uintptr_t field = first; holds && field && count < kMostTriedFields; ++count) {
                        field = get<std::uint64_t>(field + next);
                        holds = !field || isField(field, nameOffset, typeName);
                    }
                    // Before the owner only if two fields at least are linked that way: at that place a standard
                    // engine keeps the owner, which a one-field chain cannot tell apart.
                    if (holds && (next == beforeName || count >= 2)) {
                        childProperties_ = child;
                        fieldName_ = nameOffset;
                        fieldNext_ = next;
                        fieldTypeName_ = typeName;
                        findSizeOffset();
                        return;
                    }
                }
        }
    }
}

void Reader::findSizeOffset() const
{
    // UStruct::PropertiesSize right after ChildProperties, or 0x50 further (a studio's engine grew UStruct): where the
    // class Object, UObjectBase alone, says its 0x28 bytes aligned on 8. Unreal's place when neither does. The alignment
    // is read on 16 bits: that engine keeps another field in the upper half.
    constexpr std::int32_t kObjectSize = 0x28;
    constexpr std::uint16_t kObjectAlignment = 8;
    const std::uintptr_t object = findClass("Object");
    for (const std::size_t after : {std::size_t{8}, std::size_t{0x58}}) {
        if (object && get<std::int32_t>(object + childProperties_ + after) == kObjectSize
            && get<std::uint16_t>(object + childProperties_ + after + 4) == kObjectAlignment) {
            propertiesSize_ = after;
            return;
        }
    }
}

// Tried on the class at hand, then once on "Actor", which every Unreal game has, with fields.
void Reader::ensureLayout(std::uintptr_t structure) const
{
    if (fieldName_)
        return;
    if (structure)
        findFieldLayout(structure);
    if (!fieldName_ && !triedActor_) {
        triedActor_ = true;
        findFieldLayout(findClass("Actor"));
    }
}

std::uintptr_t Reader::superOf(std::uintptr_t structure) const
{
    ensureLayout(structure);
    // UStruct: SuperStruct, Children, then ChildProperties.
    return fieldName_ ? get<std::uint64_t>(structure + childProperties_ - 0x10) : 0;
}

bool Reader::isA(std::uintptr_t object, std::string_view className) const
{
    return firstOfChain(classOf(object), [&](std::uintptr_t structure) { return nameOf(structure) == className; }) != 0;
}

bool Reader::isClass(std::uintptr_t object) const
{
    // Class, BlueprintGeneratedClass, WidgetBlueprintGeneratedClass...
    return nameOf(classOf(object)).ends_with("Class");
}

bool Reader::isDefault(std::uintptr_t object) const
{
    return nameOf(object).starts_with(kDefaultPrefix);
}

std::uintptr_t Reader::defaultObject(std::string_view className) const
{
    const std::string wanted = std::string(kDefaultPrefix).append(className);
    return firstObject([&](std::uintptr_t candidate) { return isNamed(candidate, wanted); });
}

std::uintptr_t Reader::findClass(std::string_view className) const
{
    return firstObject([&](std::uintptr_t candidate) { return isNamed(candidate, className) && isClass(candidate); });
}

std::vector<Field> Reader::fields(std::uintptr_t structure) const
{
    ensureLayout(structure);
    // FProperty, from the field's name: ArrayDim (+0x10), ElementSize, PropertyFlags, RepIndex, Offset_Internal.
    constexpr std::size_t kElementSize = 0x14, kPropertyFlags = 0x18, kOffsetInternal = 0x24;
    std::vector<Field> out;
    if (!fieldName_ || !structure)
        return out;
    // FField: ClassPrivate at 8, Next at fieldNext_ (before NamePrivate, or before the owner); FProperty::Offset_Internal
    // 0x24 after the name.
    // A property's type ("FloatProperty"), and the structure a structure property holds (FStructProperty::Struct, as
    // read below; 0 for any other).
    const auto typeOf = [&](std::uint64_t property) {
        const auto propertyClass = property ? get<std::uint64_t>(property + 8) : 0;
        return propertyClass ? name(get<std::uint32_t>(propertyClass + fieldTypeName_)) : std::string{};
    };
    const auto structureOf = [&](std::uint64_t property) -> std::uintptr_t {
        const auto inner = property ? get<std::uint64_t>(property + fieldName_ + 0x50) : 0;
        return inner && nameOf(classOf(inner)).ends_with("Struct") ? inner : 0;
    };
    auto field = get<std::uint64_t>(structure + childProperties_);
    for (int guard = 0; field && guard < kMostFields; ++guard) {
        // After the name (8): FlagsPrivate (4, padded to 8), then FProperty: ArrayDim (+0x10), ElementSize (+0x14),
        // PropertyFlags (+0x18), RepIndex and replication condition, Offset_Internal (+0x24).
        out.push_back({get<std::int32_t>(field + fieldName_ + kOffsetInternal), name(get<std::uint32_t>(get<std::uint64_t>(field + 8) + fieldTypeName_)),
                       name(get<std::uint32_t>(field + fieldName_)), get<std::int32_t>(field + fieldName_ + kElementSize),
                       get<std::uint64_t>(field + fieldName_ + kPropertyFlags)});
        Field& made = out.back();
        // FStructProperty::Struct, after FProperty's RepNotifyFunc (+0x28) and its four link pointers; kept only if it
        // is a structure indeed.
        if (made.type == "StructProperty")
            made.structure = structureOf(field);
        // FEnumProperty::Enum after its underlying property; FByteProperty::Enum where a structure property keeps its
        // structure (0 for a plain byte). Kept only if it is an enum indeed.
        if (made.type == "EnumProperty" || made.type == "ByteProperty")
            if (const auto inner = get<std::uint64_t>(field + fieldName_ + (made.type == "EnumProperty" ? 0x58 : 0x50));
                inner && nameOf(classOf(inner)).ends_with("Enum"))
                made.enumeration = inner;
        // FBoolProperty after FProperty (+0x50): FieldSize, ByteOffset, ByteMask, FieldMask; kept when they read as such.
        if (made.type == "BoolProperty") {
            const auto size = get<std::uint8_t>(field + fieldName_ + 0x50), byte = get<std::uint8_t>(field + fieldName_ + 0x51);
            const auto mask = get<std::uint8_t>(field + fieldName_ + 0x52);
            if ((size == 1 || size == 2 || size == 4 || size == 8) && byte < size && mask) {
                made.boolByte = byte;
                made.boolMask = mask;
            }
        }
        // FArrayProperty::Inner, the elements' property: after its ArrayFlags in UE5 (+0x58), where a structure
        // property keeps its structure in UE4 (+0x50); kept where its type reads as a property.
        if (made.type == "ArrayProperty")
            for (const std::size_t at : {0x58, 0x50}) {
                const auto inner = get<std::uint64_t>(field + fieldName_ + at);
                if (std::string type = typeOf(inner); type.ends_with("Property")) {
                    made.elementStructure = type == "StructProperty" ? structureOf(inner) : 0;
                    made.elementType = std::move(type);
                    made.elementSize = get<std::int32_t>(inner + fieldName_ + kElementSize);
                    break;
                }
            }
        // FMapProperty (Unreal 4.25 on): KeyProp (+0x50), ValueProp (+0x58), then its FScriptMapLayout: ValueOffset
        // (+0x60), the set's HashNextIdOffset and HashIndexOffset, then an element's Size (+0x6C). Kept when both read as
        // properties and the layout holds together (the value after the key, within the element).
        if (made.type == "MapProperty") {
            const auto key = get<std::uint64_t>(field + fieldName_ + 0x50), value = get<std::uint64_t>(field + fieldName_ + 0x58);
            std::string keyType = typeOf(key), valueType = typeOf(value);
            const auto keySize = key ? get<std::int32_t>(key + fieldName_ + kElementSize) : 0, valueSize = value ? get<std::int32_t>(value + fieldName_ + kElementSize) : 0;
            const auto valueOffset = get<std::int32_t>(field + fieldName_ + 0x60), stride = get<std::int32_t>(field + fieldName_ + 0x6C);
            if (keyType.ends_with("Property") && valueType.ends_with("Property") && keySize > 0 && valueOffset >= keySize &&
                valueOffset + valueSize <= stride && stride <= 0x10000) {
                made.keyType = std::move(keyType);
                made.keySize = keySize;
                made.elementType = std::move(valueType);
                made.elementSize = valueSize;
                made.elementStructure = structureOf(value);
                made.valueOffset = valueOffset;
                made.mapStride = stride;
            }
        }
        field = get<std::uint64_t>(field + fieldNext_);
    }
    return out;
}

std::optional<Field> Reader::returnField(std::uintptr_t function, std::string_view type) const
{
    for (const Field& field : fields(function))
        if (field.flags & kReturnParm)
            return type.empty() || field.type == type ? std::optional(field) : std::nullopt;
    return std::nullopt;
}

std::uintptr_t Reader::findStruct(std::string_view structName) const
{
    return firstObject([&](std::uintptr_t candidate) { return isNamed(candidate, structName) && nameOf(classOf(candidate)) == "ScriptStruct"; });
}

std::int32_t Reader::structSize(std::uintptr_t structure) const
{
    ensureLayout(structure);
    // UStruct: ChildProperties, then PropertiesSize.
    return fieldName_ && structure ? get<std::int32_t>(structure + childProperties_ + propertiesSize_) : 0;
}

std::vector<std::pair<std::int64_t, std::string>> Reader::enumNames(std::uintptr_t enumeration) const
{
    // UEnum after UField (0x30) and CppType (an FString): its names. Unreal keeps an array of (FName, int64) pairs; a
    // studio's engine two arrays, the names and the values, behind pointers tagged with bit 0, then their count.
    std::vector<std::pair<std::int64_t, std::string>> out;
    if (!enumeration)
        return out;
    constexpr std::uintptr_t kNames = 0x40;
    const auto first = get<std::uint64_t>(enumeration + kNames), second = get<std::uint64_t>(enumeration + kNames + 8);
    const bool split = (first & 1) && (second & 1);
    const auto count = split ? get<std::int32_t>(enumeration + kNames + 16) : static_cast<std::int32_t>(second & 0xFFFFFFFF);
    for (std::int32_t i = 0; i < std::clamp(count, 0, 1024); ++i) {
        const std::uintptr_t nameAt = split ? (first & ~std::uint64_t{1}) + 8 * static_cast<std::uintptr_t>(i)
                                            : first + 16 * static_cast<std::uintptr_t>(i);
        const auto value = split ? get<std::int64_t>((second & ~std::uint64_t{1}) + 8 * static_cast<std::uintptr_t>(i))
                                 : get<std::int64_t>(nameAt + 8);
        std::string text = name(get<std::uint32_t>(nameAt), get<std::uint32_t>(nameAt + 4));
        if (const std::size_t colons = text.rfind("::"); colons != std::string::npos)
            text = text.substr(colons + 2);
        out.emplace_back(value, std::move(text));
    }
    return out;
}

std::uintptr_t Reader::scriptAddress(std::uintptr_t function) const
{
    ensureLayout(function);
    return fieldName_ && function ? get<std::uintptr_t>(function + childProperties_ + propertiesSize_ + 8) : 0;
}

namespace {

// The size of an expression of known size at `at` (a constant, a variable, self, no object), 0 for any other.
std::size_t simpleExpression(const std::vector<std::uint8_t>& script, std::size_t at)
{
    if (at >= script.size())
        return 0;
    switch (script[at]) {
    case 0x00: case 0x01: case 0x02: case 0x48: // a variable: local, member, default, local out; its property's pointer
        return 9;
    case kExIntConst: case kExFloatConst:
        return kExOpcodeBytes + kExNumberBytes;
    case 0x24: case 0x2C: // byte, int as a byte
        return 2;
    case 0x35: case 0x36: case 0x37: // int64, uint64, double
        return 9;
    case 0x17: case 0x25: case 0x26: case kExTrue: case kExFalse: case 0x2A: // self, 0, 1, a bool, no object
        return 1;
    default:
        return 0;
    }
}

// The first constant of a call's arguments from `start` (a bool's, or a number's by its opcode), followed by `following`
// simple arguments and the end of the call; none if there is none so.
std::optional<std::size_t> constantArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following,
                                            std::optional<std::uint8_t> number)
{
    constexpr std::size_t kReach = 256; // a call's arguments, at most
    for (std::size_t at = start; at < script.size() && at < start + kReach; ++at) {
        if (number ? script[at] != *number : !isBoolConstant(script[at]))
            continue;
        std::size_t next = at + kExOpcodeBytes + (number ? kExNumberBytes : 0);
        int read = 0;
        for (std::size_t size = 0; read < following && (size = simpleExpression(script, next)) != 0; ++read)
            next += size;
        if (read == following && next < script.size() && script[next] == kExEndFunctionParms)
            return at;
    }
    return std::nullopt;
}

} // namespace

std::optional<std::size_t> boolArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following)
{
    return constantArgument(script, start, following, std::nullopt);
}

std::optional<std::size_t> numberArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following, std::uint8_t opcode)
{
    return constantArgument(script, start, following, opcode);
}

std::vector<std::size_t> callsByName(const std::vector<std::uint8_t>& script, std::pair<std::uint32_t, std::uint32_t> name)
{
    std::vector<std::size_t> out;
    for (std::size_t at = 0; at + kExOpcodeBytes + kExNameBytes <= script.size(); ++at) {
        if (script[at] != kExVirtualFunction && script[at] != kExLocalVirtualFunction)
            continue;
        std::uint32_t words[kExNameBytes / sizeof(std::uint32_t)];
        std::memcpy(words, script.data() + at + kExOpcodeBytes, sizeof(words));
        if (words[0] == name.first && words[2] == name.second)
            out.push_back(at + kExOpcodeBytes + kExNameBytes);
    }
    return out;
}

std::vector<LetConstant> letConstants(const std::vector<std::uint8_t>& script)
{
    constexpr std::size_t kPointer = sizeof(std::uintptr_t), kVariableBytes = kExOpcodeBytes + kPointer;
    const auto propertyAt = [&](std::size_t at) {
        std::uintptr_t property = 0;
        std::memcpy(&property, script.data() + at, kPointer);
        return property;
    };
    std::vector<LetConstant> out;
    for (std::size_t at = 0; at + kExOpcodeBytes + kVariableBytes < script.size(); ++at) {
        const bool valued = script[at] == kExLet; // its property first, then as a bool's: the variable, the value
        const std::size_t variable = at + kExOpcodeBytes + (valued ? kPointer : 0), constant = variable + kVariableBytes;
        if ((!valued && script[at] != kExLetBool) || constant >= script.size() || simpleExpression(script, variable) != kVariableBytes)
            continue;
        const std::uint8_t opcode = script[constant];
        const std::size_t bytes = constantBytes(opcode);
        const bool fits = valued ? bytes && constant + kExOpcodeBytes + bytes <= script.size() : isBoolConstant(opcode);
        const std::uintptr_t property = propertyAt(variable + kExOpcodeBytes);
        if (fits && property && (!valued || property == propertyAt(at + kExOpcodeBytes)))
            out.push_back({property, constant});
    }
    return out;
}

std::vector<std::uint8_t> Reader::script(std::uintptr_t function) const
{
    ensureLayout(function);
    if (!fieldName_ || !function)
        return {};
    const std::uintptr_t data = scriptAddress(function);
    const auto count = get<std::int32_t>(function + childProperties_ + propertiesSize_ + 0x10);
    std::vector<std::uint8_t> bytes(count > 0 && count < (1 << 20) && data ? static_cast<std::size_t>(count) : 0);
    if (!bytes.empty() && !read_(data, bytes.data(), bytes.size()))
        bytes.clear();
    return bytes;
}

std::vector<std::uintptr_t> Reader::functions(std::uintptr_t structure) const
{
    ensureLayout(structure);
    std::vector<std::uintptr_t> out;
    if (!fieldName_ || !structure)
        return out;
    // UStruct::Children (UField chain, right before ChildProperties), linked by UField::Next at 0x28.
    auto child = get<std::uint64_t>(structure + childProperties_ - 8);
    for (int guard = 0; child && guard < 4096; ++guard, child = get<std::uint64_t>(child + 0x28))
        if (nameOf(classOf(child)).ends_with("Function"))
            out.push_back(child);
    return out;
}

std::uintptr_t Reader::findFunction(std::uintptr_t structure, std::string_view name) const
{
    std::uintptr_t found = 0;
    firstOfChain(structure, [&](std::uintptr_t declaring) {
        const auto declared = functions(declaring);
        const auto named = std::ranges::find_if(declared, [&](std::uintptr_t function) { return nameOf(function) == name; });
        if (named != declared.end())
            found = *named;
        return found != 0;
    });
    return found;
}

std::int32_t Reader::offsetOf(std::uintptr_t structure, std::string_view field) const
{
    const auto found = fieldWhere(structure, [&](const Field& candidate) { return candidate.name == field; });
    return found ? found->offset : -1;
}

// The Pawn field is looked up from the controller's own class: a game may have another class named "Controller"
// (seen in an Unreal 4.27 Blueprint game), and findClass would take it. Only a success is kept.
std::uintptr_t Reader::pawnOf(std::uintptr_t controller) const
{
    if (pawnOffset_ < 0 && controller)
        pawnOffset_ = offsetOf(classOf(controller), "Pawn");
    return controller && pawnOffset_ >= 0 ? get<std::uint64_t>(controller + static_cast<std::uintptr_t>(pawnOffset_)) : 0;
}

std::uintptr_t Reader::firstInstance(const std::string& className, const std::function<void()>& meanwhile) const
{
    std::uintptr_t fallback = 0;
    const std::uintptr_t live = firstObject([&, of = ofClass(className)](std::uintptr_t object) mutable {
        if (meanwhile)
            meanwhile();
        if (!of(object))
            return false;
        if (!isDefault(object))
            return !isClass(outerOf(object));
        if (!fallback)
            fallback = object;
        return false;
    });
    return live ? live : fallback;
}

std::uintptr_t Reader::playerController() const
{
    return firstOfClass("PlayerController", [&](std::uintptr_t candidate) { return !isDefault(candidate) && pawnOf(candidate); });
}

bool Reader::stillPlays(std::uintptr_t controller, std::uintptr_t pawn) const
{
    return pawn && itemOf(controller) && itemOf(pawn) && pawnOf(controller) == pawn;
}

std::uintptr_t Reader::playerPawn() const
{
    return pawnOf(playerController());
}

std::uintptr_t Reader::ownedBy(std::uintptr_t outer, std::string_view className) const
{
    return outer ? firstOfClass(className, [&](std::uintptr_t candidate) { return outerOf(candidate) == outer; }) : 0;
}

std::uintptr_t Reader::follow(std::uintptr_t start, std::string_view path, std::uintptr_t* parent) const
{
    std::uintptr_t object = start;
    for (std::size_t slash; object && (slash = path.find('/')) != std::string_view::npos; path.remove_prefix(slash + 1)) {
        const std::int32_t offset = offsetOf(classOf(object), path.substr(0, slash));
        object = offset >= 0 ? get<std::uint64_t>(object + static_cast<std::uintptr_t>(offset)) : 0;
    }
    if (parent)
        *parent = object;
    // A field that leads to the owner itself ("CachedHeroState/BodyState": an open-world game's state object
    // is not owned by the pawn that points to it), or the object it owns.
    if (object && object != start && isA(object, path)) {
        if (parent)
            *parent = outerOf(object); // what the owner must still belong to, as for one it owns
        return object;
    }
    return ownedBy(object, path);
}

std::uintptr_t Reader::pointedBy(std::uintptr_t object, std::string_view field) const
{
    const std::int32_t offset = object ? offsetOf(classOf(object), field) : -1;
    return offset >= 0 ? get<std::uint64_t>(object + static_cast<std::uintptr_t>(offset)) : 0;
}

std::uintptr_t Reader::pointedThrough(std::uintptr_t object, std::string_view path, char separator) const
{
    for (const std::string& field : partsOf(path, separator))
        object = pointedBy(object, field);
    return object;
}

std::uintptr_t Reader::viewportWorld() const
{
    if (!engine_ || !itemOf(engine_))
        engine_ = firstOfClass("GameEngine", [&](std::uintptr_t candidate) { return !isDefault(candidate); });
    return pointedBy(pointedBy(engine_, "GameViewport"), "World");
}

std::optional<Reader> attach(const Read& read, std::uintptr_t imageBase)
{
    // PE headers: e_lfanew, then the section table after the optional header.
    std::uint32_t lfanew = 0;
    std::uint16_t sections = 0, optionalSize = 0;
    if (!read(imageBase + 0x3C, &lfanew, 4) || !read(imageBase + lfanew + 6, &sections, 2)
        || !read(imageBase + lfanew + 20, &optionalSize, 2))
        return std::nullopt;
    std::uintptr_t names = 0;
    ObjectArray objects;
    for (std::uint16_t i = 0; i < sections; ++i) {
        char header[40] = {};
        if (!read(imageBase + lfanew + 24 + optionalSize + i * 40u, header, sizeof(header)))
            return std::nullopt;
        // Writable data that is not code, whatever its name: a protected executable renames .data (.xpdata...).
        std::uint32_t size = 0, rva = 0, characteristics = 0;
        std::memcpy(&size, header + 8, 4);
        std::memcpy(&rva, header + 12, 4);
        std::memcpy(&characteristics, header + 36, 4);
        constexpr std::uint32_t kWrite = 0x80000000, kExecute = 0x20000000;
        if (!(characteristics & kWrite) || (characteristics & kExecute))
            continue;
        const std::uintptr_t begin = imageBase + rva;
        names = names ? names : findNamePool(read, begin, begin + size);
        objects = objects.chunks ? objects : findObjectArray(read, begin, begin + size);
    }
    if (!names || !objects.chunks)
        return std::nullopt;
    return Reader(read, names, objects);
}

} // namespace xm::unreal
