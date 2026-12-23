// "Game values" module, for players: infinite health, stamina..., and the inventory, in Unreal games.
// A manifest next to this DLL (<anything>.manifest, whose "exe" line names the game) lists the values by
// name; they are found by reflection after each game load, so nothing depends on addresses.

#include "artwork.hpp"
#include "blocks.hpp"
#include "descriptions.hpp"
#include "eaches.hpp"
#include "sets.hpp"
#include "factor_rows.hpp"
#include "../common/clock.hpp"
#include "../common/factor_choice.hpp"
#include "tables.hpp"
#include "weights.hpp"
#include "fov.hpp"
#include "literals.hpp"
#include "stops.hpp"
#include "summons.hpp"
#include "rows.hpp"
#include "overlay.hpp"
#include "world_map.hpp"
#include "enemies.hpp"
#include "objects.hpp"
#include "core/build.hpp"
#include "core/i18n.hpp"
#include "core/manifest.hpp"
#include "core/manifest_syntax.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/sections.hpp"
#include "../common/title_state.hpp"
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/page_rows.hpp"
#include "camera.hpp"
#include "positions.hpp"
#include "unreal/calls.hpp"
#include "unreal/holder.hpp"
#include "unreal/inventory.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cctype>
#include <cwctype>
#include <deque>
#include <cstdio>
#include <cstring>
#include <functional>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace {

const PwHost* g_host = nullptr;
xm::unreal::Holder* g_holder = nullptr;       // lives until the game exits
xm::unreal::Inventory* g_inventory = nullptr; // same

// What the open grids show, in tile order: kept until they are filled again.
std::vector<xm::unreal::CarriedItem> g_carried;
std::vector<xm::unreal::CatalogItem> g_catalog;

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

// The game's memory, through the host.
bool readGame(std::uintptr_t address, void* out, std::size_t size)
{
    return g_host->read(address, out, size);
}

// What the holder and the inventory work with: the game's memory and the log.
xm::unreal::Access gameAccess()
{
    return {readGame, [](std::uintptr_t address, const void* data, std::size_t size) { return g_host->write(address, data, size); }, say};
}

constexpr const char* kMissing = "Not available in this game version";
std::string g_goldLabel = "Gold to add"; // the money row's text (a manifest's currency names it), greyed when missing

// ---- Character: the manifest's show and call lines, game functions called on the holder's thread.

const xm::Manifest* g_manifest = nullptr; // lives as long as the game: the rows point into it
std::mutex g_shownLock;
std::vector<std::string> g_shown;           // each show line's value, as last read ("16")
std::atomic<bool> g_readQueued = false;
// Per class: the character it was found with, and the object. The holder's thread only.
std::unordered_map<std::string, std::pair<std::uintptr_t, std::uintptr_t>> g_commandObjects;

std::uintptr_t commandObject(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn);

// The live object of a class: none while there is only its default one (a level still streaming), whose fields tell
// nothing of the game and lead to template parts, whose calls do nothing. Looked for again a while later only (each look
// walks the object table; some ask every second). The holder's thread only.
std::uintptr_t liveObject(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn)
{
    constexpr unsigned long long kMissedAgainMs = 5000;
    static std::unordered_map<std::string, std::pair<std::uintptr_t, unsigned long long>> missed; // class: pawn, when
    if (const auto miss = missed.find(className); miss != missed.end() && miss->second.first == pawn && GetTickCount64() - miss->second.second < kMissedAgainMs)
        return 0;
    const std::uintptr_t object = commandObject(ue, className, pawn);
    if (object && !objects::isDefault(ue, object))
        return object;
    g_commandObjects.erase(className);
    missed[className] = {pawn, GetTickCount64()};
    return 0;
}

// The object of a path from the character the player controls ("AvatarActor/ExperienceAttributeSet": its fields,
// then the object of that class it owns), kept while the character is the same; or, for a class name alone, the first
// live object of that class, else its default object (static functions). Looked for again with each new character: a
// load frees the old objects (one may still look alive), and a live one may appear after the default was taken.
std::uintptr_t commandObject(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn)
{
    // "Class>Field/Field": that class's object (as a class name alone gives it), then object fields from it (a sky's
    // timeline, whose functions set the time of day).
    if (const std::size_t arrow = className.find('>'); arrow != std::string::npos) {
        const std::string baseClass = className.substr(0, arrow);
        if (arrow + 1 == className.size()) // "Class>": that object itself, the default one for a library of static functions
            return commandObject(ue, baseClass, pawn);
        const std::uintptr_t base = liveObject(ue, baseClass, pawn);
        return base ? objects::follow(ue, *g_host, base, std::string_view(className).substr(arrow + 1)) : 0;
    }
    if (className.find('/') != std::string::npos) {
        static std::unordered_map<std::string, std::pair<std::uintptr_t, std::uintptr_t>> byPath; // path: pawn, object
        if (const auto known = byPath.find(className);
            known != byPath.end() && known->second.first == pawn && pawn &&
            (!known->second.second || ue.itemOf(known->second.second))) // a miss kept: each look walks the object table
            return known->second.second;
        const std::uintptr_t object = pawn ? ue.follow(pawn, className) : 0;
        byPath[className] = {pawn, object};
        return object;
    }
    if (const auto known = g_commandObjects.find(className);
        known != g_commandObjects.end() && known->second.first == pawn && ue.itemOf(known->second.second) &&
        ue.isA(known->second.second, className)) // still in the table: a reload can leave the pawn at its old address
        return known->second.second;
    std::uintptr_t fallback = 0;
    // Whether an object is of that class depends on its class only: answered once per class met (a game of many objects
    // took 13 s comparing each one's class chain by name).
    std::unordered_map<std::uintptr_t, bool> isOfClass;
    const auto of = [&](std::uintptr_t object) {
        const auto [known, added] = isOfClass.try_emplace(ue.classOf(object), false);
        if (added)
            known->second = ue.isA(object, className);
        return known->second;
    };
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
        if (i % objects::kHoldEvery == 0)
            g_holder->holdMeanwhile(ue);
        if (const std::uintptr_t object = ue.object(i); object && of(object)) {
            const bool isDefault = objects::isDefault(ue, object);
            if (!isDefault && !ue.isClass(ue.outerOf(object))) {
                g_commandObjects[className] = {pawn, object};
                return object;
            }
            if (isDefault && !fallback)
                fallback = object;
        }
    }
    g_commandObjects[className] = {pawn, fallback};
    return fallback;
}

// An object field of the character, or a chain of them ("{AvatarActor}" in a call's arguments), as the hex address
// fillParams reads; "{pawn}" is the character itself. The word as it is otherwise.
std::string argumentOf(const xm::unreal::Reader& ue, const std::string& word, std::uintptr_t pawn)
{
    if (!word.starts_with('{') || !word.ends_with('}'))
        return word;
    // "{object:Class}": the first live object of that class (a subsystem a static function wants).
    if (word.starts_with("{object:")) {
        const std::uintptr_t object = commandObject(ue, word.substr(8, word.size() - 9), pawn);
        return object ? std::format("{:X}", object) : "-";
    }
    std::uintptr_t object = pawn;
    const std::string path = word.substr(1, word.size() - 2);
    for (std::size_t start = 0; object && path != "pawn" && start < path.size();) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::int32_t offset = ue.offsetOf(ue.classOf(object), path.substr(start, end - start));
        std::uintptr_t next = 0;
        if (offset < 0 || !g_host->read(object + static_cast<std::uintptr_t>(offset), &next, 8))
            return "-";
        object = next;
        start = end + 1;
    }
    return object ? std::format("{:X}", object) : "-";
}

// A number as the Player page shows it: to the hundredth, never in scientific notation (2500000 stays 2500000, not
// 2.5e+06), without trailing zeros ("12.5", "3").
std::string decimal(double value)
{
    std::string text = std::format("{:.2f}", value);
    while (text.ends_with('0'))
        text.pop_back();
    if (text.ends_with('.'))
        text.pop_back();
    return text == "-0" ? "0" : text;
}

