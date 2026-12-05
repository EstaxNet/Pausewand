// The manifest's weights lines. Every second, on the holder's thread (memory only, a few hundred rows), the chances each
// group reaches are written from the game's own values, kept the first time each is seen: reweighed while a slider is
// off 1 or a switch on, given back once when neither is.

#include "weights.hpp"

#include "core/i18n.hpp"
#include "core/weights.hpp"
#include "descriptions.hpp"
#include "objects.hpp"

#include <pausewand.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <span>
#include <thread>
#include <unordered_map>

namespace weights {
namespace {

const PwHost* g_host = nullptr;
Object g_object;

// The lines of one object and path, working together on the same chances.
struct Group {
    std::string owner, path;
    std::vector<std::string> steps; // the path's fields
    float* factor = nullptr;        // a tilt line's slider (x1: the game's own), none without one
    float step = 0;
    bool* unlocked = nullptr;       // an unlock line's switch, none without one
    std::map<int, double> seeds;    // its chances by key
    std::unordered_map<std::uintptr_t, float> own; // each chance's own value, by where it is
    std::uintptr_t object = 0;      // the owner they were kept for: another one (a reload) has its own
    std::int32_t objectIndex = -1;
    bool written = false;           // chances of ours are in the game
    unsigned long long missedAt = 0; // when the owner was last looked for in vain: each look walks the object table
    std::string told;               // the last thing said in the log, said again only when it changes
};

std::deque<Group> g_groups;
std::deque<float> g_factors; // sliders and switches: the menu points to them
std::deque<bool> g_switches;

bool active(const Group& group)
{
    const bool tilted = group.factor && std::abs(std::atomic_ref(*group.factor).load() - 1.0f) >= group.step / 2;
    return tilted || (group.unlocked && std::atomic_ref(*group.unlocked).load());
}

struct Chance {
    int key;
    std::uintptr_t at; // the float
};

bool read(std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); }

constexpr std::int32_t kMostElements = 4096; // of one container: more is a misread count

// A TArray in the game's memory: where its elements are, how many, how many it has room for.
struct ArrayHeader {
    std::uintptr_t data;
    std::int32_t count, max;
};

// The elements of the TMap at `at` (each `stride` bytes), the free slots of removed ones skipped. Its sparse array: the
// elements' TArray (16 bytes), the TBitArray of the slots taken (4 words inline, a pointer to more, its bit count and
// capacity: 32 bytes), then its first free slot and its number of free slots (+0x34).
std::vector<std::uintptr_t> mapElements(std::uintptr_t at, std::int32_t stride)
{
    struct {
        ArrayHeader elements;
        std::uint32_t inlineBits[4];
        std::uintptr_t moreBits;
        std::int32_t bitCount, bitMax, firstFree, freeCount;
    } map{};
    std::vector<std::uintptr_t> out;
    if (!read(at, &map, sizeof(map)) || !map.elements.data)
        return out;
    const std::int32_t count = std::clamp(map.elements.count, 0, kMostElements);
    std::vector<std::uint32_t> taken;
    if (map.freeCount > 0) { // holes: which slots are taken, from the bits
        taken.resize(static_cast<std::size_t>(count + 31) / 32);
        if (map.moreBits)
            read(map.moreBits, taken.data(), taken.size() * 4);
        else
            std::memcpy(taken.data(), map.inlineBits, std::min(taken.size(), std::size(map.inlineBits)) * 4);
    }
    for (std::int32_t i = 0; i < count; ++i)
        if (taken.empty() || (taken[static_cast<std::size_t>(i) / 32] >> (i % 32) & 1))
            out.push_back(map.elements.data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(stride));
    return out;
}

// The rows the path's steps lead to from `at`, a `structure`: "Name{}" each value of a map, "Name[]" each element of an
// array, "Name" a structure held; the last, a map of byte or int keys to floats, is a row.
void walk(const xm::unreal::Reader& ue, std::uintptr_t at, std::uintptr_t structure, std::span<const std::string> steps,
          std::vector<std::vector<Chance>>& rows)
{
    std::string name = steps.front();
    const bool eachValue = name.ends_with("{}"), eachElement = name.ends_with("[]");
    if (eachValue || eachElement)
        name.resize(name.size() - 2);
    const auto field = objects::fieldOf(ue, structure, name);
    if (!field || field->offset < 0)
        return;
    const std::uintptr_t fieldAt = at + static_cast<std::uintptr_t>(field->offset);
    const bool isMap = field->type == "MapProperty" && field->mapStride > 0;
    const std::vector<std::uintptr_t> elements = isMap ? mapElements(fieldAt, field->mapStride) : std::vector<std::uintptr_t>{};
    if (steps.size() == 1) {
        if (!isMap || field->elementType != "FloatProperty" || (field->keySize != 1 && field->keySize != 4))
            return;
        std::vector<Chance> row;
        for (const std::uintptr_t element : elements) {
            std::int32_t key = 0;
            if (read(element, &key, static_cast<std::size_t>(field->keySize)))
                row.push_back({key, element + static_cast<std::uintptr_t>(field->valueOffset)});
        }
        std::ranges::sort(row, {}, &Chance::key);
        rows.push_back(std::move(row));
        return;
    }
    const auto rest = steps.subspan(1);
    if (eachValue && isMap && field->elementStructure)
        for (const std::uintptr_t element : elements)
            walk(ue, element + static_cast<std::uintptr_t>(field->valueOffset), field->elementStructure, rest, rows);
    else if (eachElement && field->type == "ArrayProperty" && field->elementStructure) {
        ArrayHeader array{};
        if (read(fieldAt, &array, sizeof(array)) && array.data)
            for (std::int32_t i = 0; i < std::clamp(array.count, 0, kMostElements); ++i)
                walk(ue, array.data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(field->elementSize), field->elementStructure, rest, rows);
    }
    else if (!eachValue && !eachElement && field->type == "StructProperty" && field->structure)
        walk(ue, fieldAt, field->structure, rest, rows);
}

void say(Group& group, std::string text)
{
    if (text != group.told)
        g_host->log(g_host, (group.told = std::move(text)).c_str());
}

// A row written from its own chances (kept the first time each is seen): reweighed while `on`, else as they were. The
// number of chances written.
std::size_t writeRow(Group& group, const std::vector<Chance>& row, bool on, double factor, bool unlocking)
{
    constexpr float kSame = 1e-6f; // a chance read back as written
    std::vector<double> chances, seeds;
    std::vector<float> now(row.size());
    for (std::size_t i = 0; i < row.size(); ++i) {
        read(row[i].at, &now[i], 4);
        const auto [own, added] = group.own.try_emplace(row[i].at, now[i]);
        chances.push_back(own->second);
        const auto seed = group.seeds.find(row[i].key);
        seeds.push_back(unlocking && seed != group.seeds.end() ? seed->second : 0.0);
    }
    const std::vector<double> want = on ? xm::reweigh(chances, factor, seeds) : chances;
    std::size_t written = 0;
    for (std::size_t i = 0; i < row.size(); ++i)
        if (const float value = static_cast<float>(want[i]); std::abs(value - now[i]) > kSame) {
            g_host->write(row[i].at, &value, 4);
            ++written;
        }
    return written;
}

void work(const xm::unreal::Reader& ue, std::uintptr_t pawn, Group& group)
{
    const bool on = active(group);
    if (!on && !group.written)
        return;
    // Not there (the title screen, a load): looked for again 10 s later only, so that the holder's thread, which every
    // request waits for, is not taken by a walk of the object table each second.
    constexpr unsigned long long kLookAgainMs = 10000;
    if (group.missedAt && GetTickCount64() - group.missedAt < kLookAgainMs)
        return;
    const std::uintptr_t object = g_object(ue, group.owner, pawn);
    group.missedAt = object ? 0 : GetTickCount64();
    if (!object)
        return say(group, std::format("weights {}: {} not found", group.path, group.owner));
    if (const std::int32_t index = objects::indexOf(*g_host, object); object != group.object || index != group.objectIndex) {
        group.own.clear(); // another object (the game made it again): its chances are its own
        group.object = object;
        group.objectIndex = index;
    }
    std::vector<std::vector<Chance>> rows;
    walk(ue, object, ue.classOf(object), group.steps, rows);
    if (rows.empty())
        return say(group, std::format("weights {}: no row reached from {}", group.path, group.owner));
    const double factor = on && group.factor ? std::atomic_ref(*group.factor).load() : 1.0;
    const bool unlocking = on && group.unlocked && std::atomic_ref(*group.unlocked).load();
    std::size_t written = 0;
    for (const std::vector<Chance>& row : rows)
        written += writeRow(group, row, on, factor, unlocking);
    group.written = on;
    say(group, std::format("weights {}: {} rows, x{} {}, {} chances written", group.path, rows.size(), factor,
                           unlocking ? "unlocked" : "not unlocked", written));
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const std::vector<xm::ManifestWeights>& lines, Object object, PwPage* page)
{
    if (lines.empty())
        return;
    g_host = host;
    g_object = std::move(object);
    for (const xm::ManifestWeights& line : lines) {
        auto group = std::ranges::find_if(g_groups, [&](const Group& g) { return g.owner == line.owner && g.path == line.path; });
        if (group == g_groups.end()) {
            Group& made = g_groups.emplace_back();
            made.owner = line.owner;
            made.path = line.path;
            for (std::size_t from = 0; from <= line.path.size();) {
                const std::size_t dot = std::min(line.path.find('.', from), line.path.size());
                made.steps.push_back(line.path.substr(from, dot - from));
                from = dot + 1;
            }
            group = std::prev(g_groups.end());
        }
        if (line.tilt) {
            group->factor = &g_factors.emplace_back(1.0f);
            group->step = static_cast<float>(line.step);
            host->slider(page, line.label.c_str(), group->factor, static_cast<float>(line.lowest), static_cast<float>(line.highest),
                         static_cast<float>(line.step));
            host->describe(page, descriptions::of(line.label, xm::later("At 1, the game's own; the game keeps the number set.").c_str()));
        } else {
            group->unlocked = &g_switches.emplace_back(false);
            for (const auto& [key, chance] : line.seeds)
                group->seeds[key] = chance;
            host->toggle(page, line.label.c_str(), group->unlocked);
            host->describe(page, descriptions::of(line.label, "The game keeps this while it is on."));
        }
    }
    // Every second, one pass at most waiting; one not done within 2 s (the holder drops requests during loads) is asked
    // again, so that a lost one does not stop the chances for the session.
    std::thread([&holder] {
        constexpr unsigned long long kGivenUpMs = 2000;
        static std::atomic<unsigned long long> queuedAt = 0; // when a pass was asked, 0 when none waits
        for (;; Sleep(1000)) {
            const unsigned long long now = GetTickCount64();
            if (const unsigned long long asked = queuedAt; asked && now - asked < kGivenUpMs)
                continue;
            queuedAt = now;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                for (Group& group : g_groups)
                    work(ue, pawn, group);
                queuedAt = 0;
            });
        }
    }).detach();
}

} // namespace weights
