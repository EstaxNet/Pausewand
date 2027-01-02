// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the module's parts read the same way on any object: its index in the object table, a field by name, a path of
// fields, an actor's place.

#include "unreal/manifest.hpp"
#include "unreal/reader.hpp"
#include "unreal/attachment.hpp"
#include "unreal/holder.hpp"
#include "../common/module.hpp"

#include <pausewand.h>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace objects {

// Unreal's unit is the centimetre; the menu's, as what the kits share, the metre.
inline constexpr double kCmPerMetre = 100;
constexpr double metres(double cm)
{
    return cm / kCmPerMetre;
}
constexpr std::array<double, 3> metres(const std::array<double, 3>& cm)
{
    return {metres(cm[0]), metres(cm[1]), metres(cm[2])};
}

// The module's object of a command's class: the class's own, one reached from it ("Class>Field"), or a path from the
// character.
using Finder = std::function<std::uintptr_t(const xm::unreal::Reader&, const std::string& objectClass, std::uintptr_t pawn)>;

// UObjectBase::InternalIndex, after the vtable and the object flags: an object freed and another made at its address
// has another. -1 if unreadable.
std::int32_t indexOf(const PwHost& host, std::uintptr_t object);

// Whether `object`, kept with its `index`, is still the same live object: in the object table, at the same index, and
// not destroyed (an actor destroyed stays in the table, marked, until the engine's collector runs).
bool alive(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::int32_t index);

// Whether `pawn` has been the character for 10 s. A character just made (a save loaded) has parts still being set up
// (its AI, the subsystems), and a game function called into one not ready yet crashed the game: what calls the game by
// itself (the overlay, show lines, unavailable lines) waits. Holder thread only.
bool settled(const PwHost& host, std::uintptr_t pawn);

// A class by name (Reader::findClass, a walk of the object table), kept per name and thread while it lives. 0 if none.
std::uintptr_t classNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name);

// An address in the game's executable, as loaded; without one, where it starts.
std::uintptr_t loadedAt(std::uint32_t address = 0);

// Whether a manifest's `word` is `name`: a blueprint's name may have spaces ("Item ID"), which a word cannot hold: a '_'
// there matches a space too.
bool spells(std::string_view word, std::string_view name);

// A field by name, in the structure or its parents; kept per structure and name, per thread (reading a class's fields
// is many reads).
std::optional<xm::unreal::Field> fieldOf(const xm::unreal::Reader& ue, std::uintptr_t structure, std::string_view name);

// Where `object` keeps a field the engine itself declares, 0 without one: of the classes that have one of that name, the
// furthest up. A game's class may give a field of its own the name of one above it ("Mesh"), which fieldOf finds first.
std::uintptr_t engineFieldAddress(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name);
// The object such a field holds; 0 without one.
std::uintptr_t engineObject(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const std::string& name);

// Where these offsets lead from `object`, each but the last a pointer followed (what the engine does not describe); 0 when
// a pointer leads nowhere.
std::uintptr_t addressThrough(const PwHost& host, std::uintptr_t object, const std::vector<std::int32_t>& offsets);
// The number (an int32 unless said) kept there.
template <typename Number = std::int32_t>
std::optional<Number> numberThrough(const PwHost& host, std::uintptr_t object, const std::vector<std::int32_t>& offsets)
{
    Number number{};
    const std::uintptr_t at = addressThrough(host, object, offsets);
    return at && host.read(at, &number, sizeof number) ? std::optional(number) : std::nullopt;
}

// The text of that number in the executable's table (a title kept out of reflection), "" if none.
std::string numberedName(const PwHost& host, std::int32_t number, const xm::NumberedText& text);

// Where each entry of a table out of reflection is, its header (data, count) at `header`; none when it reads as no table.
std::vector<std::uintptr_t> tableEntries(const PwHost& host, std::uintptr_t header, std::int32_t stride);

// Where the field is in each entry of these names of the object's table out of reflection; none for a name not there.
std::vector<std::uintptr_t> namedEntries(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const xm::RawField& field);

