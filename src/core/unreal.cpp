#include "core/unreal.hpp"

#include <algorithm>
#include <cstring>

namespace xm::unreal {
namespace {

// UObjectBase (its InternalIndex, kInternalIndex, is in the header)
constexpr std::size_t kClass = 0x10;
constexpr std::size_t kName = 0x18;
constexpr std::size_t kOuter = 0x20;
// FUObjectArray::ObjObjects
constexpr std::size_t kChunks = 0x10;
constexpr std::size_t kNumElements = 0x24;
constexpr std::size_t kNumChunks = 0x2C;
constexpr std::size_t kChunkSize = 65536;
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
        if (!plausiblePointer(block) || currentBlock >= 8192 || cursor > 0x40000 || (best && currentBlock < bestBlocks))
            continue;
        bool blocks = k + (currentBlock + 2) * 8 <= bytes.size();
        for (std::uint32_t i = 1; blocks && i <= currentBlock; ++i)
            blocks = plausiblePointer(at<std::uint64_t>(bytes, k + i * 8));
        if (!blocks || at<std::uint64_t>(bytes, k + (currentBlock + 1) * 8) != 0)
            continue;
        char entry[6] = {};
        std::uint16_t header = 0;
        if (read(block, entry, sizeof(entry)) && (std::memcpy(&header, entry, 2), header >> 6) == 4
            && std::memcmp(entry + 2, "None", 4) == 0 && (!best || currentBlock > bestBlocks)) {
            best = begin + k - kBlocks;
            bestBlocks = currentBlock;
        }
    }
    return best;
}

std::uintptr_t findObjectArray(const Read& read, std::uintptr_t begin, std::uintptr_t end)
{
    const auto bytes = readRange(read, begin, end);
    for (std::size_t k = 0; k + 0x30 <= bytes.size(); k += 8) {
        const auto chunks = at<std::uint64_t>(bytes, k + kChunks);
        const auto maxElements = at<std::int32_t>(bytes, k + 0x20);
        const auto count = at<std::int32_t>(bytes, k + kNumElements);
        const auto maxChunks = at<std::int32_t>(bytes, k + 0x28);
        const auto numChunks = at<std::int32_t>(bytes, k + kNumChunks);
        if (!plausiblePointer(chunks) || count < 2 || count > maxElements || maxChunks > 4096
            || numChunks > maxChunks || numChunks != static_cast<std::int32_t>((count + kChunkSize - 1) / kChunkSize))
            continue;
        std::uint64_t chunk = 0;
        if (!read(chunks, &chunk, 8) || !plausiblePointer(chunk))
            continue;
        for (const std::size_t stride : {16, 24}) {
            std::uint64_t first = 0, second = 0;
            std::int32_t index0 = -1, index1 = -1;
            if (read(chunk, &first, 8) && read(chunk + stride, &second, 8) && plausiblePointer(first)
                && plausiblePointer(second) && read(first + kInternalIndex, &index0, 4)
                && read(second + kInternalIndex, &index1, 4) && index0 == 0 && index1 == 1)
                return begin + k;
        }
    }
    return 0;
}

Reader::Reader(Read read, std::uintptr_t namePool, std::uintptr_t objectArray)
    : read_(std::move(read)), names_(namePool), objects_(objectArray)
{
    const auto chunk = get<std::uint64_t>(get<std::uint64_t>(objects_ + kChunks));
    for (const std::size_t stride : {16, 24})
        if (get<std::int32_t>(get<std::uint64_t>(chunk + stride) + kInternalIndex) == 1)
            itemStride_ = stride;
}

std::string Reader::name(std::uint32_t index) const
{
    const auto block = get<std::uint64_t>(names_ + kBlocks + (index >> 16) * 8);
    if (!block)
        return {};
    const std::uintptr_t entry = block + (index & 0xFFFF) * 2;
    const auto header = get<std::uint16_t>(entry);
    const std::size_t length = header >> 6;
    if (length == 0 || length > 1024)
        return {};
    if (!(header & 1)) {
        std::string text(length, '\0');
        return read_(entry + 2, text.data(), length) ? text : std::string{};
    }
    // shortcut: wide names keep only their low byte, enough for the ASCII names of code; decode UTF-16 if a game needs it.
    std::u16string wide(length, u'\0');
    if (!read_(entry + 2, wide.data(), length * 2))
        return {};
    std::string text;
    for (const char16_t c : wide)
        text += c < 0x80 ? static_cast<char>(c) : '?';
    return text;
}

std::size_t Reader::objectCount() const
{
    return static_cast<std::size_t>(std::max(get<std::int32_t>(objects_ + kNumElements), 0));
}

