// Teleport: positions of the character, kept per game with their map, through the engine's own functions.

#include "../common/positions.hpp"
#include "place_bytes.hpp"
#include "positions.hpp"

#include "core/i18n.hpp"
#include "objects.hpp"
#include "unreal/calls.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace positions {
namespace {

const PwHost* g_host = nullptr;
xm::unreal::Holder* g_holder = nullptr;

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

namespace saved = xm::modules::positions;

// The size of the game's FVector, as last read from the game or from the positions kept.
std::atomic<std::size_t> g_vectorSize = kDoubles;

std::string textOf(const saved::Place& place)
{
    return hexOf(bytesOf({place.x, place.y, place.z}, g_vectorSize));
}

bool readText(const std::string& text, saved::Place& place)
{
    const auto bytes = bytesFrom(text);
    if (!bytes)
        return false;
    const auto [x, y, z] = vectorOf(*bytes);
    place.x = x, place.y = y, place.z = z;
    g_vectorSize = bytes->size();
    return true;
}

// The world the character is in: its level's Outer.
std::string mapOf(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    return ue.nameOf(ue.outerOf(ue.outerOf(pawn)));
}

// The engine's K2_GetActorLocation of the character's class, and its ReturnValue: an FVector of floats (12 bytes, UE4)
// or doubles (24, UE5), the size every place here is written in.
struct LocationFunction {
    std::uintptr_t function = 0;
    xm::unreal::Field returned{};
};
std::optional<LocationFunction> locationFunction(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(pawn), "K2_GetActorLocation");
    for (const auto& p : function ? ue.fields(function) : decltype(ue.fields(function)){})
        if (p.name == "ReturnValue" && (p.size == kFloats || p.size == kDoubles) && p.offset >= 0 && p.offset < 64)
            return LocationFunction{function, p};
    return std::nullopt;
}

// K2_GetActorLocation on the character: its FVector, or empty.
std::vector<std::uint8_t> locationOf(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const auto location = locationFunction(ue, pawn);
    if (!location)
        return {};
    const auto& p = location->returned;
    std::vector<std::uint8_t> params(static_cast<std::size_t>(p.offset + p.size), 0);
    if (!calls::call(pawn, location->function, params.data()).empty())
        return {};
    g_vectorSize = static_cast<std::size_t>(p.size);
    return {params.begin() + p.offset, params.end()};
}

// K2_SetActorLocation(location, teleport; swept: stopped by what it meets on the way): "" on success.
std::string moveTo(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::vector<std::uint8_t>& location, bool swept = false)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(pawn), "K2_SetActorLocation");
    if (!function)
        return "K2_SetActorLocation not found";
    const auto parameters = ue.fields(function);
    std::size_t size = 16;
    for (const auto& p : parameters) {
        if (p.offset < 0 || p.size < 0 || p.offset + p.size > 4096)
            return "unexpected parameters";
        size = std::max(size, static_cast<std::size_t>(p.offset + p.size));
    }
    std::vector<std::uint8_t> params(size, 0);
    bool placed = false;
    for (const auto& p : parameters) {
        if (p.name == "NewLocation" && static_cast<std::size_t>(p.size) == location.size()) {
            std::memcpy(params.data() + p.offset, location.data(), location.size());
            placed = true;
        } else if (p.name == "bTeleport") {
            params[static_cast<std::size_t>(p.offset)] = 1; // no physics on the way
        } else if (p.name == "bSweep") {
            params[static_cast<std::size_t>(p.offset)] = swept ? 1 : 0;
        }
    }
    if (!placed)
        return "the position was taken in another engine version";
    return calls::call(pawn, function, params.data());
}

// ---- The shared pages' engine: their jobs run on the holder's thread, with its reader and the character of then.

struct Now {
    const xm::unreal::Reader& ue;
    std::uintptr_t pawn;
};
const Now* g_now = nullptr; // during a job (the holder's thread)

void onHolder(std::function<void()> job)
{
    g_holder->run([job = std::move(job)](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        const Now now{ue, pawn};
        g_now = &now;
        job();
        g_now = nullptr;
    });
}

saved::Place placeAt(std::string map, const std::vector<std::uint8_t>& location)
{
    const auto [x, y, z] = vectorOf(location);
    return {std::move(map), x, y, z};
}

std::optional<saved::Place> here()
{
    const auto location = locationOf(g_now->ue, g_now->pawn);
    if (location.empty()) {
        say("teleport: the character's position cannot be read");
        return std::nullopt;
    }
    std::string map = mapOf(g_now->ue, g_now->pawn);
    if (map.empty()) { // kept without its map, the position would be left out at the next start
        say("teleport: the character's map cannot be read");
        return std::nullopt;
    }
    return placeAt(std::move(map), location);
}

bool go(const saved::Place& place, std::string& why)
{
    why = moveTo(g_now->ue, g_now->pawn, bytesOf({place.x, place.y, place.z}, g_vectorSize));
    return why.empty();
}

std::optional<xm::ManifestMarker> g_marker;
MarkerSet g_markerSet;
// When markerPlace last walked the object table for the marker's object (the holder's thread): the Overlay page asks
// each second, so a missing one is looked for every 10 s; the player's Go to the map marker looks at once.
unsigned long long g_markerWalkedAt = 0;
constexpr unsigned long long kMarkerWalkMs = 10000;
constexpr double kSamePlaceCm = 3000; // a map click's precision, and more: a go from there is a second one

