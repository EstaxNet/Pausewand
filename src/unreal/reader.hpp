// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Reads Unreal Engine 5 reflection from memory: object names, classes, their fields and offsets.
// Memory goes through a read function: in a game it reads the process, in tests a fake memory.
// Checked on Unreal 5.5 (an open-world RPG). The few layout offsets that vary between versions
// are found by trial on the first class read, not hard-coded.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xm::unreal {

using Read = std::function<bool(std::uintptr_t address, void* out, std::size_t size)>;

struct Field {
    std::int32_t offset;
    std::string type; // "FloatProperty", "StructProperty"...
    std::string name;
    std::int32_t size = 0;    // FProperty::ElementSize
    std::uint64_t flags = 0;  // FProperty::PropertyFlags (parameters: kParm, kOutParm, kReturnParm)
    std::uintptr_t structure = 0; // StructProperty: the structure it holds (its fields: fields(structure)), 0 if unknown
    std::uintptr_t enumeration = 0; // EnumProperty, or a ByteProperty of an enum: its UEnum (enumNames), 0 if none
    std::string elementType;        // ArrayProperty: its elements' property type ("NameProperty"), empty if unknown;
                                    // MapProperty: its values'
    std::int32_t elementSize = 0;   // ArrayProperty: an element's size; MapProperty: a value's
    std::uintptr_t elementStructure = 0; // ArrayProperty or MapProperty: the structure its elements (values) are, 0 if none
    // MapProperty: its keys' type and size, where a value sits in an element (after its key), and an element's whole
    // size (the pair and the set's links), from the map's layout (FMapProperty's, as from Unreal 4.25 on); 0 when they do
    // not hold together.
    std::string keyType;
    std::int32_t keySize = 0, valueOffset = 0, mapStride = 0;
    // BoolProperty: its byte from offset and its bits there (0xFF a whole bool, one bit in a bit field); mask 0 if unread
    std::int32_t boolByte = 0;
    std::uint8_t boolMask = 0;
};

// FProperty::PropertyFlags of function parameters.
constexpr std::uint64_t kParm = 0x80;
constexpr std::uint64_t kOutParm = 0x100;
constexpr std::uint64_t kReturnParm = 0x400;

// How deep a class hierarchy is followed (UObject is about ten levels up): a class read wrongly, or pointing to itself,
// would otherwise be followed forever.
constexpr int kMaxClassDepth = 64;

// UObjectBase::InternalIndex, after the vtable and the object flags: the object's place in the object table. A new
// object made at a freed one's address gets another index, so the pair tells "the same object" apart.
constexpr std::size_t kInternalIndex = 0x0C;

// An object's InternalIndex, its place in the engine's table; -1 when it cannot be read. Kept with an object's address, it
// tells it from another made there since. `read`: as Read is.
template <typename ReadAt>
std::int32_t indexOf(const ReadAt& read, std::uintptr_t object)
{
    std::int32_t index = -1;
    return object && read(object + kInternalIndex, &index, sizeof index) ? index : -1;
}
// UObjectBase::OuterPrivate: the object it was made in.
constexpr std::size_t kOuter = 0x20;

// FGameplayAttributeData (the Gameplay Ability System's attribute): a vtable, then two floats.
constexpr std::uintptr_t kAttributeBaseValue = 8;
constexpr std::uintptr_t kAttributeCurrentValue = 12;

// FNamePool: a lock, the current block and cursor, then the block pointers; block 0 starts with "None".
// Searched in [begin, end), typically the executable's .data section. 0 if not found.
std::uintptr_t findNamePool(const Read& read, std::uintptr_t begin, std::uintptr_t end);
// FUObjectArray's object table: where its chunk table and element count are, and where each item (FUObjectItem) keeps
// the object and its internal flags. Engines built by a studio may order these fields otherwise.
struct ObjectArray {
    std::uintptr_t chunks = 0; // the field holding the chunk table's address; 0: not found
    std::uintptr_t count = 0;  // the field holding the number of elements
    std::size_t stride = 24;   // bytes per item
    std::size_t object = 0;    // the object's place in an item
    std::size_t flags = 8;     // the internal flags' place in an item (EInternalObjectFlags, RootSet is 1 << 30)
};
// Recognized by consistent counts and by its first two objects holding indexes 0 and 1.
ObjectArray findObjectArray(const Read& read, std::uintptr_t begin, std::uintptr_t end);