// A value as the game keeps it at `bytes`.
template <typename Value>
Value valueAt(const std::uint8_t* bytes)
{
    Value value{};
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

// The field `name` of `object` ("Hero Level" for "Hero_Level"), as text in `result`, floats to the hundredth:
// "" when shown, what failed for a type not shown, nullopt if the object has no such field.
std::optional<std::string> readField(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name, std::string& result)
{
    std::string spaced = name;
    std::ranges::replace(spaced, '_', ' ');
    // Bounded: a class read wrongly, or pointing to itself, would keep the holder's thread here forever.
    std::uintptr_t structure = ue.classOf(object);
    for (int depth = 0; structure && depth < xm::unreal::kMaxClassDepth; ++depth, structure = ue.superOf(structure))
        for (const auto& f : ue.fields(structure)) {
            if (f.name != name && f.name != spaced)
                continue;
            // A field read wrongly, or a value that cannot be read (the character gone): said, never shown as 0.
            const std::string unreadable = f.name + ": unreadable";
            if (f.offset < 0)
                return unreadable;
            const std::uintptr_t at = object + static_cast<std::uintptr_t>(f.offset);
            if (f.type == "IntProperty") {
                std::int32_t v = 0;
                if (!g_host->read(at, &v, 4))
                    return unreadable;
                result = std::to_string(v);
            } else if (f.type == "FloatProperty") {
                float v = 0;
                if (!g_host->read(at, &v, 4))
                    return unreadable;
                result = decimal(v);
            } else if (f.type == "DoubleProperty") {
                double v = 0;
                if (!g_host->read(at, &v, 8))
                    return unreadable;
                result = decimal(v);
            } else if (f.type == "StructProperty" && f.size == 16) { // a gameplay attribute: its current value
                float v = 0;
                if (!g_host->read(at + xm::unreal::kAttributeCurrentValue, &v, 4))
                    return unreadable;
                result = decimal(v);
            } else {
                return f.name + ": " + f.type + " not shown";
            }
            return std::string{}; // shown (not nullopt: that says there is no such field)
        }
    return std::nullopt;
}

// The return value of `function`, in the parameters the call filled, as text in `result`; unchanged for a type not shown.
void showReturn(const xm::unreal::Reader& ue, std::uintptr_t function, const std::vector<std::uint8_t>& params, std::string& result)
{
    for (const auto& p : ue.fields(function)) {
        if (p.name != "ReturnValue" || p.offset < 0 || static_cast<std::size_t>(p.offset + p.size) > params.size())
            continue;
        const std::uint8_t* at = params.data() + p.offset;
        if (p.type == "IntProperty") {
            result = std::to_string(valueAt<std::int32_t>(at));
        } else if (p.type == "Int64Property") {
            result = std::to_string(valueAt<std::int64_t>(at));
        } else if (p.type == "FloatProperty") {
            result = decimal(valueAt<float>(at));
        } else if (p.type == "DoubleProperty") {
            result = decimal(valueAt<double>(at));
        } else if (p.type == "BoolProperty") {
            result = *at ? xm::tr("Yes") : xm::tr("No");
        } else if (p.type == "ByteProperty" || p.type == "EnumProperty") {
            result = std::to_string(*at);
        }
    }
}

// "{=Function.Field}": that function of `object` called without arguments, and that field of what it gives (an out
// parameter or ReturnValue), as a call's argument is written: a number, true or false. "" on success, else what failed.
std::string resultOf(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& word, std::string& value)
{
    const std::string inside = word.substr(2, word.size() - 3);
    const std::size_t dot = inside.find('.');
    const std::uintptr_t function = dot == std::string::npos ? 0 : calls::findFunction(ue, ue.classOf(object), inside.substr(0, dot));
    if (!word.ends_with('}') || !function)
        return word + ": no such function";
    std::vector<std::uint8_t> params;
    if (std::string failed = objects::callFilled(ue, *g_host, object, function, {}, params); !failed.empty())
        return failed;
    for (const auto& field : ue.fields(function)) {
        if (field.name != inside.substr(dot + 1) || field.offset < 0 || static_cast<std::size_t>(field.offset + field.size) > params.size())
            continue;
        const std::uint8_t* at = params.data() + field.offset;
        if (field.type == "IntProperty") {
            value = std::to_string(valueAt<std::int32_t>(at));
        } else if (field.type == "FloatProperty") {
            value = std::format("{}", valueAt<float>(at));
        } else if (field.type == "BoolProperty") {
            value = *at ? "true" : "false";
        } else if (field.type == "ByteProperty" || field.type == "EnumProperty") {
            value = std::to_string(*at);
        } else {
            return word + ": a " + field.type + " is not passed on";
        }
        return {};
    }
    return word + ": no such field";
}

constexpr std::string_view kRows = "{rows:"; // a call argument: once per row of a table
constexpr std::string_view kEach = "{each:"; // a call argument: once per element of an array a function returns
constexpr std::string_view kHostiles = "hostiles"; // "{each:hostiles}": once per enemy the hostiles line lists

// Parameter n of function f (the return value not counted), if it has one.
std::optional<xm::unreal::Field> parameterOf(const xm::unreal::Reader& ue, std::uintptr_t f, std::size_t n)
{
    for (const auto& p : ue.fields(f))
        if (p.flags & xm::unreal::kParm && !(p.flags & xm::unreal::kReturnParm) && n-- == 0)
            return p;
    return std::nullopt;
}

// The return value of function f, if it returns one of that type.
std::optional<xm::unreal::Field> returnOf(const xm::unreal::Reader& ue, std::uintptr_t f, std::string_view type)
{
    for (const auto& p : ue.fields(f))
        if (p.flags & xm::unreal::kReturnParm)
            return p.type == type ? std::optional(p) : std::nullopt;
    return std::nullopt;
}

// What `function` of `object` (one argument, a bool returned) answers for each value, asked all at once; or why not.
std::variant<std::vector<bool>, std::string> answersOf(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t function,
                                                       const std::vector<std::string>& values)
{
    const auto answer = returnOf(ue, function, "BoolProperty");
    if (!answer || answer->offset < 0)
        return std::string("does not return a bool");
    const auto answerAt = static_cast<std::size_t>(answer->offset);
    std::vector<std::vector<std::string>> asked;
    for (const std::string& value : values)
        asked.push_back({value});
    std::vector<std::vector<std::uint8_t>> blocks;
    if (std::string failed = objects::callForEach(ue, *g_host, object, function, asked, blocks); !failed.empty())
        return failed;
    std::vector<bool> answers;
    for (const auto& block : blocks)
        answers.push_back(answerAt < block.size() && block[answerAt] != 0);
    return answers;
}

// The values a "{rows:<table path>[:<field>]}" argument gives: that field of each row of the DataTable (copied as it
// is), or the row's name; with the field's type. Or why none.
struct GivenValues {
    std::vector<std::string> values; // "copy:<address>" each
    xm::unreal::Field type;          // what each value is: a parameter given one must be of this type
    std::string from;                // what they come from, for the messages
};

// A "{rows:...}" argument's table path, field ("" for the row's name) and the start its rows' names must have ("" for
// all): "<path>[:<field>][@<name start>]" ("@Creature_": a glossary's creatures only).
struct RowsSpec {
    std::string path, field, nameStart;
    bool takes(const std::string& rowName) const { return rowName.starts_with(nameStart); }
};
RowsSpec rowsSpec(std::string spec)
{
    RowsSpec out;
    if (const std::size_t at = spec.rfind('@'); at != std::string::npos) {
        out.nameStart = spec.substr(at + 1);
        spec.resize(at);
    }
    const std::size_t colon = spec.rfind(':');
    out.path = spec.substr(0, colon);
    out.field = colon == std::string::npos ? std::string{} : spec.substr(colon + 1);
    return out;
}

std::variant<GivenValues, std::string> valuesOfRows(const xm::unreal::Reader& ue, const std::string& argument)
{
    const RowsSpec spec = rowsSpec(argument);
    const auto& [path, fieldName, nameStart] = spec;
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, path, false);
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    // The row's name stands as a field at no offset of the row: its FName, where the table keeps it.
    const auto field = !rowStruct            ? std::nullopt
                       : fieldName.empty() ? std::optional(xm::unreal::Field{.offset = -1, .type = "NameProperty", .name = "the row's name", .size = 8})
                                           : objects::fieldOf(ue, rowStruct, fieldName);
    if (!field)
        return std::format("{}: {}", path, table ? "no field " + fieldName : "not loaded");
    const auto rows = objects::tableRows(ue, *g_host, table);
    if (rows.empty())
        return path + ": no rows read";
    GivenValues given{.type = *field, .from = path};
    for (const auto& [name, nameAt, row] : rows)
        if (spec.takes(name))
            given.values.push_back(std::format("copy:{:X}", field->offset < 0 ? nameAt : row + static_cast<std::uintptr_t>(field->offset)));
    if (given.values.empty()) // a misspelled @<start>: said, not reported as done with no call
        return std::format("{}: no row named {}...", path, nameStart);
    return given;
}

// The values an "{each:<Function>}" argument gives: the elements of the array that function of `object` returns
// (called without arguments), of the array's element type. Or why none.
std::variant<GivenValues, std::string> valuesOfEach(const xm::unreal::Reader& ue, std::uintptr_t object, const std::string& name)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), name);
    if (!function)
        return name + " not found";
    const auto returned = returnOf(ue, function, "ArrayProperty");
    if (!returned)
        return name + ": does not return an array";
    if (returned->elementType.empty() || returned->elementSize <= 0)
        return name + ": its array's element type is not read";
    std::vector<std::uint8_t> params;
    if (std::string failed = calls::fillParams(ue, readGame, function, {}, params); !failed.empty())
        return failed;
    if (std::string failed = calls::call(object, function, params.data()); !failed.empty())
        return name + ": " + failed;
    // shortcut: the array the game made for the answer is not freed (the game's allocator is not reached from here): a
    // few bytes per press of a button; to free once a line calls it often, or for large arrays.
    const auto array = calls::arrayIn(params, returned->offset);
    GivenValues given{.type = {.type = returned->elementType, .name = name + "'s elements", .size = returned->elementSize}, .from = name};
    for (std::int32_t i = 0; array && array->data && i < std::clamp(array->count, 0, 100000); ++i)
        given.values.push_back(std::format("copy:{:X}", array->data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(returned->elementSize)));
    return given;
}

// The values "{each:hostiles}" gives: the enemies the hostiles line lists now.
GivenValues valuesOfHostiles(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    GivenValues given{.type = {.type = "ObjectProperty", .name = "the enemies", .size = sizeof(std::uintptr_t)}, .from = kHostiles.data()};
    for (const std::uintptr_t enemy : enemies::listed(ue, pawn))
        given.values.push_back(std::format("{:X}", enemy));
    return given;
}

