// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The manifest's each lines. While a switch is on, every object of the line's class (that class exactly) gets the
// line's call, again every 2 s: the objects that appear later too, and the ones the game set back meanwhile (an AI
// controller starting after the call). When it goes off, the objects still there get the call after "/". On the
// holder's thread, a few objects per request, so that the values it holds are never kept waiting: a call waits for
// the game thread. Meant for classes with few objects at a time (the AI perception of the characters around). A class
// with ">" ("Sky_C>DayTimeline") names one object instead, as a call line's: a sky's timeline, slowed to a stop.

#include "eaches.hpp"

#include "enemies.hpp"
#include "loot.hpp"
#include "objects.hpp"
#include "one_request.hpp"
#include "switch_groups.hpp"
#include "../common/factor_choice.hpp"
#include "../common/module.hpp"
#include "../common/page_rows.hpp"
#include "core/bytes.hpp"
#include "core/read_number.hpp"

#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <format>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace eaches {
namespace {

// Work per holder request: each call waits for the game thread, and the holder keeps values only between requests
// (40 objects at once kept a sprint's stamina from being held for a second).
constexpr auto kBudget = std::chrono::milliseconds(25);
constexpr auto kRescan = std::chrono::seconds(2);    // how often new objects are looked for while on
constexpr auto kRecheck = std::chrono::seconds(2);   // how often the objects already known are looked at again
// The same for a line acting near the character: an item 5 m away is passed in about 1.5 s at a sprint.
constexpr auto kRecheckNear = std::chrono::milliseconds(500);
constexpr auto kMissedAgain = std::chrono::seconds(10); // a ">" object not found, or whose call failed: looked for again
constexpr auto kSettle = std::chrono::seconds(5);    // after a load, before anything is done

using xm::modules::g_host;
using xm::modules::say;
objects::Finder g_object;
int g_taken = 0; // items auto loot took since the module started (the holder's thread only)
std::uintptr_t g_pawn = 0; // the player's character, as work last saw it (the holder's thread only): {pawn}

// The lines of one label, under its switch; they may name several classes (two kinds of bell), all found by one walk.
struct Group {
    std::string label;
    std::vector<xm::ManifestEach> lines;
    std::chrono::milliseconds recheck = kRecheck; // kRecheckNear when a line acts near the character
    bool* on = nullptr; // the switch, written by the menu; none for a choice
    int chosen = 0;  // a choice of amounts' instead, written by the menu: 0 the game's own, off
    bool multiplies = false;          // amounts that multiply (the first 1): `factor` instead
    xm::modules::FactorChoice factor;

    // The amount chosen, by its index among the line's or itself for a factor; none: the game's own.
    std::optional<float> option()
    {
        const float wanted = multiplies ? factor.factor() : static_cast<float>(std::atomic_ref(chosen).load());
        return wanted == (multiplies ? xm::modules::kOwnFactor : 0.0f) ? std::nullopt : std::optional(wanted);
    }
    bool isOn() { return looking || (loot ? autoloot::rules().on : option() || switchedOn(on)); }
    // The lines with loot=, under the Auto loot page. "Loot around me": one whole look at what is around, auto loot off too.
    bool loot = false;
    std::atomic<bool> asked = false;   // the button pressed: taken up by the next request
    std::atomic<bool> looking = false; // that look under way
    int taken = 0;                     // the items it took
    // The holder's thread only.
    std::optional<float> acted; // the option last acted with
    std::unordered_set<std::uintptr_t> applied;
    std::unordered_set<std::uintptr_t> counted; // of these, the items auto loot counted as taken
    std::deque<std::uintptr_t> pending;
    std::chrono::steady_clock::time_point scanned;
    std::vector<std::uintptr_t> lineClasses; // each line's class, as last looked for (0: not there): the walk compares addresses
    bool one = false;                        // its lines name one object (">"), not a class to walk
    bool owed = false; // ">": acted on before a load; what a command changed may outlive the world, so still to undo once off

    std::unordered_map<std::uintptr_t, std::uintptr_t> lineClassOf; // with a "Class+" line: an object's class, then the line's it derives from (0: none)
    bool derived = false;                    // one of its lines is "Class+"