// Blueprint bytecode's opcodes (Unreal's EExprToken) that the readers of constants look for.
inline constexpr std::uint8_t kExEndFunctionParms = 0x16; // the end of a call's arguments
inline constexpr std::uint8_t kExLet = 0x0F;              // a variable set: its property, the variable, the value
inline constexpr std::uint8_t kExLetBool = 0x14;          // a bool variable set: the variable, the value
inline constexpr std::uint8_t kExVirtualFunction = 0x1B;  // a call by the function's name (its FName, as below), then its arguments
inline constexpr std::uint8_t kExLocalVirtualFunction = 0x45; // the same, on the object itself
inline constexpr std::uint8_t kExIntConst = 0x1D;         // an int constant, its 4 bytes after it
inline constexpr std::uint8_t kExFloatConst = 0x1E;       // a float constant, its 4 bytes after it
inline constexpr std::uint8_t kExStringConst = 0x1F;      // an ANSI string constant, its characters then a 0
inline constexpr std::uint8_t kExNameConst = 0x21;        // a name constant, its 12 bytes after it (kExNameBytes)
inline constexpr std::uint8_t kExTrue = 0x27;             // the constant true
inline constexpr std::uint8_t kExFalse = 0x28;            // the constant false
inline constexpr std::size_t kExOpcodeBytes = 1;          // an opcode's own size, before what it carries
inline constexpr std::size_t kExNumberBytes = 4;          // what an int or a float constant carries
inline constexpr std::size_t kExNameBytes = 12;           // a name there: its index, its index shown, its number (4 bytes each)
inline constexpr bool isBoolConstant(std::uint8_t opcode) { return opcode == kExTrue || opcode == kExFalse; }
inline constexpr bool isNumberConstant(std::uint8_t opcode) { return opcode == kExIntConst || opcode == kExFloatConst; }
// What a number's or a name's constant carries after its opcode; 0 for any other (a bool is its opcode itself).
inline constexpr std::size_t constantBytes(std::uint8_t opcode)
{
    return isNumberConstant(opcode) ? kExNumberBytes : opcode == kExNameConst ? kExNameBytes : 0;
}

// In blueprint bytecode, the bool constant (0x27 true, 0x28 false) passed as a call's argument that `following` other
// arguments follow, the call's arguments starting at `start` (right after the called function's pointer): its index in
// `script`, or none. Found by its place before the end of the arguments: those after it must be constants or variables
// whose size is known, then the end mark (0x16); the arguments before it are not read.
std::optional<std::size_t> boolArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following);
// The same for a number's constant, by its opcode (kExFloatConst, kExIntConst; its 4 bytes follow): the opcode's index.
std::optional<std::size_t> numberArgument(const std::vector<std::uint8_t>& script, std::size_t start, int following, std::uint8_t opcode);
// The arguments' start of each call by name to the function `name` (its FName: the index, then the number).
std::vector<std::size_t> callsByName(const std::vector<std::uint8_t>& script, std::pair<std::uint32_t, std::uint32_t> name);

// Which way a key of a 2D move action goes, by its mapping's modifiers. An axis swizzle puts the key on the second axis, a
// negate reverses it. Most games have forward on that second axis (the engine's template); some, on the first.
enum class Way { Forward, Back, Left, Right };
inline constexpr Way wayOf(bool swizzled, bool negated, bool forwardFirst)
{
    if (swizzled != forwardFirst)
        return negated ? Way::Back : Way::Forward;
    return negated ? Way::Left : Way::Right;
}

// The axis of an input action for one of them alone ("IA_MoveForward", "IA_MoveRight"; lowered); none for any other action.
enum class MoveAxis { Forward, Side };
inline constexpr std::optional<MoveAxis> moveAxisOf(std::string_view action)
{
    if (action.ends_with("moveforward"))
        return MoveAxis::Forward;
    if (action.ends_with("moveright") || action.ends_with("movesideways"))
        return MoveAxis::Side;
    return std::nullopt;
}

// A variable given a constant (a float, an int, a name, a bool): its property's address, and the index of the constant's
// opcode.
struct LetConstant {
    std::uintptr_t property = 0;
    std::size_t constant = 0;
};
std::vector<LetConstant> letConstants(const std::vector<std::uint8_t>& script);

class Reader {
public:
    Reader(Read read, std::uintptr_t namePool, const ObjectArray& objects);