std::uintptr_t Reader::object(std::size_t index) const
{
    const auto chunk = get<std::uint64_t>(get<std::uint64_t>(objects_ + kChunks) + index / kChunkSize * 8);
    return chunk ? get<std::uint64_t>(chunk + index % kChunkSize * itemStride_) : 0;
}

std::uintptr_t Reader::itemOf(std::uintptr_t object) const
{
    const auto index = object ? get<std::int32_t>(object + kInternalIndex) : -1;
    if (index < 0 || static_cast<std::size_t>(index) >= objectCount())
        return 0;
    const auto chunk = get<std::uint64_t>(get<std::uint64_t>(objects_ + kChunks) + static_cast<std::size_t>(index) / kChunkSize * 8);
    const std::uintptr_t item = chunk ? chunk + static_cast<std::size_t>(index) % kChunkSize * itemStride_ : 0;
    return item && get<std::uint64_t>(item) == object ? item : 0;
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

void Reader::findFieldLayout(std::uintptr_t structure) const
{
    // A field is a property: its class (FField::ClassPrivate at 8) named "...Property", its name readable.
    const auto isField = [this](std::uintptr_t field, std::size_t nameOffset) {
        const auto fieldClass = plausiblePointer(field) ? get<std::uint64_t>(field + 8) : 0;
        const std::string type = fieldClass ? name(get<std::uint32_t>(fieldClass)) : std::string{};
        const std::string fieldName = type.ends_with("Property") ? name(get<std::uint32_t>(field + nameOffset)) : std::string{};
        // No space: a looser test let a wrong layout pass at a menu (buttons' texts and fields then not found).
        return !fieldName.empty() && std::ranges::all_of(fieldName, [](char c) { return c > 0x20 && c < 0x7F; });
    };
    for (std::size_t child = 0x30; child < 0x80; child += 8) {
        const auto first = get<std::uint64_t>(structure + child);
        for (const std::size_t nameOffset : {0x20, 0x28, 0x30}) {
            // The whole chain must hold (each field's Next right before its name), not only the first field: a word
            // read at the wrong offset can pass for one field by chance, and the layout is kept for the session.
            bool holds = isField(first, nameOffset);
            int count = 0;
            for (std::uintptr_t field = first; holds && field && count < 512; ++count) {
                field = get<std::uint64_t>(field + nameOffset - 8);
                holds = !field || isField(field, nameOffset);
            }
            if (holds) {
                childProperties_ = child;
                fieldName_ = nameOffset;
                return;
            }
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
    std::uintptr_t structure = classOf(object);
    for (int depth = 0; structure && depth < kMaxClassDepth; ++depth, structure = superOf(structure))
        if (nameOf(structure) == className)
            return true;
    return false;
}

bool Reader::isClass(std::uintptr_t object) const
{
    // Class, BlueprintGeneratedClass, WidgetBlueprintGeneratedClass...
    return nameOf(classOf(object)).ends_with("Class");
}

std::uintptr_t Reader::findClass(std::string_view className) const
{
    for (std::size_t i = 0, count = objectCount(); i < count; ++i) {
        const std::uintptr_t candidate = object(i);
        if (candidate && nameOf(candidate) == className && isClass(candidate))
            return candidate;
    }
    return 0;
}

std::vector<Field> Reader::fields(std::uintptr_t structure) const
{
    ensureLayout(structure);
    std::vector<Field> out;
    if (!fieldName_ || !structure)
        return out;
    // FField: ClassPrivate at 8, Next right before NamePrivate; FProperty::Offset_Internal 0x24 after the name.
    auto field = get<std::uint64_t>(structure + childProperties_);
    for (int guard = 0; field && guard < 4096; ++guard) {
        // After the name (8): FlagsPrivate (4, padded to 8), then FProperty: ArrayDim (+0x10), ElementSize (+0x14),
        // PropertyFlags (+0x18), RepIndex and replication condition, Offset_Internal (+0x24).
        out.push_back({get<std::int32_t>(field + fieldName_ + 0x24), name(get<std::uint32_t>(get<std::uint64_t>(field + 8))),
                       name(get<std::uint32_t>(field + fieldName_)), get<std::int32_t>(field + fieldName_ + 0x14),
                       get<std::uint64_t>(field + fieldName_ + 0x18)});
        // FStructProperty::Struct, after FProperty's RepNotifyFunc (+0x28) and its four link pointers; kept only if it
        // is a structure indeed.
        if (out.back().type == "StructProperty")
            if (const auto inner = get<std::uint64_t>(field + fieldName_ + 0x50); inner && nameOf(classOf(inner)).ends_with("Struct"))
                out.back().structure = inner;
        field = get<std::uint64_t>(field + fieldName_ - 8);
    }
    return out;
}

std::uintptr_t Reader::findStruct(std::string_view structName) const
{
    for (std::size_t i = 0, count = objectCount(); i < count; ++i) {
        const std::uintptr_t candidate = object(i);
        if (candidate && nameOf(candidate) == structName && nameOf(classOf(candidate)) == "ScriptStruct")
            return candidate;
    }
    return 0;
}

std::int32_t Reader::structSize(std::uintptr_t structure) const
{
    ensureLayout(structure);
    // UStruct: ChildProperties, then PropertiesSize.
    return fieldName_ && structure ? get<std::int32_t>(structure + childProperties_ + 8) : 0;
}

std::uintptr_t Reader::scriptAddress(std::uintptr_t function) const
{
    ensureLayout(function);
    return fieldName_ && function ? get<std::uintptr_t>(function + childProperties_ + 0x10) : 0;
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
    case 0x1D: case 0x1E: // int, float
        return 5;
    case 0x24: case 0x2C: // byte, int as a byte
        return 2;
    case 0x35: case 0x36: case 0x37: // int64, uint64, double
        return 9;
    case 0x17: case 0x25: case 0x26: case 0x27: case 0x28: case 0x2A: // self, 0, 1, true, false, no object
        return 1;
    default:
        return 0;
    }
}

} // namespace

std::optional<std::size_t> boolArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following)
{
    constexpr std::size_t kReach = 256; // a call's arguments, at most
    for (std::size_t at = start; at < script.size() && at < start + kReach; ++at) {
        if (script[at] != 0x27 && script[at] != 0x28)
            continue;
        std::size_t next = at + 1;
        int read = 0;
        for (std::size_t size = 0; read < following && (size = simpleExpression(script, next)) != 0; ++read)
            next += size;
        if (read == following && next < script.size() && script[next] == 0x16)
            return at;
    }
    return std::nullopt;
}

