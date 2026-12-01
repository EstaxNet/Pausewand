// Super damage: every 100 ms, on the holder's thread, each character other than the player that lost health is killed, by
// the rule in unreal/enemies.hpp. What it applies to comes from the manifest's enemies line.

#include "enemies.hpp"

#include "descriptions.hpp"
#include "objects.hpp"

#include "core/i18n.hpp"
#include "unreal/calls.hpp"
#include "unreal/enemies.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace enemies {
namespace {

const PwHost* g_host = nullptr;
xm::ManifestEnemies g_line;
std::optional<xm::ManifestHostiles> g_hostiles;
Calls g_calls;
bool g_superDamage = false;
constexpr double kKillRangeCm = 4000; // Kill nearby enemies: within 40 m (its description says so)

// The holder's thread only.
struct State {
    std::unordered_set<std::uintptr_t> classes; // the attribute set's class and those deriving from it
    std::vector<std::uintptr_t> sets;            // the characters' attribute sets, but the player's
    std::unordered_map<std::uintptr_t, float> previous; // health at the last look, of the sets listed now
    std::chrono::steady_clock::time_point lastLook;
    std::unordered_map<std::uintptr_t, std::int32_t> offsets; // class -> health
    std::chrono::steady_clock::time_point classesRead, setsRead;
};
State g_state;

float readNumber(std::uintptr_t address)
{
    float value = 0;
    g_host->read(address, &value, sizeof(value));
    return value;
}

// A GAS attribute's current value, and its base with it: the game recomputes the current one from the base.
void writeAttribute(std::uintptr_t attribute, float value)
{
    g_host->write(attribute + xm::unreal::kAttributeBaseValue, &value, sizeof(value));
    g_host->write(attribute + xm::unreal::kAttributeCurrentValue, &value, sizeof(value));
}

// The objects the hostiles line's function gives (its return value or out array): the player's enemies; empty if
// it fails.
std::unordered_set<std::uintptr_t> hostileObjects(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    std::unordered_set<std::uintptr_t> out;
    const std::uintptr_t object = g_calls.object(ue, g_hostiles->objectClass, pawn);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), g_hostiles->function) : 0;
    if (!function) {
        static bool told = false; // asked every second by the Overlay page
        if (!std::exchange(told, true))
            g_host->log(g_host, std::format("kill nearby enemies: no {}.{}", g_hostiles->objectClass, g_hostiles->function).c_str());
        return out;
    }
    std::vector<std::string> args;
    for (const std::string& word : g_hostiles->args)
        args.push_back(g_calls.argument(ue, word, pawn));
    std::vector<std::uint8_t> params;
    const auto read = [](std::uintptr_t address, void* to, std::size_t size) { return g_host->read(address, to, size); };
    if (const std::string failed = calls::fillParams(ue, read, function, args, params); !failed.empty() ||
        !calls::call(object, function, params.data()).empty())
        return out;
    for (const auto& field : ue.fields(function)) {
        const auto array = field.type == "ArrayProperty" && (field.flags & (xm::unreal::kOutParm | xm::unreal::kReturnParm))
                               ? calls::arrayIn(params, field.offset)
                               : std::nullopt;
        for (std::int32_t i = 0; array && i < array->count && i < 4096; ++i) {
            std::uintptr_t each = 0;
            if (g_host->read(array->data + 8 * static_cast<std::uintptr_t>(i), &each, 8) && each)
                out.insert(each);
        }
    }
    return out;
}

void look(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    State& s = g_state;
    const auto now = std::chrono::steady_clock::now();
    // After a pause (the switch was off), what characters lost meanwhile is not this switch's doing.
    if (now - s.lastLook > std::chrono::seconds(1))
        s.previous.clear();
    s.lastLook = now;
    // The classes, again every 10 s (a game loads new characters' classes as it goes); the sets, every 2 s.
    if (s.classes.empty() || now - s.classesRead > std::chrono::seconds(10)) {
        s.classesRead = now;
        s.classes.clear();
        for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i)
            if (const std::uintptr_t object = ue.object(i); object && ue.isClass(object)) {
                int depth = 0;
                for (std::uintptr_t c = object; c && depth < xm::unreal::kMaxClassDepth; c = ue.superOf(c), ++depth)
                    if (ue.nameOf(c) == g_line.setClass) {
                        s.classes.insert(object);
                        break;
                    }
            }
    }
    if (now - s.setsRead > std::chrono::seconds(2)) {
        s.setsRead = now;
        s.sets.clear();
        for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i) {
            const std::uintptr_t object = ue.object(i);
            if (object && s.classes.contains(ue.classOf(object)) && ue.outerOf(object) != pawn && !ue.nameOf(object).starts_with("Default__"))
                s.sets.push_back(object);
        }
        // A set gone takes its health with it: a new one made at its address starts afresh.
        const std::unordered_set<std::uintptr_t> listed(s.sets.begin(), s.sets.end());
        std::erase_if(s.previous, [&listed](const auto& entry) { return !listed.contains(entry.first); });
    }
    for (const std::uintptr_t set : s.sets) {
        const std::uintptr_t structure = ue.classOf(set);
        auto [entry, fresh] = s.offsets.try_emplace(structure);
        if (fresh)
            entry->second = ue.offsetOf(structure, g_line.health);
        const std::int32_t healthAt = entry->second;
        if (healthAt < 0)
            continue;
        const std::uintptr_t health = set + static_cast<std::uintptr_t>(healthAt);
        const float current = readNumber(health + xm::unreal::kAttributeCurrentValue);
        const auto last = s.previous.find(set);
        float kept = current;
        if (xm::unreal::killedByHit(last != s.previous.end() ? last->second : current, current)) {
            writeAttribute(health, 0.0f);
            kept = 0.0f;
        }
        s.previous[set] = kept;
    }
}

