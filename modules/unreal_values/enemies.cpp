// Super damage: every 100 ms, on the holder's thread, each character other than the player that lost health is killed, by
// the rule in unreal/enemies.hpp. What it applies to comes from the manifest's enemies line.

#include "enemies.hpp"

#include "descriptions.hpp"

#include "unreal/enemies.hpp"

#include <pausewand.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace enemies {
namespace {

const PwHost* g_host = nullptr;
xm::ManifestEnemies g_line;
bool g_superDamage = false;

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

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestEnemies& line, PwPage* page)
{
    g_host = host;
    g_line = line;
    host->toggle(page, "Super damage", &g_superDamage);
    host->describe(page, descriptions::of("Super damage", "Other characters die from the first hit."));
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