// Where a path of fields ("Interaction/State", "Config.Item") ends from `object`: the address of the last field; a
// field before a '/' holds an object, before a '.' a structure the next is in; the last may be a map's entry, by its
// byte or int key ("Stats/Stats[1]", a float); any may be an array's object by its place ("Presets[2]/Name"). Several paths, '|': the
// first the object has. 0 if a step is missing.
std::uintptr_t fieldAddress(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);
// The same, with the last field itself (its type, its size); none if a step is missing.
struct FieldAt {
    std::uintptr_t address;
    xm::unreal::Field field;
};
std::optional<FieldAt> fieldAt(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);

// The number a path of fields ends at: an attribute (its current value), a float, a double, else an int; none if unread.
std::optional<float> numberOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);
// The same, of a field already found.
std::optional<float> numberIn(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field);
// A bool field's value, its place given without the byte its bit is in; none if unread. Its whole byte when its bit was not
// read: not for one sharing its byte with others.
std::optional<bool> boolAt(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field);
// The same field given a value, its byte's other bits kept; false when it could not be (its bit not read, or the memory).
bool putBool(const PwHost& host, std::uintptr_t address, const xm::unreal::Field& field, bool value);

// A manifest's path of fields joined by dots ("Sets[].Items[].MostHeld"): its steps, in order.
std::vector<std::string> pathSteps(std::string_view path);
// One step of such a path: its field's name, and whether it goes into each value of a map ("Name{}") or each element of
// an array ("Name[]").
struct Step {
    std::string name;
    bool eachValue = false, eachElement = false;
};
Step stepOf(std::string_view text);

// The game's memory, through the host: a Reader's.
inline bool readGame(std::uintptr_t address, void* out, std::size_t size) { return xm::modules::g_host->read(address, out, size); }

// What the module gives the parts that call the game's functions: a line's object by its class, and an argument's word
// ("{pawn}", "object:<class>") as the call takes it.
struct Calls {
    std::function<std::uintptr_t(const xm::unreal::Reader&, const std::string& objectClass, std::uintptr_t pawn)> object;
    std::function<std::string(const xm::unreal::Reader&, const std::string& word, std::uintptr_t pawn)> argument;
};

// Where the elements of the TArray at `at` are, each `elementSize` bytes; none if unreadable or misread.
std::vector<std::uintptr_t> arrayElements(const PwHost& host, std::uintptr_t at, std::int32_t elementSize);
// Where the elements of the TMap at `at` are (each `stride` bytes: its key, then its value), removed ones skipped.
std::vector<std::uintptr_t> mapElements(const PwHost& host, std::uintptr_t at, std::int32_t stride);

// Where a step that is not its path's last leads, `field` being its own at `fieldAt`: `visit` called with the place of
// each structure (a map's value, an array's element, the one held) and, for a map's value, its element (else 0).
template <typename Visit>
void throughStep(const PwHost& host, const Step& step, const xm::unreal::Field& field, std::uintptr_t fieldAt, const Visit& visit)
{
    if (step.eachValue && field.type == "MapProperty" && field.elementStructure) {
        for (const std::uintptr_t element : mapElements(host, fieldAt, field.mapStride))
            visit(element + static_cast<std::uintptr_t>(field.valueOffset), field.elementStructure, element);
    } else if (step.eachElement && field.type == "ArrayProperty" && field.elementStructure) {
        for (const std::uintptr_t element : arrayElements(host, fieldAt, field.elementSize))
            visit(element, field.elementStructure, std::uintptr_t{0});
    } else if (!step.eachValue && !step.eachElement && field.type == "StructProperty" && field.structure) {
        visit(fieldAt, field.structure, std::uintptr_t{0});
    }
}

// The object a path of object fields ("AgentComponent/Agent", or its names one by one) leads to; 0 if a step is missing.
std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);
std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::span<const std::string> path);

// A class's default object (Default__<class>), kept per class and thread while it lives; 0 if none.
std::uintptr_t defaultOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t structure);
// That of the class of that name: what a function library is called on. 0 if none.
std::uintptr_t defaultNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name);

