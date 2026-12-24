// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The manifest's literal lines. While a switch is on, the constant (a bool, a float, an int, a name) a blueprint passes to a
// function, or gives a variable, is the line's; under a choice of factors, its own times the factor. When it goes off,
// each gets back the one written there. The blueprint class is looked for until it is loaded (a screen's class may load
// when the screen first opens); a function freed meanwhile is left alone.

#include "literals.hpp"

#include "factor_rows.hpp"
#include "objects.hpp"
#include "switch_groups.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <string>
#include <thread>

namespace literals {
namespace {

const PwHost* g_host = nullptr;

// A constant changed: where, what was written there, and the blueprint function holding it (with its index in the
// object table, so that one freed and another made at its address is not written into).
struct Changed {
    std::uintptr_t address = 0;
    std::array<std::uint8_t, xm::unreal::kExNameBytes> original{}; // its first `size` bytes: a bool's opcode, a number, a name
    std::size_t size = 1;
    std::uintptr_t function = 0;
    std::int32_t index = -1;
};

struct Group {
    std::string label;
    bool* on = nullptr; // the switch, written by the menu; none for a choice of factors
    float factor = 1; // a choice of factors': the one chosen, written by its row
    std::vector<xm::ManifestLiteral> lines;
    std::vector<Changed> changed;
    float applied = 1; // the factor the constants were last given
    unsigned long long lastRun = 0;
    bool ran = false; // since it went on (the worker's own)
    std::atomic<bool> queued = false;
};
std::deque<Group> g_groups;

float factorOf(Group& group) { return std::atomic_ref(group.factor).load(); }
bool isOn(Group& group) { return switchedOn(group.on) || factorOf(group) != 1; }

bool alive(const xm::unreal::Reader& ue, const Changed& change)
{
    return objects::alive(ue, *g_host, change.function, change.index);
}

// Whether the call's arguments, from `start` to the constant at `end`, pass the text `with` as a string constant
// (0x1F, its characters, 0): a timer's function name. Not when another of `calls` (the arguments' start of each call to
// the callee) is before the constant: the constant is that later call's (this one passing no constant there), the text
// this one's.
bool passes(const std::vector<std::uint8_t>& script, std::size_t start, std::size_t end, const std::string& with,
            const std::vector<std::size_t>& calls)
{
    std::vector<std::uint8_t> wanted{xm::unreal::kExStringConst};
    wanted.insert(wanted.end(), with.begin(), with.end());
    wanted.push_back(0);
    const auto first = script.begin() + static_cast<std::ptrdiff_t>(start), last = script.begin() + static_cast<std::ptrdiff_t>(end);
    return std::search(first, last, wanted.begin(), wanted.end()) != last &&
           std::ranges::none_of(calls, [&](std::size_t call) { return call > start && call <= end; });
}

// What a line changes the constants of: a function's parameter, how many others follow it, and the opcode of its number
// (none: a bool); no function when either is missing.
struct Callee {
    std::uintptr_t function = 0;
    int following = 0;
    std::optional<std::uint8_t> number;
};
Callee calleeOf(const xm::unreal::Reader& ue, const xm::ManifestLiteral& line)
{
    const std::size_t dot = line.callee.rfind('.');
    const std::uintptr_t function = calls::findFunction(ue, objects::classNamed(ue, *g_host, line.callee.substr(0, dot)), line.callee.substr(dot + 1));
    std::vector<xm::unreal::Field> parameters;
    for (const auto& field : function ? ue.fields(function) : std::vector<xm::unreal::Field>{})
        if ((field.flags & xm::unreal::kParm) && !(field.flags & xm::unreal::kReturnParm))
            parameters.push_back(field);
    auto at = std::ranges::find(parameters, line.parameter, &xm::unreal::Field::name);
    if (at == parameters.end())
        at = std::ranges::find_if(parameters, [&](const xm::unreal::Field& field) { return objects::spells(line.parameter, field.name); });
    if (at == parameters.end())
        return {};
    Callee callee{function, static_cast<int>(parameters.end() - at) - 1, std::nullopt};
    if (line.ofNumbers())
        callee.number = at->type == "IntProperty" ? xm::unreal::kExIntConst : xm::unreal::kExFloatConst;
    return callee;
}

// The constants written back as the blueprints had them, where their functions still live.
void giveBack(Group& group, const xm::unreal::Reader& ue)
{
    for (const Changed& change : group.changed)
        if (alive(ue, change))
            g_host->write(change.address, change.original.data(), change.size);
    if (!group.changed.empty())
        g_host->log(g_host, std::format("{}: {} constant(s) given back", group.label, group.changed.size()).c_str());
    group.changed.clear();
}

// The bytes a line writes for a number constant whose own bytes are `original`: its number, or its own times the factor.
std::uint32_t numberBytes(const xm::ManifestLiteral& line, float factor, bool whole, std::uint32_t original)
{
    const float own = whole ? static_cast<float>(std::bit_cast<std::int32_t>(original)) : std::bit_cast<float>(original);
    const float value = line.number ? *line.number : own * factor;
    return whole ? std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(value))) : std::bit_cast<std::uint32_t>(value);
}