    std::string name(std::uint32_t index) const; // "" if unreadable
    // Every name of the engine's table, in the order it made them: its index and text (UTF-8). Stops when `each`
    // returns false. The blocks are read whole, one at a time: a creator tool's search, not a per-frame call.
    void forEachName(const std::function<bool(std::uint32_t index, const std::string& text)>& each) const;
    // An FName in full: its text, then "_n-1" for a number n > 0 ("Arrow_2" is "Arrow" numbered 3).
    std::string name(std::uint32_t index, std::uint32_t number) const;
    std::size_t objectCount() const;
    std::uintptr_t object(std::size_t index) const; // 0 if empty or unreadable
    // The objects of the table from index `from`, a few hundred at most, in one read (0: an empty entry): a walk of the
    // table one object at a time takes seconds in a large game. Empty past its end.
    std::vector<std::uintptr_t> objectsFrom(std::size_t from) const;
    // The first object of the table `is` takes, or 0: a walk of the whole table when there is none.
    template <class Is>
    std::uintptr_t firstObject(Is is) const
    {
        std::size_t from = 0;
        for (std::vector<std::uintptr_t> some; !(some = objectsFrom(from)).empty(); from += some.size())
            for (const std::uintptr_t candidate : some)
                if (candidate && is(candidate))
                    return candidate;
        return 0;
    }
    // Every object of the table, given to `each`.
    template <class Each>
    void eachObject(Each each) const
    {
        firstObject([&](std::uintptr_t object) { each(object); return false; });
    }
    // The first of a class and its parents `is` takes, or 0. The walk is bounded: a damaged chain, or one pointing to
    // itself, would hold the thread for ever.
    template <class Is>
    std::uintptr_t firstOfChain(std::uintptr_t structure, Is is) const
    {
        for (int depth = 0; structure && depth < kMaxClassDepth; ++depth, structure = superOf(structure))
            if (is(structure))
                return structure;
        return 0;
    }
    // The first field `is` takes, a class's own before its parents'; none without one.
    template <class Is>
    std::optional<Field> fieldWhere(std::uintptr_t structure, Is is) const
    {
        std::optional<Field> found;
        firstOfChain(structure, [&](std::uintptr_t declaring) {
            for (Field& field : fields(declaring))
                if (is(field)) {
                    found = std::move(field);
                    return true;
                }
            return false;
        });
        return found;
    }
    // isA(object, className) for a walk's many objects: each class is asked for once (comparing every object's chain of
    // classes by name took 13 s in a large game).
    auto ofClass(std::string className) const
    {
        return [this, className = std::move(className), known = std::unordered_map<std::uintptr_t, bool>{}](std::uintptr_t object) mutable {
            const auto [kind, added] = known.try_emplace(classOf(object));
            if (added)
                kind->second = isA(object, className);
            return kind->second;
        };
    }
    // The first object of class `className`, or of a subclass, `is` takes, or 0.
    template <class Is>
    std::uintptr_t firstOfClass(std::string_view className, Is is) const
    {
        return firstObject([&, of = ofClass(std::string(className))](std::uintptr_t candidate) mutable { return of(candidate) && is(candidate); });
    }
    // The first live instance of a class, or its default object when there is none (a function library), or 0. A template
    // (a Blueprint's component archetype, "..._GEN_VARIABLE", whose Outer is a class) is not a live instance either: it
    // comes first in the table, and a call on it changes nothing in the game (seen with an RPG's gold). `meanwhile`:
    // called before each object, for a thread with something else to keep up.
    std::uintptr_t firstInstance(const std::string& className, const std::function<void()>& meanwhile = {}) const;
    // The object's entry in the object table (FUObjectItem), or 0: an object not in the table is not alive.
    std::uintptr_t itemOf(std::uintptr_t object) const;
    // Where the object's internal flags are in its entry, or 0.
    std::uintptr_t flagsOf(std::uintptr_t object) const;
    std::uintptr_t classOf(std::uintptr_t object) const;
    std::uintptr_t outerOf(std::uintptr_t object) const;
    std::string nameOf(std::uintptr_t object) const;
    std::pair<std::uint32_t, std::uint32_t> rawNameOf(std::uintptr_t object) const; // its FName: the index, then the number
    std::string propertyName(std::uintptr_t property) const; // a property's, without its number ("Speed" for Speed_2)
    std::uintptr_t superOf(std::uintptr_t structure) const;
    // True if the class of `object`, or one of its parents, is named `className`.
    bool isA(std::uintptr_t object, std::string_view className) const;
    // True if the object is a class: native, or generated by a blueprint.
    bool isClass(std::uintptr_t object) const;
    // True if the object is a class's default object, what the engine makes the others from: not one of the game's.
    bool isDefault(std::uintptr_t object) const;
    // Whether that controller still plays that character: both still in the object table too, a freed controller's memory
    // may still name the old one.
    bool stillPlays(std::uintptr_t controller, std::uintptr_t pawn) const;
    // A class's default object (a function library's, to call its static functions on), found by its name; 0 if none.
    std::uintptr_t defaultObject(std::string_view className) const;
    // First class named `className`, or 0.
    std::uintptr_t findClass(std::string_view className) const;
    // Fields declared by this class only (not its parents), in declaration order.
    std::vector<Field> fields(std::uintptr_t structure) const;
    // A function's return value among its parameters, of that type if one is asked; none when it returns no such thing.
    std::optional<Field> returnField(std::uintptr_t function, std::string_view type = {}) const;
    // A structure (ScriptStruct) by name, or 0; and the size of a structure or class (UStruct::PropertiesSize).
    std::uintptr_t findStruct(std::string_view structName) const;
    std::int32_t structSize(std::uintptr_t structure) const;
    // An enum's values and names, without the enum's prefix ("EItemTypes::Book": "Book"); empty if unreadable.
    std::vector<std::pair<std::int64_t, std::string>> enumNames(std::uintptr_t enumeration) const;
    // A blueprint function's bytecode (UStruct::Script, after PropertiesSize and MinAlignment); empty for a native one.
    std::vector<std::uint8_t> script(std::uintptr_t function) const;
    // Where that bytecode lies (UStruct::Script's data), to change it in place; 0 if none.
    std::uintptr_t scriptAddress(std::uintptr_t function) const;
    // UFunctions declared by this class only. A UFunction is a structure: fields() gives its parameters.
    std::vector<std::uintptr_t> functions(std::uintptr_t structure) const;
    // A UFunction of the class or of its parents, by name; 0 if absent.
    std::uintptr_t findFunction(std::uintptr_t structure, std::string_view name) const;
    // Offset of a field, searched in the class and its parents; -1 if absent.
    std::int32_t offsetOf(std::uintptr_t structure, std::string_view field) const;
    // First PlayerController that has a pawn; 0 if there is none (no game loaded).
    std::uintptr_t playerController() const;
    // The controller's Pawn field: one read, to check cheaply that the player has not changed.
    std::uintptr_t pawnOf(std::uintptr_t controller) const;
    // Pawn of the first PlayerController: the same path on every Unreal game. 0 if none.
    std::uintptr_t playerPawn() const;
    // First live object of class `className` (or a subclass) whose Outer is `outer`; 0 if none.
    std::uintptr_t ownedBy(std::uintptr_t outer, std::string_view className) const;
    // "Field/Field/Class": follows each object field from `start`, then takes the object of that class
    // owned by the last one. `parent` receives that last object. 0 if a step fails.
    std::uintptr_t follow(std::uintptr_t start, std::string_view path, std::uintptr_t* parent = nullptr) const;
    // The object `object`'s field of that name points to (an object field, by reflection); 0 if none or unreadable.
    std::uintptr_t pointedBy(std::uintptr_t object, std::string_view field) const;
    // The object a path of such fields leads to from `object` ("Stub/Owner" cut at '/'); 0 if one is missing or null.
    std::uintptr_t pointedThrough(std::uintptr_t object, std::string_view path, char separator) const;
    // The world the engine's game viewport shows (GameEngine, its GameViewport, its World): the title screen's map, a
    // save's, a new one after a travel. The engine looked for once; 0 before it is made.
    std::uintptr_t viewportWorld() const;

private:
    template <class T>
    T get(std::uintptr_t address) const
    {
        T value{};
        return read_(address, &value, sizeof(value)) ? value : T{};
    }
    std::uintptr_t itemAt(std::size_t index) const; // an index's item in the object table; 0 without its chunk
    // nameOf(object) == text, its text read only when its length is the right one.
    bool isNamed(std::uintptr_t object, std::string_view text) const;
    void findFieldLayout(std::uintptr_t structure) const;
    void findSizeOffset() const;
    void ensureLayout(std::uintptr_t structure) const;

    Read read_;
    std::uintptr_t names_;
    ObjectArray objects_;
    // UStruct::ChildProperties and FField::NamePrivate, found by trial (see findFieldLayout).
    mutable std::size_t childProperties_ = 0;
    mutable std::size_t fieldName_ = 0;
    mutable std::size_t fieldNext_ = 0; // FField::Next
    mutable std::size_t fieldTypeName_ = 0; // FFieldClass::Name
    mutable std::size_t propertiesSize_ = 8; // UStruct::PropertiesSize after ChildProperties; the script 8 further
    mutable bool triedActor_ = false;
    mutable std::int32_t pawnOffset_ = -1; // the Pawn field of the player controller's class, -1 until found
    mutable std::uintptr_t engine_ = 0;    // the GameEngine object, 0 until found (viewportWorld); one Reader per thread
};

// Finds the name pool and the object array in the writable data sections of the executable loaded at `imageBase`.
// nullopt if this is not an Unreal 5 game.
std::optional<Reader> attach(const Read& read, std::uintptr_t imageBase);

} // namespace xm::unreal