// A call line with a "{rows:<table path>[:<field>]}", "{each:<Function>}" or "{each:hostiles}" argument (at `at`): its
// function called on `object` once per value that argument gives (a table's rows, the elements of an array, the enemies
// around), all in one pass of the game thread. After it, "unless <Function>" skips the values that function of the object says true for (a creature already
// in the codex: not registered again). "" when the calls went through, else the failure.
std::string runPerValue(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::uintptr_t object, std::uintptr_t function,
                        std::size_t at, std::uintptr_t pawn)
{
    const std::string& word = command.args[at];
    const std::string_view prefix = word.starts_with(kRows) ? kRows : kEach;
    if (!word.ends_with('}') || word.size() == prefix.size() + 1)
        return word + ": expected {rows:<table path>[:<field>][@<row name start>]}, {each:<Function>} or {each:hostiles}";
    const std::string spec = word.substr(prefix.size(), word.size() - prefix.size() - 1);
    std::vector<std::string> args;
    std::string unless;
    for (std::size_t i = 0; i < command.args.size(); ++i) {
        const std::string& arg = command.args[i];
        if (arg == "unless" && i + 1 == command.args.size() - 1) {
            unless = command.args[i + 1];
            break;
        }
        if (i != at && (arg.starts_with(kRows) || arg.starts_with(kEach) || arg.starts_with("{=") || arg == "then" || arg == "unless"))
            return arg + ": not with " + word + " (one such argument, then at most \"unless <Function>\")";
        args.push_back(i == at ? std::string{} : argumentOf(ue, arg, pawn));
    }
    const auto parameter = parameterOf(ue, function, at);
    if (!parameter)
        return std::format("{}.{}: no parameter {}", command.objectClass, command.function, at + 1);
    // A parameter given a value of another type would read it wrongly: unless's is checked against the call's parameter
    // (each value is checked against it below), before anything is called.
    const auto sameType = [](const std::optional<xm::unreal::Field>& p, const xm::unreal::Field& as) { return p && p->type == as.type && p->size == as.size; };
    const std::uintptr_t skip = unless.empty() ? 0 : calls::findFunction(ue, ue.classOf(object), unless);
    if (!unless.empty() && (!skip || !sameType(parameterOf(ue, skip, 0), *parameter)))
        return std::format("{}.{}: {}", command.objectClass, unless, skip ? "its parameter is not a " + parameter->type : "not found");
    auto found = prefix == kRows ? valuesOfRows(ue, spec) : spec == kHostiles ? valuesOfHostiles(ue, pawn) : valuesOfEach(ue, object, spec);
    if (auto* failed = std::get_if<std::string>(&found))
        return std::move(*failed);
    const GivenValues& given = std::get<0>(found);
    if (!sameType(parameter, given.type))
        return std::format("{}.{}: its parameter {} is not a {} like {}", command.objectClass, command.function, at + 1, given.type.type, given.type.name);
    const auto& values = given.values;
    // If `unless` cannot answer, nothing is called (a creature already met would be registered again).
    std::vector<bool> skipped(values.size(), false);
    if (skip) {
        auto answers = answersOf(ue, object, skip, values);
        if (const auto* failed = std::get_if<std::string>(&answers))
            return std::format("{}.{}: {} (nothing done)", command.objectClass, unless, *failed);
        skipped = std::get<0>(std::move(answers));
    }
    std::vector<std::vector<std::string>> argLists;
    for (std::size_t i = 0; i < values.size(); ++i)
        if (!skipped[i]) {
            args[at] = values[i];
            argLists.push_back(args);
        }
    const std::size_t left = values.size() - argLists.size();
    std::vector<std::vector<std::uint8_t>> done;
    if (const std::string failed = objects::callForEach(ue, *g_host, object, function, argLists, done); !failed.empty())
        return std::format("{} ({} to call, {} skipped; an exception stops the rest)", failed, argLists.size(), left);
    say(std::format("{}: {} of {} ({} skipped)", command.label, argLists.size(), given.from, left));
    return {};
}

// A call line with several "{rows:<table path>:<field>}" arguments, all of one table: its function called once per row,
// each such argument given its field of that row. A field that is an array, where the parameter takes one of its
// elements, calls it once per element (a bell's masks: its map and layer, then each mask); one such field at most.
std::string runPerRow(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::uintptr_t object, std::uintptr_t function,
                      std::uintptr_t pawn)
{
    struct Taken {
        std::size_t at = 0;
        std::string field;        // empty: the row's name
        std::int32_t offset = -1; // in the row; -1 the row's name
        bool array = false;       // its elements, one per call
        std::int32_t elementSize = 0;
    };
    std::string path;
    RowsSpec spec;
    std::vector<Taken> taken;
    std::vector<std::string> args;
    for (std::size_t i = 0; i < command.args.size(); ++i) {
        const std::string& arg = command.args[i];
        if (!arg.starts_with(kRows)) {
            if (arg.starts_with(kEach) || arg.starts_with("{=") || arg == "then" || arg == "unless")
                return arg + ": not with several {rows:...} arguments";
            args.push_back(argumentOf(ue, arg, pawn));
            continue;
        }
        if (!arg.ends_with('}'))
            return arg + ": expected {rows:<table path>:<field>}";
        RowsSpec read = rowsSpec(arg.substr(kRows.size(), arg.size() - kRows.size() - 1));
        if (!path.empty() && (read.path != path || read.nameStart != spec.nameStart))
            return arg + ": the {rows:...} arguments of one line read one table, the same rows";
        path = read.path;
        taken.push_back({.at = i, .field = read.field});
        spec = std::move(read);
        args.emplace_back(); // given per row
    }
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, path, false);
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    if (!rowStruct)
        return path + ": not loaded";
    constexpr std::int32_t kMostElements = 10000; // of a row's array: more is a misread count, not a table's
    std::size_t arrays = 0;
    for (Taken& t : taken) {
        const auto parameter = parameterOf(ue, function, t.at);
        if (!parameter)
            return std::format("{}.{}: no parameter {}", command.objectClass, command.function, t.at + 1);
        if (t.field.empty()) {
            if (parameter->type != "NameProperty")
                return std::format("{}.{}: its parameter {} is not a name, for the row's name", command.objectClass, command.function, t.at + 1);
            continue;
        }
        const auto field = objects::fieldOf(ue, rowStruct, t.field);
        if (!field || field->offset < 0)
            return path + ": no field " + t.field;
        t.offset = field->offset;
        if (field->type == parameter->type && field->size == parameter->size)
            continue;
        if (field->type == "ArrayProperty" && field->elementType == parameter->type && field->elementSize == parameter->size && ++arrays == 1) {
            t.array = true;
            t.elementSize = field->elementSize;
            continue;
        }
        return std::format("{}.{}: its parameter {} is not a {} like {}{}", command.objectClass, command.function, t.at + 1, field->type,
                           field->name, arrays > 1 ? " (one array per line)" : "");
    }
    const auto rows = objects::tableRows(ue, *g_host, table);
    if (rows.empty())
        return path + ": no rows read";
    std::vector<std::vector<std::string>> argLists;
    for (const auto& [name, nameAt, row] : rows) {
        if (!spec.takes(name))
            continue;
        std::uintptr_t elements = 0;
        std::int32_t count = 1;
        std::int32_t elementSize = 0;
        std::size_t arrayArg = 0;
        for (const Taken& t : taken) {
            const std::uintptr_t at = t.offset < 0 ? nameAt : row + static_cast<std::uintptr_t>(t.offset);
            if (!t.array) {
                args[t.at] = std::format("copy:{:X}", at);
                continue;
            }
            struct {
                std::uintptr_t data;
                std::int32_t count, max;
            } array{};
            if (!readGame(at, &array, sizeof(array)))
                array = {};
            elements = array.data;
            count = std::clamp(array.data ? array.count : 0, 0, kMostElements);
            elementSize = t.elementSize;
            arrayArg = t.at;
        }
        for (std::int32_t e = 0; e < count; ++e) {
            if (elementSize)
                args[arrayArg] = std::format("copy:{:X}", elements + static_cast<std::uintptr_t>(e) * static_cast<std::uintptr_t>(elementSize));
            argLists.push_back(args);
        }
    }
    if (argLists.empty()) // every row's array empty: nothing done, said rather than reported as done
        return path + ": no values in its rows";
    std::vector<std::vector<std::uint8_t>> done;
    if (const std::string failed = objects::callForEach(ue, *g_host, object, function, argLists, done); !failed.empty())
        return std::format("{} ({} to call; an exception stops the rest)", failed, argLists.size());
    say(std::format("{}: {} call(s) from {}", command.label, argLists.size(), path));
    return {};
}

// A button's number written in the entries it names of a table out of reflection: in all of them or, one missing (the game
// changed), in none.
std::string writeEntries(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::uintptr_t object, const xm::RawField& field)
{
    const std::vector<std::uintptr_t> places = object ? objects::namedEntries(ue, *g_host, object, field) : std::vector<std::uintptr_t>{};
    if (places.size() != field.entries.size())
        return std::format("{}: {} of its {} entries found", command.label, places.size(), field.entries.size());
    const std::int64_t value = std::stoll(command.args.front()); // checked by the manifest's reader
    for (const std::uintptr_t at : places)
        if (!g_host->write(at, &value, field.size))
            return command.label + ": not written";
    return {};
}