// A soft reference to an asset by its path ("/Game/UI/T_Loading.T_Loading", a class's "/Game/A/B.B_C"), as a
// TSoftObjectPtr or TSoftClassPtr parameter holds it: a weak pointer left empty, then the path the engine's
// KismetSystemLibrary.MakeSoftObjectPath (or MakeSoftClassPath) makes. Empty if it cannot. The holder's thread.
std::vector<std::uint8_t> softReference(const xm::unreal::Reader& ue, const PwHost& host, const std::string& path, bool isClass);
// Several, made in one pass of the game; none at all if it cannot.
std::vector<std::vector<std::uint8_t>> softReferences(const xm::unreal::Reader& ue, const PwHost& host, const std::vector<std::string>& paths,
                                                      bool isClass);
// The asset loaded through the engine, in the background: the calling thread waits for it (calls::loadSoft); 0 if not, and
// then not waited for again for a minute.
std::uintptr_t loadAsset(const xm::unreal::Reader& ue, const PwHost& host, const std::string& path, bool isClass);
// At a pass (one a second) that asked loadAsset for `loaded`: whether it is to be asked again at the next, the game maybe
// only busy; for two minutes, two more waits of loadAsset's. `passes` counts them.
inline bool comesLater(std::uintptr_t loaded, int& passes)
{
    constexpr int kPasses = 125;
    return !loaded && ++passes < kPasses;
}

// Objects' loads asked, nothing waited for, and what each points at now, 0 if not loaded (calls::askSoft, loadedSoft).
void askSoft(const xm::unreal::Reader& ue, const PwHost& host, std::span<const void* const> softs);
std::vector<std::uintptr_t> loadedSoft(const xm::unreal::Reader& ue, const PwHost& host, std::span<const void* const> softs);

// The tiles of a grid whose pictures to load first, from its fill: those on screen and a few rows after, by their index in
// the fill before; none at the page's opening (or with an older menu).
std::vector<std::size_t> shownTiles(const PwHost& host, PwPage* page);
inline constexpr std::size_t kShownTiles = 40; // at most: about what a page shows, and the rows after

// An FString's size: its data pointer, its count, its capacity.
inline constexpr std::size_t kFStringBytes = 16;

// The text of an FString (its 16 bytes at `fstring`, in our memory: its data pointer into the game's, its count with
// the final zero, its capacity) in UTF-8; "" when empty, unreadable, or longer than `most` characters.
std::string stringOf(const PwHost& host, const void* fstring, std::int32_t most);

// The text the engine's tables keep under that namespace and key, in the game's language; "" without one. None when the
// game did not take the question (paused, loading): to ask again, not to keep as no text.
std::optional<std::string> keyedText(const xm::unreal::Reader& ue, const PwHost& host, const std::string& space, const std::string& key);

// What an FText at `address` (in the game's memory) shows, in the game's language: KismetTextLibrary.Conv_TextToString
// reads it (a translated text keeps its string behind the engine's text tables). "" if it cannot. The holder's thread.
// shortcut: the FString returned is the game's allocation and is never freed (one per text read).
std::string textOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t address);

// The text a static function ("Class.Function", a string in, a string out) gives for `key`, in the game's language; ""
// when it cannot be called, or has none for it (it gives the key back, in brackets).
std::string textBy(const xm::unreal::Reader& ue, const PwHost& host, const std::string& function, const std::string& key);

// What a text kept as a localization key shows (a structure whose FStrings at `space` and `key` are its namespace and
// key, at `address` in the game's memory): KismetTextLibrary.FindTextInLocalizationTable finds it, textOf reads it.
// "" for a key the game lacks, or one not in ASCII. The holder's thread.
std::string keyedTextOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t address, std::int32_t space, std::int32_t key);

// The Direct3D texture under a texture object, through `offsets` (UTexture::Resource, its RHI texture, its native
// object: not reflected, they depend on the engine version, a manifest gives them); 0 if a step is missing (not made yet).
std::uintptr_t nativeOf(const PwHost& host, std::uintptr_t texture, std::span<const std::int32_t> offsets);

