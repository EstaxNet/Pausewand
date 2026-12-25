// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "commands.hpp"

#include "enemies.hpp"
#include "objects.hpp"
#include "core/i18n.hpp"
#include "unreal/calls.hpp"
#include "../common/module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace commands {

using objects::readGame;
using xm::modules::g_host;
using xm::modules::say;

namespace {

xm::unreal::Holder* g_holder = nullptr; // lives until the game exits
// Per class: the character it was found with, and the object. The holder's thread only.
std::unordered_map<std::string, std::pair<std::uintptr_t, std::uintptr_t>> g_commandObjects;

} // namespace

void start(xm::unreal::Holder& holder)
{
    g_holder = &holder;
}

void forgetObject(const std::string& className)
{
    g_commandObjects.erase(className);
}

std::uintptr_t liveObjectOf(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn)
{
    constexpr unsigned long long kMissedAgainMs = 5000;
    static std::unordered_map<std::string, std::pair<std::uintptr_t, unsigned long long>> missed; // class: pawn, when
    if (const auto miss = missed.find(className); miss != missed.end() && miss->second.first == pawn && GetTickCount64() - miss->second.second < kMissedAgainMs)
        return 0;
    const std::uintptr_t object = objectOf(ue, className, pawn);
    if (object && !objects::isDefault(ue, object))
        return object;
    g_commandObjects.erase(className);
    missed[className] = {pawn, GetTickCount64()};
    return 0;
}

std::uintptr_t objectOf(const xm::unreal::Reader& ue, const std::string& className, std::uintptr_t pawn)
{
    // "Class>Field/Field": that class's object (as a class name alone gives it), then object fields from it (a sky's
    // timeline, whose functions set the time of day).
    if (const std::size_t arrow = className.find('>'); arrow != std::string::npos) {
        const std::string baseClass = className.substr(0, arrow);
        if (arrow + 1 == className.size()) // "Class>": that object itself, the default one for a library of static functions
            return objectOf(ue, baseClass, pawn);
        const std::uintptr_t base = liveObjectOf(ue, baseClass, pawn);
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
    const std::uintptr_t object = ue.firstInstance(className, [&ue, seen = std::size_t{0}]() mutable {
        if (seen++ % objects::kHoldEvery == 0)
            g_holder->holdMeanwhile(ue);
    });
    g_commandObjects[className] = {pawn, object};
    return object;
}

std::string argumentOf(const xm::unreal::Reader& ue, const std::string& word, std::uintptr_t pawn)
{
    if (!word.starts_with('{') || !word.ends_with('}'))
        return word;
    // "{object:Class}": the first live object of that class (a subsystem a static function wants).
    if (word.starts_with("{object:")) {
        const std::uintptr_t object = objectOf(ue, word.substr(8, word.size() - 9), pawn);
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

namespace {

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

} // namespace

std::string run(const xm::unreal::Reader& ue, const xm::ManifestCommand& command, std::string* result, std::uintptr_t pawn)
{
    const std::uintptr_t object = objectOf(ue, command.objectClass, pawn);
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
    std::vector<std::string> args, thenArgs;
    std::string then;
    for (std::size_t i = 0; i < command.args.size(); ++i) {
        if (then.empty() && command.args[i] == "then" && i + 1 < command.args.size()) {
            then = command.args[++i];
            continue;
        }
        std::string& value = (then.empty() ? args : thenArgs).emplace_back();
        if (!command.args[i].starts_with("{="))
            value = argumentOf(ue, command.args[i], pawn);
        else if (std::string failed = resultOf(ue, object, command.args[i], value); !failed.empty()) // another function's of the object
            return failed;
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
        return objects::callFilled(ue, *g_host, made, next, thenArgs, params);
    }
    if (result)
        showReturn(ue, function, params, *result);
    return {};
}

} // namespace commands