// Calls a command's function; its return value as text in `result`. "" on success, else what failed. Arguments after
// "then" name a function called next on the object the first one returned (a turn-based RPG's experience: a functor made, then
// Activate). `pawn` is the character the player controls.
std::string runCommand(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::string* result, std::uintptr_t pawn)
{
    const std::uintptr_t object = commandObject(ue, command.objectClass, pawn);
    if (const auto field = result ? std::nullopt : xm::rawField(command.function))
        return writeEntries(ue, command, object, *field);
    // A show line may name a field of the function's result ("GetPlan.HoursLeft"): an out parameter.
    if (object && result && command.function.contains('.') && command.args.empty()) {
        std::string failed = resultOf(ue, object, "{=" + command.function + "}", *result);
        if (failed.empty() && (*result == "true" || *result == "false")) // a bool as the menu shows it (conditions, isSet)
            *result = *result == "true" ? xm::tr("Yes") : xm::tr("No");
        return failed;
    }
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), command.function) : 0;
    // A show line may name a field instead ("Hero_Level": underscores for the spaces of Blueprint names).
    if (!function && object && result && command.args.empty())
        if (auto shown = readField(ue, object, command.function, *result))
            return *shown;
    if (!function)
        return command.objectClass + "." + command.function + " not found";
    // "{rows:<table path>:<field>}": the function called once per row of that DataTable, given that field of the row
    // (a creature of a codex, say), its other arguments the same each time.
    if (std::ranges::count_if(command.args, [](const std::string& a) { return a.starts_with(kRows); }) > 1)
        return result ? std::string("{rows:...} calls a function per row: not for a show line") : runPerRow(ue, command, object, function, pawn);
    if (const auto many = std::ranges::find_if(command.args, [](const std::string& a) { return a.starts_with(kRows) || a.starts_with(kEach); });
        many != command.args.end())
        return result ? *many + " calls a function per value: not for a show line"
                      : runPerValue(ue, command, object, function, static_cast<std::size_t>(many - command.args.begin()), pawn);
    std::vector<std::string> args;
    std::string then;
    for (std::size_t i = 0; i < command.args.size(); ++i) {
        if (command.args[i] == "then" && i + 1 < command.args.size()) {
            then = command.args[i + 1];
            break;
        }
        if (command.args[i].starts_with("{=")) { // what another function of the object gives
            std::string value;
            if (std::string failed = resultOf(ue, object, command.args[i], value); !failed.empty())
                return failed;
            args.push_back(value);
            continue;
        }
        args.push_back(argumentOf(ue, command.args[i], pawn));
    }
    std::vector<std::uint8_t> params;
    if (std::string failed = objects::callFilled(ue, *g_host, object, function, args, params); !failed.empty())
        return failed;
    if (!then.empty()) {
        std::uintptr_t made = 0;
        for (const auto& p : ue.fields(function))
            if (p.name == "ReturnValue" && p.type == "ObjectProperty" && p.offset >= 0 && static_cast<std::size_t>(p.offset) + 8 <= params.size())
                std::memcpy(&made, params.data() + p.offset, 8);
        const std::uintptr_t next = made ? calls::findFunction(ue, ue.classOf(made), then) : 0;
        if (!next)
            return command.function + " gave nothing to call " + then + " on";
        return objects::callBare(ue, *g_host, made, next);
    }
    if (result)
        showReturn(ue, function, params, *result);
    return {};
}

// The show values, read again on the holder's thread; one read waiting at most.
void readShown()
{
    if (!g_manifest || g_manifest->shows.empty() || g_readQueued.exchange(true))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (!objects::settled(*g_host, pawn)) { // "..." until then
            g_readQueued = false;
            return;
        }
        std::vector<std::string> values;
        for (const xm::ManifestCommand& show : g_manifest->shows) {
            std::string value = "-";
            if (const std::string failed = runCommand(ue, show, &value, pawn); !failed.empty())
                say("character: " + show.label + ": " + failed);
            values.push_back(value);
        }
        {
            const std::lock_guard lock(g_shownLock);
            g_shown = std::move(values);
        }
        g_readQueued = false;
    });
}

// A TMap's elements, {key, value, hash links}, with an 8-byte key and a value of at most 8 bytes: both maps read below
// (RowMap, FName -> row; a row's ingredients, object -> int32) are laid out so.
constexpr std::uintptr_t kMapElementBytes = 24;
constexpr std::uintptr_t kMapValueAt = 8;
// Caps on counts read from the game: a count read wrongly would otherwise walk far into memory.
constexpr std::int32_t kMostRecipes = 1000;
constexpr std::int32_t kMostIngredients = 64;

// The recipe table's rows, read from its object: none when the table or its row structure is not there.
struct RecipeRows {
    std::uintptr_t rows = 0;          // RowMap's elements
    std::int32_t count = 0;           // and how many
    bool read = false;                // false if RowMap could not be read
    std::int32_t ingredientsAt = -1;  // the ingredients map in a row, -1 if the row structure has none
};
std::optional<RecipeRows> recipeRows(const xm::unreal::Reader& ue, std::uintptr_t object, const xm::ManifestRecipes& line)
{
    const std::int32_t tableAt = object ? ue.offsetOf(ue.classOf(object), line.table) : -1;
    std::uintptr_t table = 0;
    if (tableAt < 0 || !readGame(object + static_cast<std::uintptr_t>(tableAt), &table, 8) || !table)
        return std::nullopt;
    const std::uintptr_t tableClass = ue.classOf(table);
    const std::int32_t rowStructAt = tableClass ? ue.offsetOf(tableClass, "RowStruct") : -1;
    std::uintptr_t rowStruct = 0;
    if (rowStructAt < 0 || !readGame(table + static_cast<std::uintptr_t>(rowStructAt), &rowStruct, 8) || !rowStruct)
        return std::nullopt;
    RecipeRows found{.ingredientsAt = ue.offsetOf(rowStruct, line.ingredients)};
    // RowMap is not reflected: a TMap<FName, uint8*> right after RowStruct, the row its element's value.
    const std::uintptr_t rowMap = table + static_cast<std::uintptr_t>(rowStructAt) + 8;
    found.read = readGame(rowMap, &found.rows, 8) && readGame(rowMap + 8, &found.count, 4);
    return found;
}

// Adds to `missing` the item definitions a row's ingredients map (object -> how many) asks more of than is carried.
void addMissing(const xm::unreal::Reader& ue, std::uintptr_t map, std::unordered_map<std::uintptr_t, int>& carried,
                std::unordered_set<std::uintptr_t>& missing)
{
    std::uintptr_t elements = 0;
    std::int32_t used = 0;
    if (!readGame(map, &elements, 8) || !readGame(map + 8, &used, 4))
        return;
    for (std::int32_t e = 0; e < used && e < kMostIngredients; ++e) {
        const std::uintptr_t element = elements + kMapElementBytes * static_cast<std::uintptr_t>(e);
        std::uintptr_t definition = 0;
        std::int32_t needed = 0;
        if (readGame(element, &definition, 8) && definition && ue.itemOf(definition) &&
            readGame(element + kMapValueAt, &needed, 4) && carried[definition] < needed)
            missing.insert(definition);
    }
}

// The item definitions the recipes line's recipes ask more of than the player carries (the herbalist's), each recipe on
// its own: one ingredient short for one of them makes it missing. The function returns the known recipes as indices
// into the table its object holds; each row has a map, item definition -> how many. None when it cannot be asked yet
// (no recipes line or inventory, the object not there, what the player carries not read).
std::optional<std::unordered_set<std::uintptr_t>> missingIngredients(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    std::unordered_set<std::uintptr_t> missing;
    const auto& line = g_manifest ? g_manifest->recipes : std::nullopt;
    if (!line || !g_inventory)
        return std::nullopt;
    const std::uintptr_t object = commandObject(ue, line->objectClass, pawn);
    if (object && objects::isDefault(ue, object)) {
        g_commandObjects.erase(line->objectClass); // only the default yet: the live one looked for at the next ask
        return std::nullopt;
    }
    const auto table = recipeRows(ue, object, *line);
    if (!table)
        return std::nullopt;
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), line->function);
    std::unordered_map<std::uintptr_t, int> carried;
    g_inventory->refresh(); // read again for the next time (the handle model reads only while asked)
    for (const auto& item : g_inventory->carried())
        carried[item.definition] += item.count;
    if (!g_inventory->carriedRead())
        return std::nullopt; // not read yet: every ingredient would seem missing (and the game's call is not made for nothing)
    std::vector<std::uint8_t> params;
    if (!function || table->ingredientsAt < 0 || !table->read ||
        !objects::callFilled(ue, *g_host, object, function, {}, params).empty())
        return std::nullopt;
    // shortcut: the returned array is the game's allocation and is never freed (4 bytes per recipe, every 30 s while the
    // herbalist is on); free it through the engine's allocator if a session ever runs long enough to matter.
    for (const auto& field : ue.fields(function)) {
        const auto array = field.name == "ReturnValue" && field.type == "ArrayProperty" ? calls::arrayIn(params, field.offset) : std::nullopt;
        if (!array)
            continue;
        for (std::int32_t k = 0; k < array->count && k < kMostRecipes; ++k) {
            std::int32_t index = -1;
            std::uintptr_t row = 0;
            if (!readGame(array->data + 4 * static_cast<std::uintptr_t>(k), &index, 4) || index < 0 || index >= table->count ||
                !readGame(table->rows + kMapElementBytes * static_cast<std::uintptr_t>(index) + kMapValueAt, &row, 8) || !row)
                continue;
            addMissing(ue, row + static_cast<std::uintptr_t>(table->ingredientsAt), carried, missing);
        }
    }
    return missing;
}

// The byte the manifest's drawn= names, as the game has it now; none without that line or its live object. The holder's
// thread only.
std::optional<std::uint8_t> drawnNow(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!g_manifest->drawn)
        return std::nullopt;
    const xm::DrawnValue& line = *g_manifest->drawn;
    const std::uintptr_t object = liveObject(ue, line.objectClass, pawn);
    const std::int32_t offset = object ? ue.offsetOf(ue.classOf(object), line.field) : -1;
    std::uint8_t value = 0;
    if (offset < 0 || !readGame(object + static_cast<std::uintptr_t>(offset + line.byte), &value, 1))
        return std::nullopt;
    return value;
}

// The call lines of a button from `from` (an index in g_manifest->calls), on the holder's thread: every line with its
// label, in the manifest's order (one button for a game function called on several places); the first that fails
// stops the others. A wait line hands the rest to a thread that runs them that much later (the holder's thread, the
// game's calls with it, never waits). `again`: given again by itself, nothing said on screen, and not over a weather the
// story brings (drawn=: given once the game draws one of its own after it).
void runCallsFrom(const xm::ManifestCommand* command, std::size_t from, bool again)
{
    g_holder->run([command, from, again](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (const auto now = again && from == 0 ? drawnNow(ue, pawn) : std::nullopt; now && !g_manifest->drawn->covers(*now))
            return;
        const stops::Lift lift; // a button may need what a switch stops: the next phase while the clock is frozen
        const std::vector<xm::ManifestCommand>& calls = g_manifest->calls;
        for (std::size_t i = from; i < calls.size(); ++i) {
            const xm::ManifestCommand& line = calls[i];
            if (line.label != command->label)
                continue;
            if (line.waits()) {
                std::thread([command, again, next = i + 1, wait = std::chrono::milliseconds(std::stoi(line.function))] {
                    std::this_thread::sleep_for(wait);
                    runCallsFrom(command, next, again);
                }).detach();
                return;
            }
            if (const std::string failed = runCommand(ue, line, nullptr, pawn); !failed.empty()) {
                say("character: " + line.label + ": " + failed);
                if (!again)
                    g_host->notify(xm::trf("Could not do it: {}", xm::tr(line.label.c_str())).c_str());
                return;
            }
        }
        if (!again)
            g_host->notify(xm::tr(command->label.c_str()));
    });
}

