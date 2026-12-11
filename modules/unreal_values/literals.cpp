// The manifest's literal lines. While a switch is on, the constant (a bool, a float) a blueprint passes to a function, at each call
// in the blueprint class's functions, is the line's; when it goes off, each gets back the one written there. The
// blueprint class is looked for until it is loaded (a screen's class may load when the screen first opens); a function
// freed meanwhile is left alone.

#include "literals.hpp"

#include "descriptions.hpp"
#include "objects.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <atomic>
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
    std::uint32_t original = 0; // its bytes: 1 for a bool, 4 for a float's value
    std::size_t size = 1;
    std::uintptr_t function = 0;
    std::int32_t index = -1;
};

struct Group {
    std::string label;
    bool on = false; // the switch, written by the menu
    std::vector<xm::ManifestLiteral> lines;
    std::vector<Changed> changed;
    unsigned long long lastRun = 0;
    std::atomic<bool> queued = false;
};
std::deque<Group> g_groups;

bool alive(const xm::unreal::Reader& ue, const Changed& change)
{
    return objects::alive(ue, *g_host, change.function, change.index);
}

// Whether the call's arguments, from `start` to the constant at `end`, pass the text `with` as a string constant
// (0x1F, its characters, 0): a timer's function name. Not when `callee` is called again before the constant: the
// constant is that later call's (this one passing no constant there), the text this one's.
bool passes(const std::vector<std::uint8_t>& script, std::size_t start, std::size_t end, const std::string& with, std::uintptr_t callee)
{
    std::vector<std::uint8_t> wanted{xm::unreal::kExStringConst};
    wanted.insert(wanted.end(), with.begin(), with.end());
    wanted.push_back(0);
    std::uint8_t again[sizeof(callee)];
    std::memcpy(again, &callee, sizeof(callee));
    const auto first = script.begin() + static_cast<std::ptrdiff_t>(start), last = script.begin() + static_cast<std::ptrdiff_t>(end);
    return std::search(first, last, wanted.begin(), wanted.end()) != last && std::search(first, last, std::begin(again), std::end(again)) == last;
}

// The callee and how many parameters follow `parameter` in it; 0 if either is missing.
std::uintptr_t calleeOf(const xm::unreal::Reader& ue, const xm::ManifestLiteral& line, int& following)
{
    const std::size_t dot = line.callee.rfind('.');
    const std::uintptr_t function = ue.findFunction(objects::classNamed(ue, *g_host, line.callee.substr(0, dot)), line.callee.substr(dot + 1));
    std::vector<std::string> parameters;
    for (const auto& field : function ? ue.fields(function) : std::vector<xm::unreal::Field>{})
        if ((field.flags & xm::unreal::kParm) && !(field.flags & xm::unreal::kReturnParm))
            parameters.push_back(field.name);
    const auto at = std::ranges::find(parameters, line.parameter);
    following = static_cast<int>(parameters.end() - at) - 1;
    return at == parameters.end() ? 0 : function;
}

// The constants written back as the blueprints had them, where their functions still live.
void giveBack(Group& group, const xm::unreal::Reader& ue)
{
    for (const Changed& change : group.changed)
        if (alive(ue, change))
            g_host->write(change.address, &change.original, change.size);
    if (!group.changed.empty())
        g_host->log(g_host, std::format("{}: {} constant(s) given back", group.label, group.changed.size()).c_str());
    group.changed.clear();
}

// What a line writes: a bool's opcode itself, or a float's value after its opcode.
struct Written {
    std::uint32_t bytes;
    std::size_t size, skip; // how many bytes, and how far past the constant's opcode
};
Written writtenOf(const xm::ManifestLiteral& line)
{
    if (line.number)
        return {std::bit_cast<std::uint32_t>(*line.number), xm::unreal::kExFloatBytes, xm::unreal::kExOpcodeBytes};
    return {line.value ? xm::unreal::kExTrue : xm::unreal::kExFalse, xm::unreal::kExOpcodeBytes, 0};
}

// The line's constant in each call to `callee` in one blueprint function, changed (and its own kept, once).
void changeIn(Group& group, const xm::ManifestLiteral& line, const xm::unreal::Reader& ue, std::uintptr_t function, std::uintptr_t callee,
              int following)
{
    constexpr std::size_t kPointer = sizeof(std::uintptr_t); // a call names its function by its pointer, then its arguments
    const Written written = writtenOf(line);
    const auto script = ue.script(function);
    const std::uintptr_t data = ue.scriptAddress(function);
    for (std::size_t at = 0; data && at + kPointer <= script.size(); ++at) {
        std::uintptr_t word = 0;
        std::memcpy(&word, script.data() + at, kPointer);
        if (word != callee)
            continue;
        const std::size_t arguments = at + kPointer;
        const auto constant = line.number ? xm::unreal::floatArgument(script, arguments, following)
                                          : xm::unreal::boolArgument(script, arguments, following);
        if (constant && !line.with.empty() && !passes(script, arguments, *constant, line.with, callee))
            continue; // another call of it (a timer of another function)
        if (!constant) {
            if (line.with.empty())
                g_host->log(g_host, std::format("{}: a call to {} in {} passes no constant there", line.label, line.callee,
                                                ue.nameOf(function)).c_str());
            continue;
        }
        const std::uintptr_t address = data + *constant + written.skip;
        std::uint32_t now = 0;
        std::memcpy(&now, script.data() + *constant + written.skip, written.size);
        if (!std::ranges::contains(group.changed, address, &Changed::address)) {
            group.changed.push_back({address, now, written.size, function, objects::indexOf(*g_host, function)});
            g_host->log(g_host, std::format("{}: {} in {} passes {}", line.label, line.callee, ue.nameOf(function),
                                            line.number ? std::format("{}", *line.number) : line.value ? "true" : "false").c_str());
        }
        if (now != written.bytes)
            g_host->write(address, &written.bytes, written.size);
    }
}

void apply(Group& group, const xm::unreal::Reader& ue)
{
    if (!std::atomic_ref(group.on).load())
        return giveBack(group, ue);
    std::erase_if(group.changed, [&](const Changed& change) { return !alive(ue, change); });
    for (const xm::ManifestLiteral& line : group.lines) {
        const std::uintptr_t blueprint = objects::classNamed(ue, *g_host, line.blueprintClass); // a walk of the table only until found
        int following = 0;
        const std::uintptr_t callee = blueprint ? calleeOf(ue, line, following) : 0;
        if (!callee)
            continue; // not loaded yet, or not in this game version: looked for again later
        for (const std::uintptr_t function : ue.functions(blueprint))
            changeIn(group, line, ue, function, callee, following);
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestLiteral>& lines, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    for (const xm::ManifestLiteral& line : lines) {
        auto group = std::ranges::find(g_groups, line.label, &Group::label);
        if (group == g_groups.end()) {
            g_groups.emplace_back().label = line.label;
            group = std::prev(g_groups.end());
            host->toggle(page, line.label.c_str(), &group->on);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
        group->lines.push_back(line);
    }
    // At once when a switch goes on, then every 5 s (a blueprint class loaded since, a constant the game put back), and
    // once after it goes off.
    std::thread([&holder] {
        for (;; Sleep(500))
            for (Group& group : g_groups) {
                const bool on = std::atomic_ref(group.on).load();
                const unsigned long long now = GetTickCount64();
                if (group.queued || (!on && group.changed.empty()) || (on && now - group.lastRun < 5000 && !group.changed.empty()))
                    continue;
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