// "Kill nearby enemies", on the holder's thread: the hostiles line's enemies within kKillRangeCm lose their health.
void killNearby(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    g_state.setsRead = {}; // the characters of now
    look(ue, pawn);
    const auto here = objects::placeOf(ue, *g_host, pawn);
    const auto hostile = g_hostiles ? hostileObjects(ue, pawn) : std::unordered_set<std::uintptr_t>{};
    int killed = 0;
    std::string names;
    for (const std::uintptr_t set : here ? g_state.sets : std::vector<std::uintptr_t>{}) {
        const std::int32_t healthAt = ue.offsetOf(ue.classOf(set), g_line.health);
        const auto there = objects::placeOf(ue, *g_host, ue.outerOf(set));
        if (healthAt < 0 || !there || !g_hostiles || !hostile.contains(objects::follow(ue, *g_host, ue.outerOf(set), std::string_view(g_hostiles->fromCharacter))))
            continue;
        const double dx = (*there)[0] - (*here)[0], dy = (*there)[1] - (*here)[1], dz = (*there)[2] - (*here)[2];
        const std::uintptr_t health = set + static_cast<std::uintptr_t>(healthAt);
        if (dx * dx + dy * dy + dz * dz <= kKillRangeCm * kKillRangeCm && readNumber(health + xm::unreal::kAttributeCurrentValue) > 0) {
            writeAttribute(health, 0.0f);
            ++killed;
            names += " " + ue.nameOf(ue.outerOf(set));
        }
    }
    g_host->log(g_host, std::format("kill nearby enemies: {} of {} the game lists:{}", killed, hostile.size(), names).c_str());
    g_host->notify(xm::trf("Characters killed nearby: {}", killed).c_str());
}

} // namespace

bool kill(const xm::unreal::Reader& ue, std::uintptr_t character)
{
    const std::uintptr_t set = g_line.setClass.empty() ? 0 : ue.ownedBy(character, g_line.setClass);
    const std::int32_t healthAt = set ? ue.offsetOf(ue.classOf(set), g_line.health) : -1;
    if (healthAt < 0)
        return false;
    writeAttribute(set + static_cast<std::uintptr_t>(healthAt), 0.0f);
    return true;
}

std::function<bool(std::uintptr_t)> hostileTest(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    if (!g_host || !g_hostiles)
        return [](std::uintptr_t) { return false; };
    return [&ue, hostile = hostileObjects(ue, pawn)](std::uintptr_t character) {
        return hostile.contains(objects::follow(ue, *g_host, character, std::string_view(g_hostiles->fromCharacter)));
    };
}

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEnemies& line, std::optional<xm::ManifestHostiles> hostiles,
           Calls calls, PwPage* page)
{
    g_host = host;
    g_line = line;
    g_hostiles = std::move(hostiles);
    g_calls = std::move(calls);
    host->toggle(page, "Super damage", &g_superDamage);
    host->describe(page, descriptions::of("Super damage", "Other characters die from the first hit."));
    // Within 40 m, on demand: every enemy still alive there (the game's own list of the player's enemies) loses its
    // health, and the game runs its death. Without that list, no one: townsfolk and quest characters stay alive.
    static xm::unreal::Holder* s_holder = &holder;
    host->action(page, "Kill nearby enemies", [](void*) { s_holder->run(killNearby); }, nullptr);
    host->describe(page, descriptions::of("Kill nearby enemies", "Every enemy within 40 m dies, through the game's own death."));
    // One look waiting at most, ten times a second while a switch is on; the holder runs it with the character of now. One
    // waiting more than 2 s (dropped during a load) no longer blocks the next.
    std::thread([&holder] {
        static std::atomic<unsigned long long> queuedAt = 0; // GetTickCount64 when one was asked, 0 when none waits
        for (;; Sleep(100)) {
            const unsigned long long now = GetTickCount64();
            if (!std::atomic_ref(g_superDamage).load())
                continue;
            if (const unsigned long long asked = queuedAt; asked && now - asked < 2000)
                continue;
            queuedAt = now;
            holder.run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
                look(ue, pawn);
                queuedAt = 0;
            });
        }
    }).detach();
}

} // namespace enemies
