// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Teleport: positions of the character, kept per game with their map, through the engine's own functions.

#include "../common/module.hpp"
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
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace positions {
namespace {

using xm::modules::g_host;
using xm::modules::say;
xm::unreal::Holder* g_holder = nullptr;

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

std::mutex g_moving;                  // moving()
std::atomic<unsigned> g_teleports{0}; // teleports()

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
    const std::lock_guard lock(g_moving);
    ++g_teleports;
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
    if (!endArrival(g_now->ue)) // held far above a marker: no place to keep or to come back to
        return std::nullopt;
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

// From further than kNearCm, its ground may not be there yet: held in the air meanwhile, as from the map.
bool go(const saved::Place& place, std::string& why)
{
    constexpr double kNearCm = 10000; // 100 m
    const auto here = locationOf(g_now->ue, g_now->pawn);
    const std::array to{place.x, place.y, place.z};
    if (!here.empty() && std::hypot(vectorOf(here)[0] - to[0], vectorOf(here)[1] - to[1]) > kNearCm)
        return goHeld(g_now->ue, g_now->pawn, to, why);
    why = moveTo(g_now->ue, g_now->pawn, bytesOf(to, g_vectorSize));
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

// The place of the player's marker in the object that keeps it, among its map's places: the one whose record has an id of
// the player's list (one taken away leaves a hole there, no place's id).
std::optional<std::array<double, 3>> placeOfRecord(std::uintptr_t system, const xm::MarkerRecord& record)
{
    const auto tableAt = [&](std::int32_t table, std::int32_t stride) {
        return objects::tableEntries(*g_host, system + static_cast<std::uintptr_t>(table), stride);
    };
    std::vector<std::int32_t> ids;
    for (const std::uintptr_t entry : tableAt(record.ids, record.idStride))
        if (const auto id = objects::numberThrough(*g_host, entry, {record.id}))
            ids.push_back(*id);
    if (ids.empty())
        return std::nullopt;
    for (const std::uintptr_t entry : tableAt(record.places, record.placeStride)) {
        std::uintptr_t place = 0;
        float at[3] = {};
        if (const auto id = objects::numberThrough(*g_host, entry, {record.pointer, record.recordId}); id && std::ranges::contains(ids, *id) &&
            g_host->read(entry + static_cast<std::uintptr_t>(record.pointer), &place, sizeof place) &&
            g_host->read(place + static_cast<std::uintptr_t>(record.at), at, sizeof at))
            return std::array<double, 3>{at[0], at[1], at[2]};
    }
    return std::nullopt;
}

// Whether a move straight down to `lowest` met something: it stopped before the end of its way.
bool metGround(const std::vector<std::uint8_t>& there, double lowest)
{
    constexpr double kWholeWayCm = 1; // this near the end: nothing met
    return !there.empty() && vectorOf(there)[2] > lowest + kWholeWayCm;
}

void sayOfMarker(const std::string& text)
{
    say("teleport to the map's marker: " + text);
}

// The place of the player's marker at its offset in the object that keeps it; none while its X and Y are 0.
std::optional<std::array<double, 3>> placeAtOffset(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::uintptr_t system, std::int32_t offset)
{
    // The vector's size, floats (UE4) or doubles (UE5), as the engine's location says: read from reflection, no call.
    const auto location = locationFunction(ue, pawn);
    const std::size_t size = location ? static_cast<std::size_t>(location->returned.size) : 0;
    std::vector<std::uint8_t> raw(size, 0);
    if (!size || !g_host->read(system + static_cast<std::uintptr_t>(offset), raw.data(), raw.size()))
        return std::nullopt;
    const auto marker = vectorOf(raw);
    return marker[0] == 0 && marker[1] == 0 ? std::nullopt : std::optional(marker);
}

// Moved straight down from far above `place` until the character meets the ground (or a roof) there; false when it met
// none (not streamed in yet), or, said in `why`, when it could not be moved.
bool comeDown(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place, std::size_t size, std::string& why)
{
    constexpr double kHigh = 300000, kLow = -300000; // centimetres: above any ground, below any
    constexpr double kBackCm = 1000; // the engine stops a move a thousandth of its way before what it meets: 6 m here, a fall
    const std::vector<std::uint8_t> high = bytesOf({place[0], place[1], kHigh}, size);
    if (why = moveTo(ue, pawn, high); why.empty())
        why = moveTo(ue, pawn, bytesOf({place[0], place[1], kLow}, size), true);
    if (!why.empty())
        return false;
    if (const auto there = locationOf(ue, pawn); metGround(there, kLow)) {
        why = moveTo(ue, pawn, bytesOf({place[0], place[1], vectorOf(there)[2] - kBackCm}, size), true);
        return why.empty();
    }
    why = moveTo(ue, pawn, high); // rather than left under a ground still to come
    return false;
}

// A go to a place whose ground was not there yet: the character held above it, brought down again every kGroundLook until
// it meets the ground, or put back where it was after kGroundLooks. The holder's thread.
struct Arrival {
    std::array<double, 3> place;
    std::vector<std::uint8_t> from; // where the character was
    std::uintptr_t movement = 0;
    std::int32_t index = -1; // the component's, while it lives
    int looks = 0;           // kGroundLooks: given up, to be put back
    bool inPlace = false;    // on its ground, there or back: only to walk again
    int tries = 0;           // looks of every kind, kMostTries at most: a call that never passes would block every teleport
};
constexpr auto kGroundLook = std::chrono::seconds(1);
constexpr int kGroundLooks = 15;
constexpr int kMostTries = 90; // a second or more each: past the longest load seen (50 s)
std::optional<Arrival> g_arrival; // the one under way
unsigned g_arrivals = 0;          // begun so far: a look asked for an earlier one does nothing

// The character held brought down once more. False: no ground yet, to look again; true, the player told: on it (inPlace),
// or given up.
bool foundOrGivenUp(const xm::unreal::Reader& ue, std::uintptr_t pawn, Arrival& arrival)
{
    std::string why;
    arrival.inPlace = comeDown(ue, pawn, arrival.place, arrival.from.size(), why);
    if (!arrival.inPlace && why.empty() && ++arrival.looks < kGroundLooks)
        return false;
    if (arrival.inPlace) {
        keepWayBack(ue, pawn, arrival.from, arrival.place);
    } else {
        sayOfMarker(why.empty() ? "no ground met" : why);
        arrival.looks = kGroundLooks;
    }
    g_host->notify(arrival.inPlace ? xm::tr("Teleported to the map marker") : xm::tr("Could not go to the map marker"));
    return true;
}

// One look of the arrival under way; how long until the next, none once it has ended.
std::optional<std::chrono::seconds> look(const xm::unreal::Reader& ue, std::uintptr_t pawn, Arrival& arrival)
{
    if (++arrival.tries > kMostTries) {
        sayOfMarker("not put back, the game takes no call");
        g_arrival.reset();
        return std::nullopt;
    }
    // Not another character (a save loaded, a mount): the one held is then put back at once.
    if (!arrival.inPlace && objects::alive(ue, *g_host, arrival.movement, arrival.index) && movementOf(ue, pawn) == arrival.movement) {
        if (arrival.looks < kGroundLooks && !foundOrGivenUp(ue, pawn, arrival))
            return kGroundLook;
        if (!arrival.inPlace) { // put back, then held while the ground left streams in again; not taken: once more
            arrival.inPlace = moveTo(ue, pawn, arrival.from).empty();
            return arrival.inPlace ? kGroundWait : kGroundLook;
        }
    }
    return endArrival(ue) ? std::nullopt : std::optional(kGroundLook);
}

void lookAgain(std::chrono::seconds after)
{
    std::thread([after, asked = g_arrivals] {
        std::this_thread::sleep_for(after);
        g_holder->run([asked](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
            if (!g_arrival || asked != g_arrivals)
                return; // ended meanwhile
            if (const auto next = look(ue, pawn, *g_arrival))
                lookAgain(*next);
        });
    }).detach();
}

// The arrival begun, its first look `after`.
void await(Arrival arrival, std::chrono::seconds after)
{
    g_arrival = std::move(arrival);
    ++g_arrivals;
    lookAgain(after);
}

// The marker kept by the game (its altitude is not the ground's: a map click gives none), reached from far above, then
// moved straight down onto the ground there.
void goToMarker(void*)
{
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (!endArrival(ue)) { // clicked again while waiting for the ground
            g_host->notify(xm::tr("Could not go to the map marker"));
            return;
        }
        auto here = locationOf(ue, pawn);
        g_markerWalkedAt = 0;
        const auto marker = here.empty() ? std::nullopt : markerPlace(ue, pawn);
        if (!marker) {
            g_host->notify(xm::tr("No marker on the map"));
            return;
        }
        std::string why;
        if (comeDown(ue, pawn, *marker, here.size(), why)) {
            keepWayBack(ue, pawn, here, *marker);
            g_host->notify(xm::tr("Teleported to the map marker"));
            return;
        }
        const bool noGround = why.empty(); // else a call not taken (the game stuck in a load): put back once it takes one
        sayOfMarker(noGround ? "no ground met yet" : why);
        const std::uintptr_t movement = movementOf(ue, pawn);
        const bool held = movement && setWalking(ue, movement, false);
        const bool awaited = held || (movement && !noGround);
        if (awaited)
            await({*marker, std::move(here), movement, objects::indexOf(*g_host, movement), noGround ? 0 : kGroundLooks},
                  noGround ? kGroundLook : std::chrono::seconds(0));
        else
            moveTo(ue, pawn, here);
        if (!awaited || !noGround)
            g_host->notify(xm::tr("Could not go to the map marker"));
    });
}

// Whether that movement component is in its flying mode: Fly is on, nothing falls, and walking would end it.
bool flying(const xm::unreal::Reader& ue, std::uintptr_t movement)
{
    const std::uintptr_t at = movement ? objects::fieldAddress(ue, *g_host, movement, "MovementMode") : 0;
    std::uint8_t mode = 0;
    return at && g_host->read(at, &mode, sizeof mode) && mode == kFlying;
}

} // namespace