void runPicked(void* user, bool again)
{
    runCallsFrom(static_cast<const xm::ManifestCommand*>(user), 0, again);
    readShown(); // after the call, in the holder's order
}

void runCharacterCall(void* user)
{
    runPicked(user, false);
}

// Something the choice row's thread asks of the holder again and again: at most once a second, one request waiting at
// most, the answer coming for the next look. Never freed (the holder answers later).
class SteadyAsk {
public:
    template <typename Read>
    void look(Read read)
    {
        constexpr long long kEveryMs = 1000;
        const long long now = xm::modules::nowMs();
        if (now < next_ || asked_.exchange(true))
            return;
        next_ = now + kEveryMs;
        g_holder->run([this, read](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            read(ue, pawn);
            asked_ = false;
        });
    }

private:
    std::atomic<bool> asked_ = false;
    long long next_ = 0; // the asking thread only
};

// The world the player is in, as the holder last saw it: its character, by address and name (a new one may take the
// address of the last).
std::uint64_t worldNow()
{
    static std::atomic<std::uint64_t> world = 0;
    static SteadyAsk ask;
    ask.look([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        world = std::hash<std::string>{}(std::format("{:X} {}", pawn, ue.nameOf(pawn)));
    });
    return world;
}

// Whether the game has drawn another weather than the option's (its command's last argument), as the holder last read it
// (the manifest's drawn=), each reading answered once. A number out of the range is not a
// weather to undo (a storm the story brings).
bool drawnAnother(void* user)
{
    constexpr int kNothing = -1;
    static std::atomic<int> drawn = kNothing;
    static SteadyAsk ask;
    ask.look([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (const auto value = drawnNow(ue, pawn); value && g_manifest->drawn->covers(*value))
            drawn = *value;
    });
    const int value = drawn.exchange(kNothing);
    const std::vector<std::string>& args = static_cast<const xm::ManifestCommand*>(user)->args;
    return value != kNothing && !args.empty() && args.back() != std::to_string(value);
}

// The module's own switches, by label: one greyed out by an unavailable line is also turned off.
std::unordered_map<std::string, bool*> g_switchesByLabel;
// A value's or an effect's label -> the text of the switch that holds it (several labels may share one).
std::unordered_map<std::string, std::string> g_switchTextOf;
// Switches without a row of their own, and the switch they follow: values grouped under one text ("Super damage").
std::vector<std::pair<bool*, bool*>> g_followers;

// Scale lines' switches, and the factor each follows: on while it is off ×1 (at ×1 the game keeps its own number).
struct Scaled {
    float* factor; // its choice's (factor_rows)
    bool* follower;
    float step; // the range's: how far off 1 counts as off it (xm::offOne)
};
std::vector<Scaled> g_scaled;
// A regen's choice of rates: its switch on while a rate is chosen (not Off).
struct Rated {
    float* percent; // its choice's (factor_rows::addRates): 0 when Off
    bool* follower;
};
std::vector<Rated> g_rated;

// Keeps each grouped switch as its row's switch, and each scale's as its factor says, ten times a second, on a thread
// of its own.
void followSwitches()
{
    if (g_followers.empty() && g_scaled.empty() && g_rated.empty())
        return;
    std::thread([] {
        for (;; Sleep(100)) {
            for (const auto& [leader, follower] : g_followers)
                std::atomic_ref(*follower).store(std::atomic_ref(*leader).load());
            for (const auto& [factor, follower, step] : g_scaled)
                std::atomic_ref(*follower).store(xm::offOne(std::atomic_ref(*factor).load(), step));
            for (const auto& [percent, follower] : g_rated)
                std::atomic_ref(*follower).store(std::atomic_ref(*percent).load() > 0.0f);
        }
    }).detach();
}

std::atomic<bool> g_worldPlayed{false}; // the world shown stays and is not the title's (watchWorld): the overlay waits for it

// The world the engine's game viewport shows, read from memory once a second on a thread of its own (no game function
// called, the holder left alone: Reader::viewportWorld): told to calls::worldSettled, so that a load is seen when it
// happens and not at the next blocking load's ask; and, with a title world ("MainMenu"), the title screen told to the
// menu for its logo.
void watchWorld(std::string titleWorld)
{
    std::thread([titleWorld = std::move(titleWorld)] {
        constexpr DWORD kLookEveryMs = 1000;
        constexpr DWORD kNoTableYetMs = 5000; // the object table not made yet: looked for again after this
        std::optional<xm::unreal::Reader> ue;
        xm::modules::TitleState title;
        for (;; Sleep(kLookEveryMs)) {
            if (!ue && !(ue = xm::unreal::attach(readGame, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))))) {
                Sleep(kNoTableYetMs);
                continue;
            }
            const bool settled = calls::worldSettled(*ue);
            const std::uintptr_t world = ue->viewportWorld();
            if (world && !titleWorld.empty()) // none yet: nothing said
                title.tell(g_host, ue->nameOf(world) == titleWorld);
            g_worldPlayed = settled && !xm::modules::g_titleShown;
        }
    }).detach();
}

// The manifest's unavailable lines, checked every second on the holder's thread: greyed out with their reason while true.
void watchConditions()
{
    if (!g_manifest || g_manifest->conditions.empty())
        return;
    std::thread([] {
        std::vector<int> greyed(g_manifest->conditions.size(), -1); // unknown, then 0 or 1
        // One check waiting at most: the holder keeps requests during loads, and stops if the game is not Unreal.
        std::atomic<bool> queued = false;
        for (;; Sleep(1000))
            if (!queued.exchange(true))
            g_holder->run([&greyed, &queued](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                for (std::size_t i = 0; i < g_manifest->conditions.size() && objects::settled(*g_host, pawn); ++i) {
                    const xm::ManifestCondition& condition = g_manifest->conditions[i];
                    std::string value;
                    const xm::ManifestCommand probe{condition.label, condition.objectClass, condition.function, {}};
                    if (const std::string failed = runCommand(ue, probe, &value, pawn); !failed.empty()) {
                        if (greyed[i] != 0)
                            say("unavailable " + condition.label + ": " + failed); // logged once, then treated as false
                        value.clear();
                    }
                    const bool now = !value.empty() && value != "0" && value != xm::tr("No") && value != "-";
                    if (static_cast<int>(now) == greyed[i])
                        continue;
                    greyed[i] = now;
                    g_host->unavailable(condition.label.c_str(), now ? condition.reason.c_str() : nullptr);
                    if (const auto found = g_switchesByLabel.find(condition.label); now && found != g_switchesByLabel.end())
                        std::atomic_ref(*found->second).store(false);
                }
                queued = false;
            });
    }).detach();
}

// A show line's value as last read; asks a new read at most once a second (drawn each frame).
void shownValue(void* user, char* buffer, std::size_t size)
{
    static std::atomic<long long> asked = 0;
    if (const long long now = GetTickCount64(); now - asked.load() > 1000) {
        asked = now;
        readShown();
    }
    const std::size_t index = reinterpret_cast<std::uintptr_t>(user);
    const std::lock_guard lock(g_shownLock);
    std::snprintf(buffer, size, "%s", index < g_shown.size() ? g_shown[index].c_str() : "...");
}

// The game's speed, from the World page: the menu changes the choice on its thread, the holder reads it on its own.
float g_speed = xm::modules::kSpeedNormal;
// Free camera and photo mode, from the World page.
bool g_freeCamera = false;
bool g_fly = false;
bool g_freezeWorld = false;
bool g_hideInterface = false;

// What this game version lacks of the inventory, greyed out where the menu shows it.
void reportMissing(const std::vector<std::string>& features)
{
    for (const std::string& feature : features) {
        say("not available in this game version: " + feature);
        if (feature == "Add items") {
            g_host->unavailable("Add items", kMissing); // the page's entry
            g_host->unavailable("Add", kMissing);       // its command, and the inventory's
        } else if (feature == "Gold") {
            g_host->unavailable(g_goldLabel.c_str(), kMissing);
        } else if (feature == "Remove") {
            g_host->unavailable("Remove", kMissing);
        } // "Item pictures": tiles keep their letter, nothing to grey
    }
}

// Nothing to show yet (no game loaded, catalog being read): says so with the menu's spinner. False then.
bool ready(PwPage* page, const char* icon, const std::string& subtitle)
{
    const std::string status = g_inventory->status();
    g_host->decorate(page, icon, status.empty() ? subtitle.c_str() : "");
    if (!status.empty())
        g_host->loading(page, status.c_str());
    return status.empty();
}

// The pictures of the tiles on screen asked first (those of the first tiles as the page opens), then a few rows more:
// `before` is the list its last fill showed, `now` this one. Those still to come are said by a small spinner.
template <class Items>
void askPictures(PwPage* page, const Items& before, const Items& now)
{
    std::vector<std::uintptr_t> definitions;
    for (const std::size_t tile : objects::shownTiles(*g_host, page))
        if (tile < before.size())
            definitions.push_back(before[tile].definition);
    for (std::size_t i = 0, first = definitions.empty() ? std::min(objects::kShownTiles, now.size()) : 0; i < first; ++i)
        definitions.push_back(now[i].definition);
    if (const std::size_t left = g_inventory->wantIcons(definitions, true))
        g_host->loading(page, xm::later("Loading pictures {}/{}", definitions.size() - left, definitions.size()).c_str());
}

// An item's text in the grid: its details, then the game's description, a blank line between.
std::string described(const std::string& details, const std::string& description)
{
    return details.empty() || description.empty() ? details + description : details + "\n\n" + description;
}