    // Whether line i takes a class for its own: the object's `itself`, or with a "+" one it derives from.
    bool takes(std::size_t i, std::uintptr_t cls, bool itself) const { return lineClasses[i] == cls && (itself || lines[i].derived()); }
    // Whether line i acts on an object of that class.
    bool acts(std::size_t i, std::uintptr_t objectClass) const
    {
        if (one)
            return true;
        if (i >= lineClasses.size() || !lineClasses[i])
            return false;
        const auto parent = lineClassOf.find(objectClass);
        const std::uintptr_t named = parent != lineClassOf.end() ? parent->second : objectClass;
        return takes(i, named, named == objectClass);
    }
    // The first line acting on objects of that class (its `when` decides for them), or none.
    const xm::ManifestEach* lineFor(const xm::unreal::Reader& ue, std::uintptr_t objectClass)
    {
        if (derived && !lineClassOf.contains(objectClass))
            lineClassOf[objectClass] = lineClass(ue, objectClass);
        for (std::size_t i = 0; i < lines.size(); ++i)
            if (acts(i, objectClass))
                return &lines[i];
        return nullptr;
    }
    // The class of the lines an object of that class falls under: its own, else the closest it derives from that a
    // "Class+" line names; 0 without one.
    std::uintptr_t lineClass(const xm::unreal::Reader& ue, std::uintptr_t objectClass) const
    {
        return ue.firstOfChain(objectClass, [&](std::uintptr_t parent) {
            for (std::size_t i = 0; i < lineClasses.size(); ++i)
                if (takes(i, parent, parent == objectClass))
                    return true;
            return false;
        });
    }
    // ">": its object not found then, or a call failed (each look walks a table, the objects' or the names')
    std::chrono::steady_clock::time_point missedAt;
    std::chrono::steady_clock::time_point undoFailedAt; // off: a call that undoes failed then
    bool told = false;              // the count logged since it was switched on
    bool timed = false;             // a scan's duration logged once
    std::uintptr_t pawn = 0;        // the player's character at the last request: another one means a load
    std::int32_t pawnIndex = -1;    // its index in the object table: a load may make the new one at the old one's address
    std::chrono::steady_clock::time_point settled; // nothing done before then, after a load
    bool ready = false;                            // nor before the game knows the new character (enemies::knows)
    std::size_t scanAt = 0;          // where the walk of the object table goes on; 0: none under way
    std::chrono::milliseconds walked{}; // time spent on the walk under way
    // The objects the last whole walk found, and the one under way: looked at again every kRecheck without waiting for a
    // walk, which spans many requests (a flag the game clears, set again within seconds instead of 15 to 20).
    std::vector<std::uintptr_t> known, walkFound;
    std::chrono::steady_clock::time_point knownAt;
    // Read by the asking thread.
    std::atomic<bool> busy = false; // objects applied, to undo when off
    OneRequest request;
};
std::deque<Group> g_groups; // stable addresses: the switches point into it

// The function each line calls, found once per class (0 if the class lacks it).
std::unordered_map<std::string, std::uintptr_t> g_functions;

std::uintptr_t functionOf(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name)
{
    const std::uintptr_t structure = ue.classOf(object);
    // With its index: a class loaded again may take the address of the one freed.
    const std::string key = std::format("{:X}:{}/{}", structure, objects::indexOf(*g_host, structure), name);
    auto [found, fresh] = g_functions.try_emplace(key);
    if (fresh) {
        found->second = calls::findFunction(ue, structure, name);
        if (!found->second)
            say(std::format("each: {} has no function {}", ue.nameOf(structure), name));
    }
    return found->second;
}

// The value of type T at `at` (a parameter block's field, not aligned), as a number.
template <typename T>
double valueAt(const std::uint8_t* at)
{
    T value{};
    std::memcpy(&value, at, sizeof(value));
    return static_cast<double>(value);
}

// A function's answer read as a number, by its type; a bool, a byte, an enum or another type: its first byte (a flag).
double answerOf(const std::uint8_t* at, const std::string& type)
{
    if (type == "IntProperty") {
        return valueAt<std::int32_t>(at);
    }
    if (type == "Int64Property") {
        return valueAt<std::int64_t>(at);
    }
    if (type == "UInt32Property") {
        return valueAt<std::uint32_t>(at);
    }
    if (type == "FloatProperty") {
        return valueAt<float>(at);
    }
    if (type == "DoubleProperty") {
        return valueAt<double>(at);
    }
    return *at;
}

// Whether a condition's answer says to act: true (false after "unless"), or between its numbers for a count kept topped
// up. No answer read (NaN): a flag counts as false, a count never acts (it would add without end).
bool decides(const xm::ManifestEach::Condition& condition, double answer)
{
    const bool read = !std::isnan(answer);
    if (!condition.below)
        return (read && answer != 0) != condition.negated;
    const bool within = answer < *condition.below && (!condition.above || answer > *condition.above);
    return read && within != condition.negated;
}

// Calls `name` on the object; false if it could not (no such function, wrong arguments, an exception in the game),
// said in the log, once for the same failure (the work retries). `returned`, if given, receives the return value, or the
// first out parameter (a bool), as a number; left as it was when the function has neither.
bool callOn(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& label, const std::string& name,
            const std::vector<std::string>& args, double* returned = nullptr)
{
    const std::uintptr_t function = functionOf(ue, object, name);
    if (!function)
        return false;
    std::vector<std::uint8_t> params;
    const std::string failed = objects::callFilled(ue, *g_host, object, function, args, params);
    if (!failed.empty()) {
        static std::set<std::string> told; // the holder's thread only
        if (const auto [text, fresh] = told.insert(std::format("{}: {} on {}: {}", label, name, ue.nameOf(object), failed)); fresh)
            say(text->c_str());
        return false;
    }
    // The return value, else the first out parameter (Blueprint functions give their answer that way).
    if (returned) {
        auto answer = ue.returnField(function);
        if (!answer)
            for (const auto& p : ue.fields(function))
                if (p.flags & xm::unreal::kOutParm && p.type == "BoolProperty" && !answer)
                    answer = p;
        if (answer)
            *returned = answerOf(params.data() + answer->offset, answer->type);
    }
    return true;
}

// Where a path word starts and the steps it takes: "{pawn>...}" from the character, "{this>...}" from the object acted on.
struct PathWord {
    std::uintptr_t start = 0;
    std::vector<std::int32_t> steps;
};
std::optional<PathWord> pathWord(const std::string& word, std::uintptr_t object)
{
    if (auto steps = xm::pawnPath(word))
        return PathWord{g_pawn, std::move(*steps)};
    if (auto steps = xm::thisPath(word))
        return PathWord{object, std::move(*steps)};
    return std::nullopt;
}

// The whole number there; nullopt when a step is unread, or it is none (-1).
std::optional<std::int32_t> numberAt(const PathWord& path)
{
    const auto number = objects::numberThrough(*g_host, path.start, path.steps);
    return number != -1 ? number : std::nullopt;
}

// The line's arguments with "{pawn}" the player's character (its address, as calls read an object), "{pawn>...}" and
// "{this>...}" the numbers kept there; nullopt when one is none: no call to make.
std::optional<std::vector<std::string>> withNumbers(std::vector<std::string> args, std::uintptr_t object)
{
    for (std::string& arg : args)
        if (arg == xm::ManifestEach::kPawn)
            arg = std::format("{:X}", g_pawn);
        else if (const auto path = pathWord(arg, object)) {
            const auto number = numberAt(*path);
            if (!number)
                return std::nullopt;
            arg = std::to_string(*number);
        }
    return args;
}

// A tag line's call: the ability system library's AddLooseGameplayTags (on) or RemoveLooseGameplayTags (off), the
// object as its actor, on the library's default object. False if it could not, said in the log.
bool tagCall(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line, bool on)
{
    static const std::uintptr_t library = ue.findClass("AbilitySystemBlueprintLibrary");
    static const std::uintptr_t defaults = library ? objects::defaultOf(ue, *g_host, library) : 0;
    const char* name = on ? "AddLooseGameplayTags" : "RemoveLooseGameplayTags";
    const std::uintptr_t function = library ? ue.findFunction(library, name) : 0;
    std::vector<std::uint8_t> params;
    const std::string failed = !defaults || !function
                                   ? std::string("no AbilitySystemBlueprintLibrary.") + name
                                   : objects::callFilled(ue, *g_host, defaults, function, {std::format("{:X}", object), "tags:" + line.tags, "false"}, params);
    static std::set<std::string> told; // the lines whose failure was said: once each (retried every 2 s)
    if (!failed.empty() && told.insert(line.label).second)
        say(std::format("{}: {} on {}: {}", line.label, name, ue.nameOf(object), failed));
    return failed.empty();
}

// Whether the object's native bits say to act; none read (the thing emptied, or freed): no.
bool bitsWanted(const xm::ManifestEach::Condition& condition, std::uintptr_t object)
{
    const auto bits = xm::nativeBits(condition.asked);
    const auto number = bits ? objects::numberThrough(*g_host, object, bits->path) : std::nullopt;
    return number && ((*number & bits->mask) != 0) != condition.negated;
}

// A call of the game's native code, made on the game thread by runNative.
struct NativeCall {
    const xm::ManifestEach& line;
    const std::vector<std::string>& args;
    std::uintptr_t object;
    std::uint32_t item = 0; // {item}
};

// The words as the machine passes them, in order, zeros after; false when one is none: no call to make. `out`: what an
// "out" word points to.
bool nativeWords(const NativeCall& call, std::uint64_t (&words)[xm::ManifestEach::kMostNative], std::uint64_t& out)
{
    std::size_t at = 0;
    for (const std::string& arg : call.args) {
        std::uint64_t& word = words[at++];
        if (const auto path = pathWord(arg, call.object)) {
            const auto number = numberAt(*path);
            if (!number)
                return false;
            word = static_cast<std::uint32_t>(*number);
        } else if (const auto address = xm::exeAddress(arg)) {
            if (!g_host->read(objects::loadedAt(*address), &word, sizeof word) || !word)
                return false;
        } else if (arg == xm::ManifestEach::kOut) {
            word = reinterpret_cast<std::uint64_t>(&out);
        } else if (arg == xm::ManifestEach::kPawn) {
            word = g_pawn;
        } else if (arg == xm::ManifestEach::kItem) {
            word = call.item;
        } else if (arg == "true") {
            word = 1;
        } else if (std::int64_t number = 0; xm::readNumber(arg, number)) { // "false": the zero already there
            word = static_cast<std::uint64_t>(number);
        }
    }
    return true;
}

// On the game thread: what the call names read there, the game's code changing none of it meanwhile (an item picked up by
// its key since the object was looked at). False when there was no call to make.
bool madeNative(const NativeCall& call)
{
    std::uint64_t words[xm::ManifestEach::kMostNative] = {}, out = 0;
    for (const xm::ManifestEach::Condition& condition : call.line.conditions)
        if (condition.asksBits() && !bitsWanted(condition, call.object))
            return false;
    if (!nativeWords(call, words, out))
        return false;
    using Eight = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
    static_assert(xm::ManifestEach::kMostNative == 8);
    // More arguments than the function takes: on 64-bit Windows the caller's own, not looked at.
    reinterpret_cast<Eight>(objects::loadedAt(*xm::exeAddress(call.line.function)))(
        words[0], words[1], words[2], words[3], words[4], words[5], words[6], words[7]);
    return true;
}

void runNative(void* context)
{
    madeNative(*static_cast<const NativeCall*>(context));
}

// The entry of an item in the game's table of items, by its number; 0 when unread.
std::uintptr_t itemEntry(const xm::EachLoot::Entries& entries, std::uint32_t number)
{
    std::uintptr_t block = objects::loadedAt(static_cast<std::uint32_t>(entries.table));
    std::uint32_t place = number & static_cast<std::uint32_t>(entries.mask);
    for (const auto size = static_cast<std::uint32_t>(entries.block); place >= size; place -= size)
        if (!g_host->read(block, &block, sizeof block) || !block)
            return 0;
    return block + static_cast<std::uintptr_t>(entries.first) + static_cast<std::uintptr_t>(place) * static_cast<std::uintptr_t>(entries.stride);
}

// The numbers of what a bag holds, read at once: a call may free the bag with its last item.
std::vector<std::uint32_t> itemsIn(const xm::EachLoot& loot, std::uintptr_t object)
{
    constexpr std::size_t kMostItems = 512; // more: not a bag's count
    const std::uintptr_t list = objects::addressThrough(*g_host, object, loot.items);
    const auto places = list ? objects::tableEntries(*g_host, list, loot.stride) : std::vector<std::uintptr_t>{};
    if (places.size() > kMostItems)
        return {};
    constexpr std::uint32_t kTaken = 0xFFFFFFFF; // the place of an item gone
    std::vector<std::uint32_t> found;
    for (const std::uintptr_t place : places) {
        std::uint32_t number = kTaken;
        if (g_host->read(place, &number, sizeof number) && number != kTaken && number != 0)
            found.push_back(number);
    }
    return found;
}

// Whether the line lets the item of that entry be taken, and the player's choices too.
bool lootTakes(const xm::EachLoot& loot, std::uintptr_t entry, const xm::loot::Rules& rules)
{
    const auto any = [&](const xm::NativeBits& bits) { // its bits; none read: not to be touched
        const auto number = objects::numberThrough(*g_host, entry, bits.path);
        return number ? std::optional((*number & bits.mask) != 0) : std::nullopt;
    };
    const auto quest = loot.quest ? any(*loot.quest) : false;
    if ((loot.needs && !any(*loot.needs).value_or(false)) || !quest)
        return false;
    const auto id = objects::numberThrough(*g_host, entry, loot.id.path);
    const std::string name = id ? objects::numberedName(*g_host, *id, loot.id) : std::string();
    const auto count = loot.count ? objects::numberThrough(*g_host, entry, loot.count->path) : std::nullopt;
    return (*quest || !name.empty()) && autoloot::takesListed(name, *quest, std::max(1, count.value_or(1)), rules);
}

// What auto loot takes of one object, on the game thread: the line's call for each item let through.
struct LootCall {
    NativeCall call;
    const xm::loot::Rules& rules;
    int taken = 0;
};
void runLoot(void* context)
{
    auto& loot = *static_cast<LootCall*>(context);
    const xm::EachLoot& line = *loot.call.line.loot;
    for (const std::uint32_t item : itemsIn(line, loot.call.object)) {
        const std::uintptr_t entry = itemEntry(line.entries, item);
        if (!entry || !lootTakes(line, entry, loot.rules))
            continue;
        loot.call.item = item;
        if (!madeNative(loot.call))
            continue;
        ++loot.taken;
        autoloot::took();
    }
}

// A command class's object ("Class>": its default one) a condition or a bag's line asks; 0 when there is none, said once. A class with
// no object walks the whole object table at each look: not looked for again for a while.
std::uintptr_t classObject(const xm::unreal::Reader& ue, const std::string& askedClass, const std::string& label)
{
    static std::unordered_map<std::string, std::chrono::steady_clock::time_point> missed; // the holder's thread only
    const auto now = std::chrono::steady_clock::now();
    if (const auto miss = missed.find(askedClass); miss != missed.end() && now - miss->second < kMissedAgain)
        return 0;
    const std::uintptr_t asked = g_object(ue, askedClass, g_pawn);
    if (!asked && missed.insert_or_assign(askedClass, now).second) // said once
        say(std::format("{}: no object {} to ask", label, askedClass));
    return asked;
}

// The object kept at the end of a path of fields from `object`; 0 when there is none.
std::uintptr_t objectThrough(const xm::unreal::Reader& ue, std::uintptr_t object, std::string_view path)
{
    const std::uintptr_t at = objects::fieldAddress(ue, *g_host, object, path);
    std::uintptr_t found = 0;
    return at && g_host->read(at, &found, sizeof found) && found && ue.itemOf(found) ? found : 0;
}

// A row's field, a Blueprint structure's named with a number and an id after ("Class_81_28B5..."); none without it.
std::optional<xm::unreal::Field> rowField(const xm::unreal::Reader& ue, std::uintptr_t structure, const std::string& name)
{
    static std::unordered_map<std::string, std::optional<xm::unreal::Field>> known; // the holder's thread only
    const auto [found, fresh] = known.try_emplace(std::format("{:X}/{}", structure, name));
    if (fresh) {
        std::string spaced = name; // a '_' there matches a space too, as elsewhere
        std::ranges::replace(spaced, '_', ' ');
        found->second = ue.fieldWhere(structure, [&](const auto& f) {
            return f.name == name || f.name == spaced || f.name.starts_with(name + "_") || f.name.starts_with(spaced + "_");
        });
    }
    return found->second;
}

// A bag's list: read where it is kept, or as its function answers, again each time.
struct RowList {
    std::vector<std::uint8_t> params; // the function's, holding the list answered
    std::optional<objects::FieldAt> at;