std::string textOf(std::uint8_t opcode, std::uint32_t bytes)
{
    if (opcode == xm::unreal::kExNameConst)
        return "no name";
    if (opcode == xm::unreal::kExIntConst)
        return std::format("{}", std::bit_cast<std::int32_t>(bytes));
    if (opcode == xm::unreal::kExFloatConst)
        return std::format("{}", std::bit_cast<float>(bytes));
    return bytes == xm::unreal::kExTrue ? "true" : "false";
}

// The first bytes a line writes for a constant whose own are `original`. A name's are 0, the engine's None.
std::uint32_t wantedBytes(const xm::ManifestLiteral& line, float factor, std::uint8_t opcode, std::uint32_t original)
{
    if (xm::unreal::isNumberConstant(opcode))
        return numberBytes(line, factor, opcode == xm::unreal::kExIntConst, original);
    if (opcode == xm::unreal::kExNameConst)
        return 0;
    return line.value ? xm::unreal::kExTrue : xm::unreal::kExFalse;
}

// The constant whose opcode is at `constant` in the function's bytecode, changed as the line says (and its own kept, once).
void change(Group& group, const xm::ManifestLiteral& line, const xm::unreal::Reader& ue, std::uintptr_t function,
            const std::vector<std::uint8_t>& script, std::size_t constant)
{
    const std::uint8_t opcode = script[constant];
    const std::size_t carried = xm::unreal::constantBytes(opcode);
    const std::size_t place = constant + (carried ? xm::unreal::kExOpcodeBytes : 0); // a bool is its opcode itself
    const std::size_t size = carried ? carried : xm::unreal::kExOpcodeBytes;
    const std::uintptr_t address = ue.scriptAddress(function) + place;
    decltype(Changed::original) now{}, given{};
    std::memcpy(now.data(), script.data() + place, size);
    auto known = std::ranges::find(group.changed, address, &Changed::address);
    const bool first = known == group.changed.end();
    if (first)
        known = group.changed.insert(known, {address, now, size, function, objects::indexOf(*g_host, function)});
    std::uint32_t own = 0;
    std::memcpy(&own, known->original.data(), sizeof(own));
    const std::uint32_t wanted = wantedBytes(line, group.applied, opcode, own);
    std::memcpy(given.data(), &wanted, sizeof(wanted));
    if (first)
        g_host->log(g_host, std::format("{}: {} {} in {} is {}", group.label, line.callee, line.parameter, ue.nameOf(function),
                                        textOf(opcode, wanted)).c_str());
    if (now != given)
        g_host->write(address, given.data(), size);
}

// The arguments' start of each call to `callee` in the bytecode: by its pointer, or by its name.
// shortcut: a call by name says no class, so another class's function of that name counts too; read the object it is
// called on once a game's blueprint calls both.
std::vector<std::size_t> callsTo(const xm::unreal::Reader& ue, const std::vector<std::uint8_t>& script, std::uintptr_t callee)
{
    constexpr std::size_t kPointer = sizeof(std::uintptr_t);
    std::vector<std::size_t> found = xm::unreal::callsByName(script, ue.rawNameOf(callee));
    for (std::size_t at = 0; at + kPointer <= script.size(); ++at) {
        std::uintptr_t word = 0;
        std::memcpy(&word, script.data() + at, kPointer);
        if (word == callee)
            found.push_back(at + kPointer);
    }
    return found;
}