void fillCarried(PwPage* page, void*)
{
    const auto before = std::exchange(g_carried, g_inventory->carried());
    if (!ready(page, "inventory", xm::later("Items carried: {}", g_carried.size())))
        return;
    g_inventory->refresh();
    if (!g_inventory->carriedRead()) {
        g_host->decorate(page, "inventory", "");
        g_host->loading(page, "Reading the items carried");
        return;
    }
    // Filed under their catalog category, found by title: the carried list does not say. Their details by definition.
    std::unordered_map<std::string, std::string> categories;
    std::unordered_map<std::uintptr_t, std::string> details;
    std::unordered_set<std::uintptr_t> unique;
    for (const auto& item : g_inventory->catalog()) {
        categories.emplace(item.title, item.category);
        details.emplace(item.definition, item.details);
        if (item.unique)
            unique.insert(item.definition);
    }
    for (const auto& item : g_carried) {
        const auto found = categories.find(item.title);
        // A unique item the game cannot take back: nothing to do with it, it is owned.
        const bool owned = !item.locked && unique.contains(item.definition) && !g_inventory->removable(item);
        g_host->tile(page, item.title.c_str(), found == categories.end() ? xm::tr("Other items") : found->second.c_str(),
                     std::format("x {}", item.count).c_str(), item.locked ? xm::tr("KEPT") : owned ? xm::tr("OWNED") : "", item.locked || owned);
        g_host->image(page, reinterpret_cast<void*>(g_inventory->icon(item.definition)));
        const auto detail = details.find(item.definition);
        g_host->describe(page, described(detail == details.end() ? "" : detail->second, g_inventory->description(item.definition)).c_str());
    }
    askPictures(page, before, g_carried);
}

// More of the items carried: their catalog entry, found by definition (the same object in every model), or by title.
void addCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    const auto catalog = g_inventory->catalog();
    for (size_t i = 0; i < count; ++i) {
        const auto& item = g_carried[tiles[i]];
        auto found = std::ranges::find(catalog, item.definition, &xm::unreal::CatalogItem::definition);
        if (found == catalog.end())
            found = std::ranges::find(catalog, item.title, &xm::unreal::CatalogItem::title);
        if (found != catalog.end() && found->unique)
            g_host->notify(xm::trf("{} is unique: it is owned already", item.title).c_str());
        else if (found != catalog.end())
            g_inventory->add(*found, quantity);
        else
            g_host->notify(xm::trf("{} is not in the catalog: it cannot be added", item.title).c_str());
    }
}

void removeCarried(void*, const size_t* tiles, size_t count, int quantity)
{
    for (size_t i = 0; i < count; ++i)
        g_inventory->remove(g_carried[tiles[i]], quantity);
}

void fillCatalog(PwPage* page, void*)
{
    const auto before = std::exchange(g_catalog, g_inventory->catalog());
    if (!ready(page, "add", xm::later("Items in the catalog: {}", g_catalog.size())))
        return;
    std::unordered_map<std::string, int> owned, titles;
    std::unordered_set<std::uintptr_t> carried; // by definition: two items may share a title
    for (const auto& item : g_inventory->carried()) {
        owned[item.title] += item.count;
        carried.insert(item.definition);
    }
    for (const auto& item : g_catalog)
        ++titles[item.title];
    for (const auto& item : g_catalog) {
        // Several items can share a title ("Scimitar"): the end of their tag tells them apart.
        const std::string label = titles[item.title] > 1 ? std::format("{} ({})", item.title, item.tag.substr(item.tag.rfind('.') + 1)) : item.title;
        const auto found = owned.find(item.title);
        // A unique item carried already: shown, not added again.
        const bool had = item.unique && carried.contains(item.definition);
        g_host->tile(page, label.c_str(), item.category.c_str(), found == owned.end() ? "" : std::format("x {}", found->second).c_str(),
                     had ? xm::tr("OWNED") : "", had);
        g_host->image(page, reinterpret_cast<void*>(g_inventory->icon(item.definition)));
        g_host->describe(page, described(item.details, g_inventory->description(item.definition)).c_str());
    }
    askPictures(page, before, g_catalog);
}

void addCatalog(void*, const size_t* tiles, size_t count, int quantity)
{
    for (size_t i = 0; i < count; ++i)
        g_inventory->add(g_catalog[tiles[i]], g_catalog[tiles[i]].unique ? 1 : quantity); // a unique item: one
}

// The World page, in every game whose functions can be called: the game's speed (Unreal's own), positions, and photo
// mode: the world almost stopped (the engine's pause would stop the free camera too), the camera free, the game's
// interface hidden.
void addWorldPage(const PwHost* host, const std::string& exe, int processEventSlot, std::optional<xm::ManifestMarker> marker,
                  bool inputSettingsKeys, bool lettersByPlace, bool enhancedLettersTyped)
{
    PwPage* world = host->page(host->root, "World");
    host->decorate(world, "world", "");
    rows::showWorld(world, true); // the values the manifest's world lines name, first
    xm::modules::addSpeedRow(host, world, &g_speed);
    g_switchesByLabel[xm::modules::kMenuPausesLabel] = &xm::modules::g_menuPauses;
    positions::MarkerSet isSet;
    if (marker && !marker->isSetFunction.empty())
        isSet = [check = xm::ManifestCommand{"", marker->isSetClass, marker->isSetFunction, marker->isSetArgs}](
                    const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            std::string result;
            // A bool comes back as the menu shows it.
            return runCommand(ue, check, &result, pawn).empty() && result == xm::tr("Yes");
        };
    positions::add(*host, *g_holder, world, xm::modules::gameFile("teleport", exe), std::move(marker),
                   std::move(isSet));
    rows::showWorld(world, false); // the manifest's world lines: buttons and switches
    host->toggle(world, "Free camera", &g_freeCamera);
    g_switchesByLabel["Free camera"] = &g_freeCamera;
    host->describe(world, "The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, crouch down, sprint faster), Page Up and Down zoom.");
    host->toggle(world, "Freeze the world", &g_freezeWorld);
    g_switchesByLabel["Freeze the world"] = &g_freezeWorld;
    host->describe(world, "Time almost stops; the free camera still moves. For photos.");
    host->toggle(world, "Hide the interface", &g_hideInterface);
    g_switchesByLabel["Hide the interface"] = &g_hideInterface;
    host->describe(world, "The game's own interface, given back as it was when switched off.");
    host->toggle(world, "Fly", &g_fly);
    g_switchesByLabel["Fly"] = &g_fly;
    host->describe(world, "The character flies with the game's own keys: moving along the view, jump (or E) up, crouch (or Q) down, sprint faster.");
    camera::start({&g_freeCamera, &g_hideInterface, &g_fly}, processEventSlot,
                  {[] { return g_host->menuOpen(); }, [](bool hold) { g_host->holdInput(hold); },
                   [](long& dx, long& dy) { g_host->pointerMotion(&dx, &dy); }, host->window(), say,
                   [](const std::string& text) { g_host->notify(text.c_str()); }},
                  inputSettingsKeys, lettersByPlace, enhancedLettersTyped);
    g_holder->holdSpeed([] {
        const bool frozen = std::atomic_ref(g_freezeWorld).load(std::memory_order_relaxed);
        return frozen ? xm::modules::kSpeedPaused : xm::modules::speedWanted(g_host, g_speed);
    });
}

// The picture, on the menu's own page (Pausewand), in every Unreal game. Unreal's own fields, the same everywhere:
// cameras no longer keep their aspect ratio (the black bars), and the vertical view is kept, so a wider screen sees
// more to the sides; watched, as cutscenes make their cameras anew. Then the field of view.
void addPictureRows(const PwHost* host, const std::vector<xm::ManifestSet>& fovs)
{
    PwPage* own = host->page(host->root, "Pausewand"); // the menu's own, made before the modules start
    const std::string bars = "Remove black bars";
    sets::add(host,
              {{bars, "CameraComponent", "bConstrainAspectRatio", "false", true},
               {bars, "CameraComponent", "bOverrideAspectRatioAxisConstraint", "true", true}, // UE5
               {bars, "CameraComponent", "AspectRatioAxisConstraint", "0", true},             // AspectRatio_MaintainYFOV
               {bars, "PlayerCameraManager", "bDefaultConstrainAspectRatio", "false", true},
               {bars, "LocalPlayer", "AspectRatioAxisConstraint", "0", true}},
              own);
    host->describe(own, descriptions::of(bars, "For a wide screen: the picture fills it, in game and in cutscenes; the view widens instead of being cut."));
    fov::start(host, *g_holder, fovs);
}

// The Player page: a switch per value or effect the holder keeps, then the character's values and the game functions the
// manifest names (show and call lines). Switches the character lacks are greyed out, and given back once found.
// The values that can be held: one with a maximum or a number. A scale's or a chosen rate's points to its factor, one per
// label: 1 (the game's own) or Off at first.
std::vector<xm::ManifestValue> heldValues(const xm::Manifest& manifest)
{
    static std::deque<float> factors; // the values point to them
    std::unordered_map<std::string, float*> factorOf;
    std::vector<xm::ManifestValue> values;
    for (const xm::ManifestValue& value : manifest.values) {
        if (value.maxField.empty() && !value.constant)
            continue;
        values.push_back(value);
        if (!value.scale && value.regen.size() <= 1)
            continue;
        const auto [at, made] = factorOf.emplace(value.label, nullptr);
        if (made)
            at->second = &factors.emplace_back(value.scale ? 1.0f : 0.0f);
        values.back().source = at->second;
    }
    return values;
}