std::mutex& moving() { return g_moving; }
unsigned teleports() { return g_teleports; }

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
        // Not a default object, nor a component's template (outer: its class), whose fields stay empty.
        system = ue.firstOfClass(g_marker->objectClass, [&](std::uintptr_t object) {
            return !objects::isDefault(ue, object) && !ue.isClass(ue.outerOf(object));
        });
        index = objects::indexOf(*g_host, system);
    }
    if (!system)
        return std::nullopt;
    const auto marker = g_marker->record ? placeOfRecord(system, *g_marker->record) : placeAtOffset(ue, pawn, system, g_marker->offset);
    if (marker && g_markerSet && !g_markerSet(ue, pawn))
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

std::uintptr_t movementOf(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const std::uintptr_t at = objects::fieldAddress(ue, *g_host, pawn, "CharacterMovement");
    std::uintptr_t movement = 0;
    if (at)
        g_host->read(at, &movement, sizeof movement);
    return movement;
}

bool setWalking(const xm::unreal::Reader& ue, std::uintptr_t movement, bool walking)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(movement), "SetMovementMode");
    std::vector<std::uint8_t> params;
    return function && objects::callFilled(ue, *g_host, movement, function, {std::to_string(int{walking ? kWalking : kHeldStill}), "0"}, params).empty();
}