// After a go from `here` to `to`: `here` becomes the way back, unless the character was already there (a second go),
// where the point before the first one stays.
void keepWayBack(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::vector<std::uint8_t>& here, const std::array<double, 3>& to)
{
    const saved::Place from = placeAt(mapOf(ue, pawn), here);
    const bool there = std::hypot(from.x - to[0], from.y - to[1]) <= kSamePlaceCm;
    saved::keepLastPoint(from, [&](const saved::Place& kept) { return there && kept.map == from.map; });
}

// The marker kept by the game (its altitude is not the ground's: a map click gives none), reached from far above, then
// moved straight down until the character meets the ground (or a roof) there.
void goToMarker(void*)
{
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        auto here = locationOf(ue, pawn);
        g_markerWalkedAt = 0;
        const auto marker = here.empty() ? std::nullopt : markerPlace(ue, pawn);
        if (!marker) {
            g_host->notify(xm::tr("No marker on the map"));
            return;
        }
        constexpr double kHigh = 300000, kLow = -300000; // centimetres: above any ground, below any
        const std::string up = moveTo(ue, pawn, bytesOf({(*marker)[0], (*marker)[1], kHigh}, here.size()));
        const std::string down = up.empty() ? moveTo(ue, pawn, bytesOf({(*marker)[0], (*marker)[1], kLow}, here.size()), true) : up;
        if (!down.empty()) {
            say("teleport to the map's marker: " + down);
            g_host->notify(xm::tr("Could not go to the map marker"));
            return;
        }
        keepWayBack(ue, pawn, here, *marker);
        g_host->notify(xm::tr("Teleported to the map marker"));
    });
}

} // namespace

std::optional<std::array<double, 3>> markerPlace(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    // The object that keeps it: looked for once (a walk of the object table), then kept while it lives.
    static std::uintptr_t system = 0;
    static std::int32_t index = -1;
    if (!g_marker)
        return std::nullopt;
    if (system && !objects::alive(ue, *g_host, system, index))
        system = 0; // freed
    if (!system && GetTickCount64() - g_markerWalkedAt > kMarkerWalkMs) {
        g_markerWalkedAt = GetTickCount64();
        for (std::size_t i = 0, count = ue.objectCount(); i < count && !system; ++i)
            if (const std::uintptr_t object = ue.object(i);
                // Not a default object, nor a component's template (outer: its class), whose fields stay empty.
                object && ue.isA(object, g_marker->objectClass) && !objects::isDefault(ue, object) &&
                !ue.isClass(ue.outerOf(object))) {
                system = object;
                index = static_cast<std::int32_t>(i);
            }
    }
    // The vector's size, floats (UE4) or doubles (UE5), as the engine's location says: read from reflection, no call.
    const auto location = locationFunction(ue, pawn);
    const std::size_t size = location ? static_cast<std::size_t>(location->returned.size) : 0;
    std::vector<std::uint8_t> raw(size, 0);
    if (!system || !size || !g_host->read(system + static_cast<std::uintptr_t>(g_marker->offset), raw.data(), raw.size()))
        return std::nullopt;
    const auto marker = vectorOf(raw);
    if ((marker[0] == 0 && marker[1] == 0) || (g_markerSet && !g_markerSet(ue, pawn)))
        return std::nullopt;
    return marker;
}

bool goTo(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place, std::string& why)
{
    auto here = locationOf(ue, pawn);
    why = here.empty() ? "the character's position cannot be read" : moveTo(ue, pawn, bytesOf(place, here.size()));
    if (!why.empty())
        return false;
    keepWayBack(ue, pawn, here, place);
    return true;
}

std::string settle(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    constexpr double kSettleCm = 5000; // 50 m: a shelter's middle is some 15 m up; past that, no floor was there to meet
    constexpr double kWholeWayCm = 1; // this near the end of the way: nothing met
    const auto here = locationOf(ue, pawn);
    if (here.empty())
        return "the character's position cannot be read";
    const auto [x, y, z] = vectorOf(here);
    const double lowest = z - kSettleCm;
    if (std::string failed = moveTo(ue, pawn, bytesOf({x, y, lowest}, here.size()), true); !failed.empty())
        return failed;
    // No floor met (not streamed in yet, or further down): put back, rather than left under a ground still to come.
    const auto there = locationOf(ue, pawn);
    if (!there.empty() && vectorOf(there)[2] > lowest + kWholeWayCm)
        return "";
    const std::string back = moveTo(ue, pawn, here);
    return back.empty() ? "no floor met" : "no floor met, and not put back: " + back;
}

std::string leaving(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place,
                    const std::function<std::string()>& travel)
{
    auto here = locationOf(ue, pawn); // before: the travel may move the character at once
    std::string why = travel();
    if (why.empty() && !here.empty())
        keepWayBack(ue, pawn, here, place);
    return why;
}

void add(const PwHost& host, xm::unreal::Holder& holder, PwPage* world, std::string file, std::optional<xm::ManifestMarker> marker,
         MarkerSet isSet)
{
    g_host = &host;
    g_holder = &holder;
    saved::add(host, world, std::move(file), {here, go, onHolder, textOf, readText}, [&] {
        if (!marker)
            return;
        g_marker = std::move(marker);
        g_markerSet = std::move(isSet);
        host.action(world, "Go to the map marker", goToMarker, nullptr);
        host.describe(world, "To the marker set on the game's map, on the ground there.");
    });
}

} // namespace positions