// The manifest's show and call lines, on the player's page.
void addCharacterLines(const PwHost* host, PwPage* page, const xm::Manifest& manifest)
{
    // The character's values and the game functions the manifest names: on this page too.
    if (manifest.processEventSlot >= 0 && (!manifest.shows.empty() || !manifest.calls.empty() || !manifest.conditions.empty())) {
        g_manifest = &manifest;
        for (std::size_t i = 0; i < g_manifest->shows.size(); ++i)
            host->info(page, g_manifest->shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
        std::unordered_set<std::string> buttons; // call lines with the same label: one button
        for (const xm::ManifestCommand& call : g_manifest->calls) {
            if (!buttons.insert(call.label).second)
                continue;
            host->action(page, call.label.c_str(), runCharacterCall, const_cast<xm::ManifestCommand*>(&call));
            host->describe(page, descriptions::of(call.label, "Through the game's own function: its interface and saves follow."));
        }
    }
}

void addGoldRow(const PwHost* host, PwPage* page, const xm::Manifest& manifest)
{
    // Gold, through the inventory made in addInventory (before the menu can be opened): an amount, 1,000 at first, added
    // at each Enter; one typed instead is kept, in the player's files, for the next times. A negative one takes gold
    // away, when the game's function allows it.
    if (manifest.inventory && manifest.processEventSlot >= 0 && !manifest.inventory->gold.function.empty()) {
        g_goldLabel = xm::syntax::goldLabel(manifest.currency);
        xm::modules::addAmountRow(host, page, g_goldLabel.c_str(), xm::modules::gameFile("gold", manifest.exe), xm::modules::kFirstAmount,
                                  xm::syntax::goldHelp(manifest.currency), [](int count) { g_inventory->addGold(count); });
    }
}

// The switches the character lacks, greyed out; one found again after a load is given back.
void greyOutMissing(const std::vector<std::string>& labels)
{
    static std::vector<std::string> greyed;
    for (const std::string& switchLabel : greyed)
        g_host->unavailable(switchLabel.c_str(), nullptr);
    greyed.clear();
    for (const std::string& label : labels) {
        const auto text = g_switchTextOf.find(label); // as the switches are named
        greyed.push_back(text != g_switchTextOf.end() ? text->second : "Infinite " + label);
        say("not available in this game version: " + greyed.back());
        g_host->unavailable(greyed.back().c_str(), kMissing);
    }
}

PwPage* addPlayerPage(const PwHost* host, const xm::Manifest& manifest)
{
    const std::vector<xm::ManifestValue> values = heldValues(manifest);
    const auto effects = manifest.processEventSlot >= 0 ? manifest.effects : std::vector<xm::ManifestEffect>{};
    const auto switches = g_holder->replace(values, effects, manifest.processEventSlot);

    PwPage* page = xm::modules::playerPage(host, manifest.game, manifest.sections);
    // From the top: what the character has (show lines), what can be done once (call lines, gold), then the switches.
    addCharacterLines(host, page, manifest);
    addGoldRow(host, page, manifest);
    std::unordered_map<std::string, bool*> shown; // a switch's text -> the switch its row drives
    std::unordered_set<const float*> factorShown;
    for (std::size_t i = 0; i < switches.size(); ++i) {
        const bool value = i < values.size();
        if (value && values[i].scale) { // a factor's row, once per label; its switch follows it
            float* factor = const_cast<float*>(values[i].source);
            const xm::ManifestValue::Scale& scale = *values[i].scale;
            g_scaled.push_back({factor, switches[i], static_cast<float>(scale.step)});
            g_switchTextOf[values[i].label] = values[i].label; // a field missing: its factor's row is greyed out
            if (!factorShown.insert(factor).second)
                continue;
            if (scale.slider)
                factor_rows::addSlider(host, page, values[i].label, factor, scale.lowest, scale.highest, scale.step);
            else
                factor_rows::add(host, page, values[i].label, factor,
                                 scale.factors.empty() ? xm::modules::rangeFactors(scale.lowest, scale.highest, scale.step) : scale.factors);
            continue;
        }
        if (value && values[i].regen.size() > 1) { // a choice of rates, once per label; its switch follows it
            float* percent = const_cast<float*>(values[i].source);
            g_rated.push_back({percent, switches[i]});
            g_switchTextOf[values[i].label] = values[i].label;
            if (factorShown.insert(percent).second)
                factor_rows::addRates(host, page, values[i].label, percent, values[i].regen);
            continue;
        }
        const std::string& label = value ? values[i].label : effects[i - values.size()].label;
        // In English: the menu translates the phrase when it knows it ("Infinite Health": "Santé infinie"), and keeps the
        // player's choice under this name whatever the language.
        const std::string text = value ? values[i].switchText() : effects[i - values.size()].switchText();
        g_switchTextOf[label] = text;
        // Lines with the same text share the first one's row: their switches follow it.
        if (const auto first = shown.find(text); first != shown.end()) {
            g_followers.emplace_back(first->second, switches[i]);
            continue;
        }
        shown.emplace(text, switches[i]);
        host->toggle(page, text.c_str(), switches[i]);
        g_switchesByLabel[text] = switches[i]; // an unavailable line greys it out and turns it off
        const bool whole = value ? values[i].whole : effects[i - values.size()].whole;
        if (descriptions::g_byLabel.contains(text))
            host->describe(page, descriptions::of(text, ""));
        else
            host->describe(page, (whole ? std::string("The game keeps this while it is on.")
                                  : value ? xm::later("Keeps {} at its maximum.", label)
                                          : xm::later("Removes {} as soon as it comes back.", label))
                                     .c_str());
    }
    followSwitches();
    g_holder->onMissing(greyOutMissing);
    return page;
}

// The game's version as it shows it: the project's version (GeneralProjectSettings.ProjectVersion, "1.2.0"), read once
// through the holder, for the menu's bottom right corner. Nothing when the project gives none.
void tellGameVersion(const PwHost* host)
{
    if (!PW_HAS(host, gameVersion))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t) {
        for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
            const std::uintptr_t settings = ue.object(i);
            if (!settings || ue.nameOf(settings) != "Default__GeneralProjectSettings")
                continue;
            const std::int32_t at = ue.offsetOf(ue.classOf(settings), "ProjectVersion");
            std::uint8_t text[objects::kFStringBytes] = {};
            constexpr std::int32_t kLongest = 63;
            const std::string version = at >= 0 && g_host->read(settings + static_cast<std::uintptr_t>(at), text, sizeof(text))
                                            ? objects::stringOf(*g_host, text, kLongest)
                                            : std::string{};
            if (!version.empty()) {
                g_host->gameVersion(version.c_str());
                say("game version " + version);
            }
            return;
        }
    });
}

// The last word with a digit of a text the game shows ("Some Game - 1.08": "1.08", "(v1.08)": "v1.08"); "" without
// one (a widget's placeholder, "Text Block", before the game fills it).
std::string versionIn(const std::string& shown)
{
    std::string last;
    std::istringstream words(shown);
    for (std::string word; words >> word;)
        if (std::ranges::any_of(word, [](char c) { return c >= '0' && c <= '9'; }))
            last = word;
    const auto edge = [](char c) { return !std::isalnum(static_cast<unsigned char>(c)); };
    while (!last.empty() && edge(last.back()))
        last.pop_back();
    while (!last.empty() && edge(last.front()))
        last.erase(0, 1);
    return last;
}

// The text of an object's FText or FString field, declared in its class `structure` or a parent; "" for another type.
std::string textField(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t structure, const std::string& name)
{
    const std::optional<xm::unreal::Field> found = objects::fieldOf(ue, structure, name);
    if (!found)
        return {};
    const std::uintptr_t address = object + static_cast<std::uintptr_t>(found->offset);
    if (found->type == "TextProperty")
        return objects::textOf(ue, *g_host, address);
    std::uint8_t text[objects::kFStringBytes] = {};
    if (found->type == "StrProperty" && g_host->read(address, text, sizeof(text)))
        return objects::stringOf(*g_host, text, 255);
    return {};
}

// The version a manifest's version line points at (a text of the game's main menu, made a moment after the game
// starts): looked for every kLookMs for kLookingMs, then told in place of the project's.
void tellShownVersion(const PwHost* host, const std::pair<std::string, std::string>& where)
{
    constexpr DWORD kLookMs = 3000;       // between two looks: a walk of the whole object table each
    constexpr DWORD kLookingMs = 120000;  // then given up: a game whose menu never shows it keeps the project's
    if (!PW_HAS(host, gameVersion))
        return;
    const std::size_t colon = where.first.find(':');
    const std::string objectClass = where.first.substr(0, colon);
    const std::string objectName = colon == std::string::npos ? std::string{} : where.first.substr(colon + 1);
    std::thread([objectClass, objectName, field = where.second] {
        auto told = std::make_shared<std::atomic<bool>>(false);
        auto waiting = std::make_shared<std::atomic<bool>>(false); // a look queued, not run yet (no character): not another
        for (DWORD waited = 0; waited < kLookingMs && !*told; waited += kLookMs) {
            Sleep(kLookMs);
            if (waiting->exchange(true))
                continue;
            g_holder->run([=](const xm::unreal::Reader& ue, std::uintptr_t) {
                std::unordered_map<std::uintptr_t, bool> ofClass; // the class test once per class, as the set lines do
                for (std::size_t i = 0, count = ue.objectCount(); i < count && !*told; ++i) {
                    const std::uintptr_t object = ue.object(i);
                    if (!object)
                        continue;
                    const std::uintptr_t structure = ue.classOf(object);
                    auto kind = ofClass.find(structure);
                    if (kind == ofClass.end())
                        kind = ofClass.emplace(structure, ue.isA(object, objectClass)).first;
                    // Not a default object, nor a widget blueprint's template (its widget tree's outer: the class).
                    if (!kind->second || objects::isDefault(ue, object) ||
                        (!objectName.empty() && ue.nameOf(object) != objectName) || ue.isClass(ue.outerOf(ue.outerOf(object))))
                        continue;
                    const std::string shown = textField(ue, object, structure, field);
                    const std::string version = versionIn(shown);
                    if (version.empty())
                        continue;
                    g_host->gameVersion(version.c_str());
                    say(std::format("game version {} (shown: {})", version, shown));
                    *told = true;
                }
                *waiting = false;
            });
        }
    }).detach();
}