std::vector<std::uint8_t> Reader::script(std::uintptr_t function) const
{
    ensureLayout(function);
    if (!fieldName_ || !function)
        return {};
    const auto data = get<std::uintptr_t>(function + childProperties_ + 0x10);
    const auto count = get<std::int32_t>(function + childProperties_ + 0x18);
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
    for (int depth = 0; structure && depth < kMaxClassDepth; ++depth, structure = superOf(structure))
        for (const std::uintptr_t function : functions(structure))
            if (nameOf(function) == name)
                return function;
    return 0;
}

std::int32_t Reader::offsetOf(std::uintptr_t structure, std::string_view field) const
{
    for (int depth = 0; structure && depth < kMaxClassDepth; ++depth, structure = superOf(structure))
        for (const Field& candidate : fields(structure))
            if (candidate.name == field)
                return candidate.offset;
    return -1;
}

// The Pawn field is looked up from the controller's own class: a game may have another class named "Controller"
// (seen in an Unreal 4.27 Blueprint game), and findClass would take it. Only a success is kept.
std::uintptr_t Reader::pawnOf(std::uintptr_t controller) const
{
    if (pawnOffset_ < 0 && controller)
        pawnOffset_ = offsetOf(classOf(controller), "Pawn");
    return controller && pawnOffset_ >= 0 ? get<std::uint64_t>(controller + static_cast<std::uintptr_t>(pawnOffset_)) : 0;
}

std::uintptr_t Reader::playerController() const
{
    for (std::size_t i = 0, count = objectCount(); i < count; ++i) {
        const std::uintptr_t candidate = object(i);
        if (candidate && isA(candidate, "PlayerController") && !nameOf(candidate).starts_with("Default__") && pawnOf(candidate))
            return candidate;
    }
    return 0;
}

std::uintptr_t Reader::playerPawn() const
{
    return pawnOf(playerController());
}

std::uintptr_t Reader::ownedBy(std::uintptr_t outer, std::string_view className) const
{
    for (std::size_t i = 0, count = objectCount(); i < count && outer; ++i) {
        const std::uintptr_t candidate = object(i);
        if (candidate && outerOf(candidate) == outer && isA(candidate, className))
            return candidate;
    }
    return 0;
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

std::optional<Reader> attach(const Read& read, std::uintptr_t imageBase)
{
    // PE headers: e_lfanew, then the section table after the optional header.
    std::uint32_t lfanew = 0;
    std::uint16_t sections = 0, optionalSize = 0;
    if (!read(imageBase + 0x3C, &lfanew, 4) || !read(imageBase + lfanew + 6, &sections, 2)
        || !read(imageBase + lfanew + 20, &optionalSize, 2))
        return std::nullopt;
    std::uintptr_t names = 0, objects = 0;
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
        objects = objects ? objects : findObjectArray(read, begin, begin + size);
    }
    if (!names || !objects)
        return std::nullopt;
    return Reader(read, names, objects);
}

} // namespace xm::unreal