// The line's constant in each call to the callee in one blueprint function.
void changeCalls(Group& group, const xm::ManifestLiteral& line, const xm::unreal::Reader& ue, std::uintptr_t function, const Callee& callee)
{
    const auto script = ue.script(function);
    const std::vector<std::size_t> calls = callsTo(ue, script, callee.function);
    for (const std::size_t arguments : calls) {
        const auto constant = callee.number ? xm::unreal::numberArgument(script, arguments, callee.following, *callee.number)
                                            : xm::unreal::boolArgument(script, arguments, callee.following);
        if (constant && !line.with.empty() && !passes(script, arguments, *constant, line.with, calls))
            continue; // another call of it (a timer of another function)
        if (constant)
            change(group, line, ue, function, script, *constant);
        else if (line.with.empty())
            g_host->log(g_host, std::format("{}: a call to {} in {} passes no constant there", line.label, line.callee,
                                            ue.nameOf(function)).c_str());
    }
}

// Whether the constant whose opcode is at `at` is of the line's kind: a number, a bool, or the name it takes away.
bool ofItsKind(const xm::ManifestLiteral& line, const xm::unreal::Reader& ue, const std::vector<std::uint8_t>& script, std::size_t at)
{
    if (!line.unnames)
        return line.ofNumbers() ? xm::unreal::isNumberConstant(script[at]) : xm::unreal::isBoolConstant(script[at]);
    if (script[at] != xm::unreal::kExNameConst)
        return false;
    std::uint32_t words[xm::unreal::kExNameBytes / sizeof(std::uint32_t)]; // the index, the index shown, the number
    std::memcpy(words, script.data() + at + xm::unreal::kExOpcodeBytes, sizeof(words));
    return ue.name(words[0], words[2]) == line.with;
}

// The constants one blueprint function gives the line's variable, of the line's kind.
void changeLets(Group& group, const xm::ManifestLiteral& line, const xm::unreal::Reader& ue, std::uintptr_t function)
{
    const auto script = ue.script(function);
    for (const auto& [property, constant] : xm::unreal::letConstants(script))
        if (ofItsKind(line, ue, script, constant) && objects::spells(line.parameter, ue.propertyName(property)))
            change(group, line, ue, function, script, constant);
}

void apply(Group& group, const xm::unreal::Reader& ue)
{
    if (!isOn(group))
        return giveBack(group, ue);
    group.applied = factorOf(group);
    std::erase_if(group.changed, [&](const Changed& change) { return !alive(ue, change); });
    for (const xm::ManifestLiteral& line : group.lines) {
        const std::uintptr_t blueprint = objects::classNamed(ue, *g_host, line.blueprintClass); // a walk of the table only until found
        const Callee callee = blueprint && !line.lets() ? calleeOf(ue, line) : Callee{};
        if (!blueprint || (!line.lets() && !callee.function))
            continue; // not loaded yet, or not in this game version: looked for again later
        std::vector<std::uintptr_t> functions = ue.functions(blueprint);
        if (!line.function.empty())
            functions = {calls::findFunction(ue, blueprint, line.function)};
        for (const std::uintptr_t function : functions)
            if (line.lets())
                changeLets(group, line, ue, function);
            else
                changeCalls(group, line, ue, function, callee);
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestLiteral>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestLiteral& line : lines) {
        Group& group = line.factors.empty() ? switchNamed(g_groups, host, page, line.label)
                                            : rowNamed(g_groups, line.label, [&](Group& made) {
                                                  factor_rows::add(host, page, line.label, &made.factor, line.factors);
                                              });
        group.lines.push_back(line);
    }
    // At once when a switch goes on or another factor is chosen, then every 5 s (a blueprint class loaded since, a
    // constant the game put back), and once after it goes off.
    std::thread([&holder] {
        constexpr unsigned long long kAgainMs = 5000;
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                const bool on = isOn(group), another = factorOf(group) != group.applied;
                const unsigned long long now = GetTickCount64();
                group.ran &= on;
                const bool nothingToGiveBack = !on && group.changed.empty();
                const bool ranLately = group.ran && !another && now - group.lastRun < kAgainMs;
                if (group.queued || nothingToGiveBack || ranLately)
                    continue;
                group.ran = on;
                group.queued = true;
                group.lastRun = now;
                holder.run([&group](const xm::unreal::Reader& ue, std::uintptr_t) {
                    apply(group, ue);
                    group.queued = false;
                });
            }
    }).detach();
}

} // namespace literals