// The inventory pages (items carried, items to add), when the manifest has an inventory and game functions can be
// called. The gold action on the Player page uses it.
void addInventory(const PwHost* host, const xm::Manifest& manifest)
{
    if (manifest.inventory && manifest.processEventSlot < 0)
        say("inventory ignored: the manifest gives no processevent slot");
    if (manifest.inventory && manifest.processEventSlot >= 0) {
        g_inventory = new xm::unreal::Inventory(
            gameAccess(), [](const std::string& text) { g_host->notify(text.c_str()); },
            [&] {
                xm::ManifestInventory inventory = *manifest.inventory;
                inventory.currency = manifest.currency;
                return inventory;
            }(),
            manifest.processEventSlot);
        // A game that cannot take an item back (a listed catalog without a remove line): no Remove button.
        xm::modules::addGrid(host, "Inventory", "Add", "inventory", fillCarried, addCarried,
                             manifest.inventory->takesBack() ? removeCarried : nullptr);
        xm::modules::addGrid(host, "Add items", "Add", "add", fillCatalog, addCatalog);
        g_inventory->onMissing(reportMissing);
        g_inventory->onIcon([](std::uintptr_t texture) { g_host->keep(reinterpret_cast<void*>(texture)); });
        // The titles and descriptions read last time: the catalog is ready in a moment rather than half a minute.
        if (PW_HAS(g_host, fileWrite)) {
            static constexpr const char* kCache = "cache/inventory.txt";
            const std::optional<std::string> saved = xm::modules::stored(g_host, kCache);
            g_inventory->useCache(saved.value_or(""), [hadCache = saved.has_value()](const std::string& text) {
                // Cleared by the player since (the Pausewand page): the texts taken from it are not written back.
                if (!hadCache || xm::modules::stored(g_host, kCache))
                    g_host->fileWrite(kCache, text.data(), text.size());
            });
        }
        g_inventory->start();
    }
}

// The game's build compared with the manifest's. The one it was made on: whether its line names the public version, given
// to the menu. Another one (a game updated since): said once, nothing turned off; what no longer works is greyed out as
// it is found missing.
bool tellBuild(const PwHost* host, const xm::Manifest& manifest)
{
    if (manifest.build.empty())
        return false;
    const std::string build = xm::exeBuild(xm::modules::executablePath());
    if (build != manifest.build) {
        say(std::format("game updated since its manifest: made on build {}, running {}", manifest.build, build));
        host->notify(xm::tr("This game was updated since its menu was made: what no longer works is greyed out"));
        return false;
    }
    if (manifest.buildVersion.empty() || !PW_HAS(host, gameVersion))
        return false;
    host->gameVersion(manifest.buildVersion.c_str());
    return true;
}

// Whether the game running is the build its manifest was made on: its addresses in the executable hold for that one only.
bool onItsBuild(const xm::Manifest& manifest)
{
    return xm::exeBuild(xm::modules::executablePath()) == manifest.build;
}

// The manifest's mark lines; made on another build of the game, a title read through a table of the executable is left out,
// and what is held no longer asked: the point is still marked, by its line's label. A line choosing by a name read there
// is left out whole: a later line marks what it would have.
std::vector<xm::ManifestDetect> detectsOf(const xm::Manifest& manifest)
{
    std::vector<xm::ManifestDetect> detects = manifest.detects;
    if (std::ranges::none_of(detects, xm::needsExe) || onItsBuild(manifest))
        return detects;
    for (xm::ManifestDetect& line : detects)
        if (xm::numberedText(line.titlePath)) {
            line.titlePath.clear();
            line.held = false;
        }
    std::erase_if(detects, xm::needsExe);
    return detects;
}

// The manifest's choice lines, without the rows that have one in the executable when the game is another build: its
// address would lead to something else, and a row is never set in part.
std::vector<xm::ManifestChoice> choicesOf(const xm::Manifest& manifest)
{
    std::vector<xm::ManifestChoice> choices = manifest.choices;
    const auto inExe = [](const xm::ManifestChoice& choice) { return choice.set.inExe(); };
    if (std::ranges::any_of(choices, inExe) && !onItsBuild(manifest))
        say(std::format("{} choice lines left out, their rows' addresses in the executable made on another build",
                        std::erase_if(choices, [&](const xm::ManifestChoice& choice) {
                            return std::ranges::any_of(manifest.choices, [&](const xm::ManifestChoice& other) {
                                return inExe(other) && other.set.label == choice.set.label;
                            });
                        })));
    return choices;
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    const xm::Manifest* manifest = xm::modules::startModule(host, g_host, "", xm::parseManifest, xm::modules::anyManifest);
    if (!manifest)
        return false;
    calls::setWarn(say); // before the detour runs: a game call that does not come back is said in the log
    descriptions::g_byLabel = manifest->descriptions; // before any page is built
    if (manifest->engine != "unreal5" && manifest->engine != "unreal4") { // the same reader works on 4.27 (seen in an RPG)
        say("manifest engine " + manifest->engine + " not handled by this module");
        return false;
    }
    if (manifest->processEventSlot < 0 && !manifest->effects.empty())
        say("effects ignored: the manifest gives no processevent slot");
    const bool versionGiven = tellBuild(host, *manifest); // a gameversion line, the version the game shows, still wins

    xm::unreal::Access access = gameAccess();
    access.loadClass = [](const xm::unreal::Reader& ue, const std::string& path) { return objects::loadAsset(ue, *g_host, path, true); };
    g_holder = new xm::unreal::Holder(std::move(access));
    const PwHost* gathering = rows::recorder(host); // the Player page's rows, shown in order below
    rows::picks(manifest->picks, runPicked, worldNow, manifest->drawn ? drawnAnother : nullptr);
    PwPage* page = addPlayerPage(gathering, *manifest);
    if (manifest->enemies)
        enemies::start(gathering, *g_holder, *manifest->enemies, manifest->hostiles,
                       {commandObject, argumentOf}, page);
    if (manifest->processEventSlot >= 0) {
        eaches::start(gathering, *g_holder, manifest->eaches, commandObject, page);
        sets::add(gathering, manifest->sets, page);
        sets::addChoices(gathering, choicesOf(*manifest), manifest->refreshes, page);
        weights::start(gathering, *g_holder, manifest->weights, commandObject, page);
        tables::start(gathering, *g_holder, manifest->tableScales, page);
        literals::start(gathering, *g_holder, manifest->literals, page);
        stops::start(gathering, *g_holder, manifest->stops, page);
        blocks::start(gathering, *g_holder, manifest->blocks, page);
    }
    rows::show(page, manifest->order, manifest->world);
    if (manifest->artwork && manifest->processEventSlot >= 0)
        artwork::start(host, *g_holder, *manifest->artwork);
    if (manifest->processEventSlot >= 0) {
        addWorldPage(host, manifest->exe, manifest->processEventSlot, manifest->marker, manifest->moveKeysFromInputSettings,
                     manifest->moveKeysByPlace, manifest->moveKeysTyped);
        xm::modules::giveSections(host, host->page(host->root, "World"), manifest->sections);
        addPictureRows(host, manifest->fovs);
        sets::start(*g_holder); // the manifest's set lines and the picture's
        if (manifest->pinSpeed)
            g_holder->pinSpeed();
        // One list for both: the map takes a thing's line by its index in the overlay's.
        const std::vector<xm::ManifestDetect> detects = detectsOf(*manifest);
        unrealoverlay::start(host, *g_holder, detects, // its page after the World page
                       {.catalog = [] { return g_inventory ? g_inventory->catalog() : std::vector<xm::unreal::CatalogItem>{}; },
                        // The game's list, read by the enemies module (an enemies line); without that line the test
                        // marks no one, rather than every character passing the line's conditions.
                        .hostile = manifest->hostiles ? unrealoverlay::Hostile(enemies::hostileTest) : unrealoverlay::Hostile{},
                        .marker = manifest->marker ? unrealoverlay::Marker(positions::markerPlace) : unrealoverlay::Marker{},
                        .missing = manifest->recipes && manifest->inventory ? unrealoverlay::Missing(missingIngredients) : unrealoverlay::Missing{},
                        .playing = [] { return g_worldPlayed.load(); },
                        .hideWithCursor = manifest->overlayHidesWithCursor,
                        .minimap = !manifest->worldMaps.empty()});
        worldmap::start(host, host->root, *g_holder, manifest->worldMaps, detects, // a tab of its own, below the Overlay's
                        [](std::uintptr_t definition) -> void* {
                            const std::uintptr_t icon = g_inventory ? g_inventory->icon(definition) : 0;
                            if (g_inventory && !icon)
                                g_inventory->wantIcons({definition}, false); // drawn now: loaded next
                            return reinterpret_cast<void*>(icon);
                        });
    }
    g_holder->start();
    watchConditions();
    watchWorld(manifest->titleWorld);
    if (manifest->processEventSlot >= 0) { // the holder runs requests only where game functions can be called
        if (!versionGiven)
            tellGameVersion(host);
        if (manifest->gameVersion) // the version the game shows, when it shows one, over the build line's
            tellShownVersion(host, *manifest->gameVersion);
    }

    addInventory(host, *manifest);
    // After the inventory pages: the Summon page last.
    if (!manifest->summons.empty() && manifest->processEventSlot < 0)
        say("summon lines ignored: the manifest gives no processevent slot");
    if (manifest->processEventSlot >= 0 && manifest->summoner && !manifest->summons.empty())
        summons::start(host, *g_holder, *manifest->summoner, manifest->unsummon, manifest->summons,
                       {commandObject, argumentOf, manifest->enemies ? summons::Kill(enemies::kill) : summons::Kill{},
                        manifest->enemies ? summons::Dead(enemies::dead) : summons::Dead{},
                        manifest->enemies && manifest->enemies->killOnce && !manifest->enemies->killFunction.empty()},
                       {manifest->summonTable, manifest->inventory ? manifest->inventory->iconPath : std::vector<std::int32_t>{}});
    return true;
}