// A DataTable's row: its name (an FName's text, "Wolf_1" for a numbered one), where that FName is, and the row.
struct TableRow {
    std::string name;
    std::uintptr_t nameAt = 0;
    std::uintptr_t row = 0;
};

// A DataTable's rows, in the table's order. Its RowMap is not reflected: a TMap<FName, uint8*> right after RowStruct. shortcut: a RowMap with removed rows
// (holes in its sparse array) would give stale rows; cooked tables have none.
std::vector<TableRow> tableRows(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t table);

// A DataTable's row structure (its RowStruct), 0 if unread.
std::uintptr_t rowStructOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t table);

// Whether the array of names (TArray<FName>) at `at` holds `name` ("Wolf_1": an FName's number as its suffix).
bool namesHold(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t at, const std::string& name);

// Runs `pass` on `holder`'s thread every second for the module's life, one pass at most waiting (the holder keeps it
// through a load).
void everySecond(xm::unreal::Holder& holder, std::function<void(const xm::unreal::Reader& ue, std::uintptr_t pawn)> pass);

// A walk of the whole object table lets the held values be written every this many objects (Holder::holdMeanwhile).
constexpr std::size_t kHoldEvery = 4096;

// The character's controller, as the character says. Searched for (Reader::playerController) only when it says none: that
// search walks the whole object table, 2.5 s in a game of 370,000 objects, the holder's thread writing no held value
// meanwhile.
std::uintptr_t controllerOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t pawn);

// An actor's place: its RootComponent's RelativeLocation, doubles (UE5) or floats (UE4).
std::optional<std::array<double, 3>> placeOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor);
// Where an object is: its own place or, a component, that of the actor it belongs to; and which of the two.
struct Placed {
    std::uintptr_t actor;
    std::array<double, 3> at;
};
std::optional<Placed> placed(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object);
// Three numbers of the game, where they are kept: doubles (Unreal 5) or floats.
struct KeptThree {
    std::uintptr_t address = 0;
    bool doubles = true;
};
std::optional<std::array<double, 3>> threeAt(const PwHost& host, const KeptThree& kept);
// Where an actor's place in the world is kept, to be read again by threeAt; none when it is attached to something (a place
// in that thing's frame).
std::optional<KeptThree> placeKept(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor);
// How a component lies in its parent (in the world when it has none); none when it cannot be read.
std::optional<xm::unreal::Attachment> attachmentOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t component);

// `function` called on `object` with `args` (calls::fillParams' words), its parameters after the call in `params`. "" on
// success, else what failed. The holder's thread.
std::string callFilled(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function,
                       const std::vector<std::string>& args, std::vector<std::uint8_t>& params);
// What `function` answered, its bytes, from its parameters after the call; empty when it answers nothing.
std::vector<std::uint8_t> returned(const xm::unreal::Reader& ue, std::uintptr_t function, const std::vector<std::uint8_t>& params);
// callFilled without arguments, for a function whose answer is not read.
std::string callBare(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function);
// callFilled once per list of `argLists`, all in one pass of the game thread (one call each would wait for it each: seconds
// for a table); an exception stops the rest. `blocks`: each call's parameters after it.
std::string callForEach(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::uintptr_t function,
                        const std::vector<std::vector<std::string>>& argLists, std::vector<std::vector<std::uint8_t>>& blocks);

// Whether an object is what others are made from (a class's default object), not one of the world.
inline bool isDefault(const xm::unreal::Reader& ue, std::uintptr_t object)
{
    return ue.isDefault(object);
}

// Whether two places are within `cm` of each other.
inline bool within(const std::array<double, 3>& a, const std::array<double, 3>& b, double cm)
{
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz <= cm * cm;
}

// The game's memory read through `host`, as calls::fillParams takes it.
inline xm::unreal::Read gameRead(const PwHost* host)
{
    return [host](std::uintptr_t address, void* out, std::size_t size) { return host->read(address, out, size); };
}

} // namespace objects