    // shortcut: a list a function answers is the game's allocation and is never freed (16 bytes a row at each look, for
    // what lies within reach); free it with the game's allocator if a game's bags grow large.
    void read(const xm::unreal::Reader& ue, const xm::EachLoot& loot, std::uintptr_t object, std::uintptr_t bag)
    {
        if (!loot.answered()) {
            at = objects::fieldAt(ue, *g_host, object, loot.rows);
            return;
        }
        at.reset();
        const std::uintptr_t function = functionOf(ue, bag, std::string(xm::EachLoot::held(loot.rows).name));
        if (!function || !objects::callFilled(ue, *g_host, bag, function, {}, params).empty())
            return;
        if (const auto list = ue.returnField(function))
            at = objects::FieldAt{reinterpret_cast<std::uintptr_t>(params.data()) + static_cast<std::uintptr_t>(list->offset), *list};
    }
    std::uintptr_t structure() const { return at ? at->field.elementStructure : 0; }
    std::vector<std::uintptr_t> rows() const { return at ? objects::arrayElements(*g_host, at->address, at->field.elementSize) : std::vector<std::uintptr_t>{}; }
};

// The number a row's field holds; none without it, or for a field larger than a number.
std::optional<double> rowNumber(const xm::unreal::Reader& ue, std::uintptr_t structure, std::uintptr_t row, const std::string& name)
{
    const auto field = rowField(ue, structure, name);
    std::uint8_t bytes[8] = {}; // the largest number's
    if (!field || field->size > static_cast<std::int32_t>(sizeof bytes) ||
        !g_host->read(row + static_cast<std::uintptr_t>(field->offset), bytes, static_cast<std::size_t>(field->size)))
        return std::nullopt;
    return answerOf(bytes, field->type);
}

// One item let through: its row, its class or definition, the bag it is in and the structure of its rows.
struct RowItem {
    std::uintptr_t row, item, bag, structure;
};

// An argument of the line's as the call reads it for that item; none when it cannot be told: no call to make.
std::optional<std::string> rowWord(const xm::unreal::Reader& ue, const std::string& word, const RowItem& of)
{
    using Each = xm::ManifestEach;
    if (word == Each::kItem)
        return std::format("copy:{:X}", of.row);
    if (word == Each::kBag)
        return std::format("{:X}", of.bag);
    if (const auto path = Each::inWord(word, Each::kPawnField)) {
        const std::uintptr_t held = objectThrough(ue, g_pawn, *path);
        return held ? std::optional(std::format("{:X}", held)) : std::nullopt;
    }
    if (const auto name = Each::inWord(word, Each::kItemField)) {
        const auto number = rowNumber(ue, of.structure, of.row, *name);
        return number ? std::optional(std::format("{}", *number)) : std::nullopt;
    }
    const auto asked = Each::inWord(word, Each::kItemAsked);
    if (!asked)
        return word;
    const std::uintptr_t function = functionOf(ue, of.bag, *asked);
    std::vector<std::uint8_t> params;
    if (!function || !objects::callFilled(ue, *g_host, of.bag, function, {std::format("{:X}", of.item)}, params).empty())
        return std::nullopt;
    const auto answer = ue.returnField(function);
    if (!answer || answer->size <= 0)
        return std::nullopt;
    return "hex:" + xm::bytes::toHex(params.data() + answer->offset, static_cast<std::size_t>(answer->size));
}

// What auto loot takes of a bag's rows: the line's call, a function of an object of the character's ("Bag>Take") or of a
// class's, for each item let through. From the last to the first, the list read again after each call: it takes its row out of it.
bool callRows(const xm::unreal::Reader& ue, const xm::ManifestEach& line, const std::vector<std::string>& args, std::uintptr_t object)
{
    const xm::EachLoot& loot = *line.loot;
    const xm::loot::Rules rules = autoloot::rules();
    const std::size_t arrow = line.function.find('>');
    const std::uintptr_t bag = objectThrough(ue, object, xm::EachLoot::held(loot.rows).holder);
    if (!bag || (!loot.open.empty() && !callOn(ue, bag, line.label, loot.open.front(), {loot.open.begin() + 1, loot.open.end()})))
        return false;
    RowList list;
    list.read(ue, loot, object, bag);
    const auto itemField = list.structure() ? rowField(ue, list.structure(), loot.item) : std::nullopt;
    if (!itemField)
        return false;
    const auto together = [&](std::uintptr_t row) {
        const auto count = loot.count ? rowNumber(ue, list.structure(), row, loot.count->field) : std::nullopt;
        return std::max(1, static_cast<int>(count.value_or(1)));
    };
    std::uintptr_t taker = 0; // looked for once there is something to take
    for (std::size_t i = list.rows().size(); i-- > 0;) {
        const auto now = list.rows();
        std::uintptr_t item = 0; // none: a place left empty
        if (i >= now.size() || !g_host->read(now[i] + static_cast<std::uintptr_t>(itemField->offset), &item, sizeof item) || !item ||
            !autoloot::takesNamed(ue, loot, item, together(now[i]), rules))
            continue;
        if (!taker && !(taker = objectThrough(ue, g_pawn, std::string_view(line.function).substr(0, arrow))) &&
            !(taker = classObject(ue, line.function.substr(0, arrow + 1), line.label)))
            return false;
        std::vector<std::string> words;
        for (const std::string& arg : args) {
            auto word = rowWord(ue, arg, {now[i], item, bag, list.structure()});
            if (!word)
                return false;
            words.push_back(std::move(*word));
        }
        double done = 0;
        if (!callOn(ue, taker, line.label, line.function.substr(arrow + 1), words, &done))
            return false;
        list.read(ue, loot, object, bag);
        // Refused: a full bag. A function's list tells it by the row still there, its answer being a code.
        if (!(loot.answered() ? list.rows().size() < now.size() : done != 0))
            continue;
        ++g_taken;
        autoloot::took();
    }
    return true;
}

// What a line's word asks: "Class>name", that class's object; else the name alone, `own`'s.
struct Asked {
    std::uintptr_t object;
    std::string name;
    bool elsewhere;
};
Asked askedBy(const xm::unreal::Reader& ue, const std::string& word, std::uintptr_t own, const std::string& label)
{
    const std::size_t arrow = word.rfind('>');
    if (arrow == std::string::npos)
        return {own, word, false};
    return {classObject(ue, word.substr(0, arrow + 1), label), word.substr(arrow + 1), true};
}

// Whether the character is in a fight, by the line's combat=: a field of theirs, or of a class's object ("Class>field").
bool fighting(const xm::unreal::Reader& ue, const xm::ManifestEach& line)
{
    const Asked asked = askedBy(ue, line.loot->combat, g_pawn, line.label);
    return autoloot::says(ue, asked.object, asked.name);
}

// A weight of the character's, by the line's load= or limit=; "Pack/Weight()" is asked of the game, which keeps it nowhere.
std::optional<float> weightOf(const xm::unreal::Reader& ue, const std::string& label, const std::optional<xm::EachLoot::Number>& number)
{
    if (!number)
        return std::nullopt;
    if (const auto held = xm::EachLoot::held(number->field); held.answered) {
        const std::uintptr_t owner = objectThrough(ue, g_pawn, held.holder);
        double weight = 0;
        const bool told = owner && callOn(ue, owner, label, std::string(held.name), {}, &weight);
        return told ? std::optional(static_cast<float>(weight)) : std::nullopt;
    }
    if (!number->native())
        return objects::numberOf(ue, *g_host, g_pawn, number->field);
    return objects::numberThrough<float>(*g_host, number->exe ? objects::loadedAt() : g_pawn, number->path);
}

// Whether the character carries too much, by the line's full=.
bool overloaded(const xm::unreal::Reader& ue, const std::optional<xm::EachLoot::Number>& full)
{
    return full && (full->native() ? numberAt({g_pawn, full->path}).has_value() : autoloot::says(ue, g_pawn, full->field));
}

// Whether the player's choices let the line act on the object: its source, not in a fight nor while they carry too much,
// and the item itself (a bag's are looked at one by one, as they are taken).
bool lootAllowed(const xm::unreal::Reader& ue, const xm::ManifestEach& line, std::uintptr_t object, const xm::loot::Rules& rules)
{
    const xm::EachLoot& loot = *line.loot;
    if (!rules.sources[loot.source] || autoloot::leaves(ue, loot, object))
        return false;
    if (!rules.theft && autoloot::theft(ue, loot, object))
        return false;
    if ((!rules.whenFull && overloaded(ue, loot.full)) || (!rules.inCombat && fighting(ue, line)))
        return false;
    const auto weight = [&](const auto& number) { return rules.whenFull ? std::nullopt : weightOf(ue, line.label, number); }; // asked of the game: only if it counts
    const auto load = weight(loot.load), limit = weight(loot.limit);
    autoloot::spare(load && limit ? std::optional(*limit - *load) : std::nullopt);
    return loot.bag() || autoloot::takes(ue, loot, object, rules);
}

// The line's native code called for the object; false if it could not, said once.
bool callExe(const xm::ManifestEach& line, const std::vector<std::string>& args, std::uintptr_t object)
{
    NativeCall call{line, args, object};
    std::string failed;
    if (line.loot) {
        const xm::loot::Rules rules = autoloot::rules();
        LootCall loot{call, rules};
        failed = calls::callNative(object, runLoot, &loot);
        g_taken += loot.taken;
    } else {
        failed = calls::callNative(object, runNative, &call);
    }
    static std::set<std::string> told; // the holder's thread only
    if (!failed.empty() && told.insert(line.label + failed).second)
        say(std::format("{}: {}: {}", line.label, line.function, failed));
    return failed.empty();
}

// What {amount} stands for: the option's amount, the game's own without one.
std::string amountText(const xm::ManifestEach& line, std::optional<float> option)
{
    if (!option)
        return line.amounts.front();
    return line.multiplies() ? std::format("{}", *option) : line.amounts[static_cast<std::size_t>(*option) % line.amounts.size()];
}

// What each line with {add*<unit>} has given each character still there: a player turned into another one (a
// transformation) comes back with what was given before (the holder's thread only).
struct Given {
    const xm::ManifestEach* line;
    std::uintptr_t pawn;
    std::int32_t index; // the character's, to know it freed
    auto operator<=>(const Given&) const = default;
};
std::map<Given, double> g_given;

Given givenNow(const xm::ManifestEach& line)
{
    return {&line, g_pawn, objects::indexOf(*g_host, g_pawn)};
}

// Whether the group's lines have given something to the character of now (`now`), or to one left meanwhile.
bool gave(const Group& group, bool now)
{
    return std::ranges::any_of(g_given, [&](const auto& entry) {
        const auto& [line, pawn, index] = entry.first;
        return (pawn == group.pawn && index == group.pawnIndex) == now &&
               std::ranges::any_of(group.lines, [&line](const xm::ManifestEach& own) { return &own == line; });
    });
}

// The word {add*<unit>} replaced by what is still to add for that option, `given` what it will then have given; false when
// there is nothing to add.
bool withAdded(const xm::ManifestEach& line, std::vector<std::string>& words, bool on, std::optional<float> option, double& given)
{
    const auto word = std::ranges::find_if(words, [](const std::string& w) { return xm::ManifestEach::addedUnit(w).has_value(); });
    if (word == words.end())
        return true;
    const double unit = *xm::ManifestEach::addedUnit(*word);
    if (on)
        given = line.amounts.empty() ? unit : option ? std::round((static_cast<double>(*option) - 1) * unit) : 0;
    const auto before = g_given.find(givenNow(line));
    const double missing = given - (before == g_given.end() ? 0 : before->second);
    *word = std::format("{}", missing);
    return missing != 0;
}

// The line's call on the object: its function with the on or off arguments, or a tag line's. False if it failed; one
// with no number to give (nothing worn there) has nothing to do.
bool act(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line, bool on, std::optional<float> option)
{
    // Loose tags count their adds, and the work acts on an object again (every 2 s, after a load): taken off first
    // (a count never goes below 0), so that one add stays and one removal undoes it.
    if (!line.tags.empty()) {
        const bool taken = tagCall(ue, object, line, false);
        return on && taken ? tagCall(ue, object, line, true) : taken;
    }
    std::vector<std::string> words = on ? line.onArgs : line.offArgs;
    if (!line.amounts.empty())
        std::ranges::replace(words, std::string(xm::ManifestEach::kAmount), amountText(line, on ? option : std::nullopt));
    double given = 0;
    if (!withAdded(line, words, on, option, given))
        return true;
    if (line.native())
        return callExe(line, words, object);
    if (line.loot && !line.loot->rows.empty())
        return callRows(ue, line, words, object);
    const auto args = withNumbers(std::move(words), object);
    if (!args)
        return true;
    const std::string& function = on || line.offFunction.empty() ? line.function : line.offFunction;
    const Given key = givenNow(line); // before the call: the character may leave during it
    const Asked doer = askedBy(ue, function, object, line.label); // the object, or the one "Class>Function" names
    const bool called = doer.object && callOn(ue, doer.object, line.label, doer.name, *args);
    if (called && given != 0)
        g_given[key] = given;
    else if (called)
        g_given.erase(key);
    g_taken += called && line.loot;
    return called;
}

// Whether the condition holds for the object now: its function returns true (false after "unless").
// It may also be a Bool field of the object, read (a flag no function tells: an item's bGone).
bool holds(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line, const xm::ManifestEach::Condition& condition)
{
    if (condition.asksBits())
        return bitsWanted(condition, object);
    constexpr double kUnread = std::numeric_limits<double>::quiet_NaN(); // no answer read: decides() acts on none
    auto [asked, function, elsewhere] = askedBy(ue, condition.asked, object, line.label);
    // "Field/Function": the object that field holds, its own function or Bool field.
    if (const std::size_t slash = function.rfind('/'); !elsewhere && slash != std::string::npos) {
        asked = objectThrough(ue, object, std::string_view(function).substr(0, slash));
        function.erase(0, slash + 1);
    }
    if (!elsewhere && asked && condition.args.empty())
        if (const auto field = objects::fieldOf(ue, ue.classOf(asked), function); field && field->type == "BoolProperty") {
            const auto flag = objects::boolAt(*g_host, asked + static_cast<std::uintptr_t>(field->offset), *field);
            return flag && *flag != condition.negated;
        }
    const auto args = withNumbers(condition.args, object);
    double answer = kUnread;
    return asked && args && callOn(ue, asked, line.label, function, *args, &answer) && decides(condition, answer);
}

// Whether the line acts on the object now: every condition holds, or it has none.
bool wanted(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line)
{
    return std::ranges::all_of(line.conditions, [&](const auto& condition) { return holds(ue, object, line, condition); });
}

// Whether an object already done still counts as done. After "unless" always: the call itself turns the answer (a
// flag set), so the object stays done, to undo when off.
bool stillWanted(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line)
{
    return std::ranges::all_of(line.conditions, [&](const auto& condition) { return condition.negated || holds(ue, object, line, condition); });
}

// One object (">"): each line is a call of its own, asking its own condition (a stock of each item kept topped up); a
// class's objects: its first line's condition says whether any is acted on.
bool objectWanted(const Group& group, const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& first)
{
    return group.one || wanted(ue, object, first);
}

bool lineWanted(const Group& group, const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line)
{
    return !group.one || wanted(ue, object, line);
}

bool objectStillWanted(const Group& group, const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& first)
{
    return group.one || stillWanted(ue, object, first);
}

bool lineStillWanted(const Group& group, const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestEach& line)
{
    return !group.one || stillWanted(ue, object, line);
}

// Whether the place is in front of the character, 60 degrees on each side: what a game's own key takes.
bool isAhead(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& here, const std::array<double, 3>& there)
{
    constexpr double kLeastCosine = 0.5; // of 60 degrees
    const std::uintptr_t root = objects::follow(ue, *g_host, pawn, std::string_view("RootComponent"));
    const auto placed = root ? objects::attachmentOf(ue, *g_host, root) : std::nullopt;
    if (!placed)
        return false;
    const double yaw = placed->rotation[1] * xm::unreal::kRadiansPerDegree, dx = there[0] - here[0], dy = there[1] - here[1];
    return std::cos(yaw) * dx + std::sin(yaw) * dy >= kLeastCosine * std::hypot(dx, dy);
}

// Whether the object is within `metres` of the character (0: no limit), and ahead of them if asked; where either is not
// known, not yet.
bool nearEnough(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t pawn, double metres, bool ahead = false)
{
    if (metres <= 0)
        return true;
    const auto here = objects::placeOf(ue, *g_host, pawn);
    const auto there = objects::placed(ue, *g_host, object);
    if (!here || !there)
        return false;
    return objects::within(*here, there->at, metres * objects::kCmPerMetre) && (!ahead || isAhead(ue, pawn, *here, there->at));
}

// An object to leave alone now: one whose outer is an AI controller without its character (being torn down, in a
// load). Its perception changed then, the game read a null pointer later and crashed (0xC8, twice).
bool unsettled(const xm::unreal::Reader& ue, std::uintptr_t object)
{
    const std::uintptr_t outer = ue.outerOf(object);
    return outer && ue.isA(outer, "Controller") && !ue.pawnOf(outer);
}

// A new look for the objects to act on: the walk of the object table made ready, or the one object a ">" line names queued.
void startLook(Group& group, const xm::unreal::Reader& ue, std::uintptr_t pawn, std::chrono::steady_clock::time_point now)
{
    group.scanned = now;
    group.walked = {};
    // Gone from the world, or no longer wanted (a character despawned): left, and acted on again if it comes
    // back.
    std::erase_if(group.applied, [&](std::uintptr_t object) {
        const auto* line = ue.itemOf(object) ? group.lineFor(ue, ue.classOf(object)) : nullptr;
        // One object (">"): kept while it is there, each line's own condition asked when it acts or is undone.
        return !line || !objectStillWanted(group, ue, object, *line);
    });
    std::erase_if(group.counted, [&](std::uintptr_t object) { return !group.applied.contains(object); });
    if (group.one) {
        const std::string& objectClass = group.lines.front().objectClass;
        // One object, no walk: the one it names now (another after a load), called again as the walk's are.
        if (now - group.missedAt > kMissedAgain) {
            if (const std::uintptr_t object = g_object(ue, objectClass, pawn))
                group.pending.push_back(object);
            else
                group.missedAt = now;
        }
    } else {
        group.lineClassOf.clear(); // a class of the lines' loaded since, or one freed
        group.lineClasses.resize(group.lines.size());
        for (std::size_t l = 0; l < group.lines.size(); ++l)
            group.lineClasses[l] = objects::classNamed(ue, *g_host, group.lines[l].className());
        group.scanAt = std::ranges::any_of(group.lineClasses, [](std::uintptr_t c) { return c != 0; }) ? 1 : 0; // index + 1: 0, no walk
    }
}

// A slice of the walk under way: the objects found queued. That class exactly, but for a "Class+" line: the player's own object
// may be of a class deriving from it. The object table is walked on the thread that holds the values, so in slices like the calls (710 ms
// at once during a load): one address compared per object, names read only for the few that match (the default object,
// and "None" for one being destroyed, whose calls fault).
void walkSlice(Group& group, const xm::unreal::Reader& ue, std::chrono::steady_clock::time_point now)
{
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + kBudget;
    std::size_t i = group.scanAt - 1;
    for (const std::size_t count = ue.objectCount(); i < count; ++i) {
        if ((i & 1023) == 0 && std::chrono::steady_clock::now() >= deadline)
            break;
        if (const std::uintptr_t object = ue.object(i); object && group.lineFor(ue, ue.classOf(object)))
            if (const std::string name = ue.nameOf(object); name != "None" && !name.starts_with("Default__")) {
                group.pending.push_back(object);
                group.walkFound.push_back(object);
            }
    }
    group.walked += std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    group.scanAt = i < ue.objectCount() ? i + 1 : 0;
    if (!group.scanAt) {
        group.known = std::exchange(group.walkFound, {});
        group.knownAt = now; // just queued by the walk: not again right after it
    }
    if (!group.scanAt && !group.timed) {
        group.timed = true;
        say(std::format("{}: the object table walked in {} ms, in slices", group.label, group.walked.count()));
    }
}

// Whether the object is to act on now, `first` its first line: settled, near enough, its condition holding and, for auto
// loot, let through by the player's choices.
bool actsNow(const Group& group, const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t pawn, const xm::ManifestEach& first,
             const xm::loot::Rules& rules)
{
    if (unsettled(ue, object))
        return false;
    if (!group.loot)
        return nearEnough(ue, object, pawn, first.nearMetres, first.nearAhead) && objectWanted(group, ue, object, first);
    if (object == pawn) // the character's own things, once dead ("unless IsAlive")
        return false;
    // Where it lies: a body may be away from the object that holds its things; none there, nothing to take.
    const std::uintptr_t lies = first.loot->at.empty() ? object : objectThrough(ue, object, first.loot->at);
    return lies && nearEnough(ue, lies, pawn, static_cast<double>(rules.distance)) && objectWanted(group, ue, object, first) &&
           lootAllowed(ue, first, object, rules);
}

// The lines' calls on the objects queued, as many as kBudget allows.
void actOnPending(Group& group, const xm::unreal::Reader& ue, std::uintptr_t pawn, std::optional<float> option, std::chrono::steady_clock::time_point now)
{
    // shortcut: an object freed and another of the class made at its address counts as done; tell them apart by
    // the object table's serial number if a game turns out to reuse addresses that fast.
    const xm::loot::Rules chosen = group.loot ? autoloot::rules() : xm::loot::Rules{}, rules = group.looking ? chosen.around() : chosen;
    if (group.loot && !group.pending.empty())
        autoloot::count(ue, rules, group.looking);
    const auto deadline = std::chrono::steady_clock::now() + kBudget;
    while (!group.pending.empty() && std::chrono::steady_clock::now() < deadline) {
        const std::uintptr_t object = group.pending.front();
        group.pending.pop_front();
        const std::uintptr_t objectClass = ue.itemOf(object) ? ue.classOf(object) : 0;
        const auto* first = group.lineFor(ue, objectClass);
        if (!first || !actsNow(group, ue, object, pawn, *first, rules))
            continue; // gone meanwhile, not to act on now or too far yet (looked at again at the next scan)
        const int before = g_taken;
        // Each call may wait seconds for the game thread: the rest not made once the switch is off or a load took the
        // character away (a library's object outlives the world, nothing else would stop them).
        for (std::size_t l = 0; l < group.lines.size() && group.isOn() && objects::alive(ue, *g_host, pawn, group.pawnIndex); ++l)
            if (group.acts(l, objectClass) && lineWanted(group, ue, object, group.lines[l]) && !act(ue, object, group.lines[l], true, option))
                group.missedAt = now; // read for ">" only: the next round later
        // An item still there after its call (a full bag) is called again at each look, but counted once.
        if (group.loot && !first->loot->bag() && g_taken > before) {
            if (group.counted.insert(object).second)
                autoloot::took();
            else
                g_taken = before;
        }
        group.applied.insert(object);
    }
}

// Off: the lines' calls undone, as many as kBudget allows. One that failed (the game thread busy with a load, a pause) is
// made again every kRecheck while its object is there: forgotten, the character would stay invincible with the switch off.
void undoSome(Group& group, const xm::unreal::Reader& ue)
{
    if (std::chrono::steady_clock::now() - group.undoFailedAt < kRecheck)
        return;
    std::vector<std::uintptr_t> failed; // put back after the others: one that always fails must not keep them waiting
    const auto deadline = std::chrono::steady_clock::now() + kBudget;
    while (!group.applied.empty() && std::chrono::steady_clock::now() < deadline) {
        const std::uintptr_t object = *group.applied.begin();
        group.applied.erase(group.applied.begin());
        const std::uintptr_t objectClass = ue.itemOf(object) ? ue.classOf(object) : 0;
        const auto* first = group.lineFor(ue, objectClass);
        if (!first || unsettled(ue, object) || !objectStillWanted(group, ue, object, *first))
            continue;
        bool undone = true;
        for (std::size_t l = 0; l < group.lines.size(); ++l)
            if (group.acts(l, objectClass) && group.lines[l].restores && lineStillWanted(group, ue, object, group.lines[l]))
                undone &= act(ue, object, group.lines[l], false, std::nullopt);
        if (!undone)
            failed.push_back(object);
    }
    if (!failed.empty())
        group.undoFailedAt = std::chrono::steady_clock::now();
    group.applied.insert(failed.begin(), failed.end());
}

// Off: undone on what is still there, a few at a time; what appeared meanwhile is forgotten.
void switchedOff(Group& group, const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    group.pending.clear();
    group.scanAt = 0;
    group.walkFound.clear(); // a walk cut short: the next one starts afresh
    group.told = false;
    if (std::exchange(group.owed, false))
        if (const std::uintptr_t object = g_object(ue, group.lines.front().objectClass, pawn)) // this world's one
            group.applied.insert(object);
    undoSome(group, ue);
}

// The objects known looked at again every recheck, once the last ones are done: pending stays bounded, and a walk (which
// waits for it to empty) can start. Not while a walk is due: refilled before it starts, it would never start, and new
// objects never be found.
void requeueKnown(Group& group, const xm::unreal::Reader& ue, std::chrono::steady_clock::time_point now)
{
    const bool walkDue = !group.scanAt && now - group.scanned > kRescan;
    if (!group.pending.empty() || now - group.knownAt <= group.recheck || group.known.empty() || walkDue)
        return;
    group.knownAt = now;
    for (const std::uintptr_t object : group.known)
        if (ue.itemOf(object) && group.lineFor(ue, ue.classOf(object))) // not another object at its address
            group.pending.push_front(object);
}

// A new character: a load. What was done belongs to a world gone; nothing done until this one is in place.
void enterWorld(Group& group, std::uintptr_t pawn, std::int32_t index, std::chrono::steady_clock::time_point now)
{
    group.pawn = pawn;
    group.pawnIndex = index;
    group.owed |= group.one && (!group.applied.empty() || gave(group, true));
    group.applied.clear();
    group.pending.clear();
    group.scanAt = 0;
    group.missedAt = {}; // a ">" object missed in the world gone is looked for in this one
    group.known.clear();
    group.walkFound.clear();
    group.settled = now + kSettle;
    group.ready = false; // a class's line too: it may call a library with the character
}

void work(Group& group, const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    g_pawn = pawn;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(g_given, [&ue](const auto& entry) { return !objects::alive(ue, *g_host, entry.first.pawn, entry.first.index); });
    if (const std::int32_t index = objects::indexOf(*g_host, pawn); pawn != group.pawn || index != group.pawnIndex)
        enterWorld(group, pawn, index, now);
    const bool untold = group.loot && autoloot::tell(0); // what the looks before took, auto loot off or a load since or not
    if (now >= group.settled && !group.ready)
        group.ready = enemies::knows(ue, pawn);
    if (!group.ready || now < group.settled) {
        group.busy = group.isOn() || group.owed || untold;
        return;
    }
    if (group.asked.exchange(false)) { // a whole look from its start, whatever was under way
        group.looking = true;
        group.taken = g_taken;
        group.pending.clear();
        group.scanAt = 0;
        group.walkFound.clear();
        group.scanned = {};
    }
    const bool on = group.isOn();
    const std::optional<float> option = group.option();
    if (on && std::exchange(group.acted, option) != option) // another amount: given at once to the objects known, or the one named
        (group.one ? group.scanned : group.knownAt) = {};
    if (on) {
        requeueKnown(group, ue, now);
        if (group.scanAt == 0 && group.pending.empty() && now - group.scanned > kRescan)
            startLook(group, ue, pawn, now);
        if (group.scanAt) {
            walkSlice(group, ue, now);
            if (group.scanAt && group.known.empty()) {
                group.busy = true;
                return; // the calls at the next request
            }
        }
        const int before = g_taken;
        actOnPending(group, ue, pawn, option, now);
        if (group.loot && !group.looking)
            autoloot::tell(g_taken - before);
        if (group.looking && !group.scanAt && group.pending.empty()) {
            group.looking = false;
            autoloot::answer(g_taken - group.taken);
        }
        if (group.pending.empty() && !group.told && !group.applied.empty()) {
            group.told = true;
            say(std::format("{}: on for {} object(s)", group.label, group.applied.size()));
        }
    } else {
        switchedOff(group, ue, pawn);
    }
    // Switched off while the player is another character: taken back from the first one when it returns.
    group.busy = !group.applied.empty() || !group.pending.empty() || untold || gave(group, false);
}

// A label's row, made with its first line: a switch, or a choice of the line's amounts.
void addRow(const PwHost* host, PwPage* page, const xm::ManifestEach& line, Group& made)
{
    // One object (">"): no default, only the manifest's own description.
    made.one = line.objectClass.find('>') != std::string::npos;
    const char* text = made.one || !line.tags.empty() ? "" : "Every character the game has, the ones that appear later too.";
    if (line.amounts.empty()) {
        made.on = switchOf(host, page, line.label, text);
        return;
    }
    if (line.multiplies()) {
        made.multiplies = true;
        std::vector<float> steps;
        for (const std::string& amount : line.amounts)
            if (float step = 0; xm::readNumber(amount, step))
                steps.push_back(step);
        made.factor.add(host, page, line.label, steps);
    } else {
        std::vector<std::string> names;
        for (const std::string& amount : line.amounts)
            names.push_back("+" + amount);
        xm::modules::addChoice(host, page, line.label, &made.chosen, names);
    }
    host->describe(page, xm::modules::describedOr(line.label, text));
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestEach>& lines, objects::Finder object, PwPage* page)
{
    if (lines.empty())
        return;
    g_object = std::move(object);
    for (const xm::ManifestEach& line : lines) {
        Group& group = rowNamed(g_groups, line.label, [&](Group& made) {
            if (made.loot = line.loot.has_value(); !made.loot) // auto loot has its own page
                addRow(host, page, line, made);
        });
        group.lines.push_back(line);
        group.derived |= line.derived();
        if (line.nearMetres > 0)
            group.recheck = kRecheckNear;
    }
    // Ten times a second at most, one request per switch waiting at most: while on, until every object is done, then
    // every 2 s for new ones; once off, until what was done is undone.
    std::thread([&holder] {
        for (;; Sleep(100))
            for (Group& group : g_groups) {
                if ((!group.isOn() && !group.busy && !group.asked) || !group.request.ask())
                    continue;
                holder.run([&group](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                    work(group, ue, pawn);
                    group.request.done();
                });
            }
    }).detach();
}

void lootAround()
{
    for (Group& group : g_groups)
        if (group.loot)
            group.asked = true;
}

} // namespace eaches