bool endArrival(const xm::unreal::Reader& ue)
{
    if (!g_arrival)
        return true;
    if (objects::alive(ue, *g_host, g_arrival->movement, g_arrival->index)) { // else a save loaded meanwhile
        // The character held (the component's Outer), not the one possessed now: it would stay held for good.
        if (!g_arrival->inPlace && !moveTo(ue, ue.outerOf(g_arrival->movement), g_arrival->from).empty())
            return false;
        g_arrival->inPlace = true;
        if (!setWalking(ue, g_arrival->movement, true))
            return false;
    }
    g_arrival.reset();
    return true;
}

bool arriving(std::uintptr_t movement)
{
    return g_arrival && g_arrival->movement == movement;
}

std::string settle(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    constexpr double kSettleCm = 5000; // 50 m: a shelter's middle is some 15 m up; past that, no floor was there to meet
    const auto here = locationOf(ue, pawn);
    if (here.empty())
        return "the character's position cannot be read";
    const auto [x, y, z] = vectorOf(here);
    const double lowest = z - kSettleCm;
    if (std::string failed = moveTo(ue, pawn, bytesOf({x, y, lowest}, here.size()), true); !failed.empty())
        return failed;
    // No floor met (not streamed in yet, or further down): put back, rather than left under a ground still to come.
    if (metGround(locationOf(ue, pawn), lowest))
        return "";
    const std::string back = moveTo(ue, pawn, here);
    return back.empty() ? "no floor met" : "no floor met, and not put back: " + back;
}

bool goHeld(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place, std::string& why, bool settled)
{
    static std::atomic<unsigned> holds{0};  // teleports held in the air so far
    static std::uintptr_t lastHeld = 0;     // the movement component the last one held (the holder's thread)
    if (!endArrival(ue)) { // before the hold: it lets the character walk
        why = kStillHeld;
        return false;
    }
    const std::uintptr_t movement = movementOf(ue, pawn);
    const bool held = movement && !flying(ue, movement) && setWalking(ue, movement, false);
    const bool gone = goTo(ue, pawn, place, why);
    if (held && !gone)
        setWalking(ue, movement, true); // not moved: walking at once
    else if (held) {
        lastHeld = movement;
        std::thread([hold = ++holds, movement, index = objects::indexOf(*g_host, movement), settled] {
            std::this_thread::sleep_for(kGroundWait);
            // The component held, not the pawn then possessed (a mount left meanwhile would stay held for good).
            g_holder->run([hold, movement, index, settled](const xm::unreal::Reader& ue, std::uintptr_t now) {
                const bool heldAgain = hold != holds && lastHeld == movement; // a later teleport's: its own wait lets it land
                if (heldAgain || arriving(movement) || !objects::alive(ue, *g_host, movement, index) || flying(ue, movement))
                    return; // flying: Fly turned on meanwhile
                if (settled && movementOf(ue, now) == movement) // only the character held is set down: `now` may be another
                    if (const std::string failed = settle(ue, now); !failed.empty())
                        say("teleport: down to the floor: " + failed);
                setWalking(ue, movement, true);
            });
        }).detach();
    }
    return gone;
}

std::string leaving(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place,
                    const std::function<std::string()>& travel)
{
    if (!endArrival(ue))
        return kStillHeld;
    auto here = locationOf(ue, pawn); // before: the travel may move the character at once
    std::string why = travel();
    if (why.empty() && !here.empty())
        keepWayBack(ue, pawn, here, place);
    return why;
}

void add(const PwHost& host, xm::unreal::Holder& holder, PwPage* world, std::string file, std::optional<xm::ManifestMarker> marker,
         MarkerSet isSet)
{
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
