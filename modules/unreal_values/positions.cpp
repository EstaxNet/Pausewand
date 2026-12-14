// Teleport: positions of the character, kept per game with their map, through the engine's own functions.

#include "../common/stored.hpp"
#include "positions.hpp"

#include "core/i18n.hpp"
#include "objects.hpp"
#include "unreal/calls.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <sstream>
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

struct Position {
    std::string map;                    // the world it was taken in ("L_Main")
    std::string name;                   // "Position 3", or the player's
    std::vector<std::uint8_t> location; // the FVector as the game has it: 12 bytes (Unreal 4) or 24 (Unreal 5)
    std::uint32_t id = 0;               // while the game runs: names change, ids do not
};
std::uint32_t g_nextPositionId = 1;

// A position as its page shows it: the name being edited, and the position it belongs to.
struct PositionRow {
    std::uint32_t id;
    char name[64];
};
std::mutex g_positionsLock;
std::vector<Position> g_positions;    // newest last
std::optional<Position> g_lastPoint;  // where the character was before the last teleport
std::string g_positionsFile; // in Pausewand.pak: teleport/<exe>.txt
std::deque<PositionRow> g_positionRows; // what the Saved positions page shows, at stable addresses for its pages
constexpr std::size_t kKeptPositions = 20;

std::string hexOf(const std::vector<std::uint8_t>& bytes)
{
    std::string text;
    for (const std::uint8_t byte : bytes)
        text += std::format("{:02x}", byte);
    return text;
}

void savePositions()
{
    std::string text;
    for (const Position& position : g_positions)
        text += position.map + '\t' + position.name + '\t' + hexOf(position.location) + '\n';
    g_host->fileWrite(g_positionsFile.c_str(), text.data(), text.size());
}

void loadPositions()
{
    std::istringstream file(xm::modules::stored(g_host, g_positionsFile).value_or(""));
    for (std::string line; std::getline(file, line);) {
        const auto a = line.find('\t'), b = line.find('\t', a + 1);
        if (a == std::string::npos || b == std::string::npos)
            continue;
        Position position{line.substr(0, a), line.substr(a + 1, b - a - 1), {}};
        const std::string hex = line.substr(b + 1);
        // A file edited by hand may hold anything: a pair that is not hex leaves the line out (an exception here would end
        // the game at start).
        bool readable = true;
        for (std::size_t i = 0; readable && i + 1 < hex.size(); i += 2) {
            std::uint8_t byte = 0;
            const auto [end, failure] = std::from_chars(hex.data() + i, hex.data() + i + 2, byte, 16);
            readable = failure == std::errc{} && end == hex.data() + i + 2;
            position.location.push_back(byte);
        }
        if (!readable)
            continue;
        position.id = g_nextPositionId++;
        if (position.location.size() == 12 || position.location.size() == 24)
            g_positions.push_back(std::move(position));
    }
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
        if (p.name == "ReturnValue" && (p.size == 12 || p.size == 24) && p.offset >= 0 && p.offset < 64)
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

void savePosition(void*)
{
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        auto location = locationOf(ue, pawn);
        if (location.empty()) {
            say("teleport: the character's position cannot be read");
            g_host->notify(xm::tr("The position could not be read"));
            return;
        }
        const std::lock_guard lock(g_positionsLock);
        int number = 1;
        for (const Position& position : g_positions)
            if (position.name.starts_with("Position "))
                number = std::max(number, std::atoi(position.name.c_str() + 9) + 1);
        g_positions.push_back({mapOf(ue, pawn), std::format("Position {}", number), std::move(location), g_nextPositionId++});
        if (g_positions.size() > kKeptPositions)
            g_positions.erase(g_positions.begin());
        savePositions();
        say("teleport: " + g_positions.back().name + " saved in " + g_positions.back().map);
        g_host->notify(xm::trf("Position saved: {}", g_positions.back().name).c_str());
    });
}

// Moves the character to `target`, keeping where it was as the last point.
void teleport(Position target)
{
    g_holder->run([target](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        if (mapOf(ue, pawn) != target.map) {
            g_host->notify(xm::trf("{} is on another map ({})", target.name, target.map).c_str());
            return;
        }
        auto here = locationOf(ue, pawn);
        if (const std::string failed = moveTo(ue, pawn, target.location); !failed.empty()) {
            say("teleport to " + target.name + ": " + failed);
            g_host->notify(xm::trf("Could not go to {}", target.name).c_str());
            return;
        }
        {
            const std::lock_guard lock(g_positionsLock);
            if (!here.empty())
                g_lastPoint = Position{target.map, "Last point", std::move(here)};
        }
        g_host->notify(xm::trf("Teleported: {}", xm::tr(target.name.c_str())).c_str());
    });
}

std::optional<xm::ManifestMarker> g_marker;
MarkerSet g_markerSet;
// When markerPlace last walked the object table for the marker's object (the holder's thread): the Overlay page asks
// each second, so a missing one is looked for every 10 s; the player's Go to the map marker looks at once.
unsigned long long g_markerWalkedAt = 0;
constexpr unsigned long long kMarkerWalkMs = 10000;
constexpr double kSamePlaceCm = 3000; // a map click's precision, and more: a go from there is a second one

// An FVector as doubles, from 12 (floats) or 24 bytes, and back in the same size.
std::array<double, 3> vectorOf(const std::vector<std::uint8_t>& bytes)
{
    std::array<double, 3> v{};
    for (std::size_t i = 0; i < 3; ++i)
        if (bytes.size() == 24) {
            std::memcpy(&v[i], bytes.data() + 8 * i, 8);
        } else {
            float f = 0;
            std::memcpy(&f, bytes.data() + 4 * i, 4);
            v[i] = f;
        }
    return v;
}

std::vector<std::uint8_t> bytesOf(const std::array<double, 3>& v, std::size_t size)
{
    std::vector<std::uint8_t> bytes(size, 0);
    for (std::size_t i = 0; i < 3; ++i)
        if (size == 24) {
            std::memcpy(bytes.data() + 8 * i, &v[i], 8);
        } else {
            const float f = static_cast<float>(v[i]);
            std::memcpy(bytes.data() + 4 * i, &f, 4);
        }
    return bytes;
}

// After a go from `here` to `to`: `here` becomes the way back, unless the character was already there (a second go),
// where the point before the first one stays.
void keepWayBack(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::vector<std::uint8_t> here, const std::array<double, 3>& to)
{
    const auto from = vectorOf(here);
    std::string map = mapOf(ue, pawn);
    const std::lock_guard lock(g_positionsLock);
    if (!g_lastPoint || g_lastPoint->map != map || std::hypot(from[0] - to[0], from[1] - to[1]) > kSamePlaceCm)
        g_lastPoint = Position{std::move(map), "Last point", std::move(here)};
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
        keepWayBack(ue, pawn, std::move(here), *marker);
        g_host->notify(xm::tr("Teleported to the map marker"));
    });
}

void backToLastPoint(void*)
{
    std::optional<Position> last;
    {
        const std::lock_guard lock(g_positionsLock);
        last = g_lastPoint;
    }
    if (last)
        teleport(*last);
    else
        g_host->notify(xm::tr("No last point yet: it is kept at each teleport"));
}

Position* positionOf(const PositionRow& row) // under g_positionsLock
{
    const auto found = std::ranges::find(g_positions, row.id, &Position::id);
    return found == g_positions.end() ? nullptr : &*found;
}

void goToPosition(void* user)
{
    std::optional<Position> found;
    {
        const std::lock_guard lock(g_positionsLock);
        if (const Position* position = positionOf(*static_cast<PositionRow*>(user)))
            found = *position;
    }
    if (found)
        teleport(*found);
}

// The name typed on the position's page: kept, or the old one back if it was emptied.
void renamePosition(void* user)
{
    auto& row = *static_cast<PositionRow*>(user);
    const std::lock_guard lock(g_positionsLock);
    Position* position = positionOf(row);
    if (!position)
        return;
    std::string name = row.name;
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    if (name.empty()) {
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        return;
    }
    position->name = name;
    savePositions();
}

void forgetPosition(void* user)
{
    const std::lock_guard lock(g_positionsLock);
    const auto& row = *static_cast<PositionRow*>(user);
    std::erase_if(g_positions, [&](const Position& position) { return position.id == row.id; });
    savePositions();
    g_host->notify(xm::trf("Forgotten: {}", row.name).c_str());
}

void forgetPositions(void*)
{
    const std::lock_guard lock(g_positionsLock);
    g_positions.clear();
    savePositions();
    g_host->notify(xm::tr("Saved positions forgotten"));
}

// One position's page: go there, its name, forget it.
void fillPosition(PwPage* page, void* user)
{
    auto& row = *static_cast<PositionRow*>(user);
    const std::lock_guard lock(g_positionsLock);
    const Position* position = positionOf(row);
    if (!position) {
        g_host->decorate(page, "world", "This position was forgotten.");
        return;
    }
    g_host->decorate(page, "world", position->map.c_str());
    g_host->action(page, "Go there", goToPosition, &row);
    g_host->text(page, "Name", row.name, sizeof(row.name), renamePosition, &row);
    g_host->action(page, "Forget this position", forgetPosition, &row);
}

void fillPositions(PwPage* page, void*)
{
    const std::lock_guard lock(g_positionsLock);
    g_positionRows.clear();
    g_host->decorate(page, "world", xm::later("Saved positions: {}", g_positions.size()).c_str());
    for (auto position = g_positions.rbegin(); position != g_positions.rend(); ++position) {
        PositionRow& row = g_positionRows.emplace_back(PositionRow{position->id, {}});
        std::snprintf(row.name, sizeof(row.name), "%s", position->name.c_str());
        g_host->dynamic(page, position->name.c_str(), fillPosition, &row);
        g_host->describe(page, position->map.c_str());
    }
    if (!g_positions.empty()) {
        g_host->action(page, "Forget every saved position", forgetPositions, nullptr);
        g_host->describe(page, "Of every map, in this game.");
    }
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
                object && ue.isA(object, g_marker->objectClass) && !ue.nameOf(object).starts_with("Default__") &&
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
    keepWayBack(ue, pawn, std::move(here), place);
    return true;
}

std::string leaving(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& place,
                    const std::function<std::string()>& travel)
{
    auto here = locationOf(ue, pawn); // before: the travel may move the character at once
    std::string why = travel();
    if (why.empty() && !here.empty())
        keepWayBack(ue, pawn, std::move(here), place);
    return why;
}

void add(const PwHost& host, xm::unreal::Holder& holder, PwPage* world, std::string file, std::optional<xm::ManifestMarker> marker,
         MarkerSet isSet)
{
    g_host = &host;
    g_holder = &holder;
    g_positionsFile = std::move(file);
    loadPositions();
    host.action(world, "Save this position", savePosition, nullptr);
    host.describe(world, "Where the character stands, kept for this game and its map.");
    if (marker) {
        g_marker = std::move(marker);
        g_markerSet = std::move(isSet);
        host.action(world, "Go to the map marker", goToMarker, nullptr);
        host.describe(world, "To the marker set on the game's map, on the ground there.");
    }
    host.action(world, "Back to the last point", backToLastPoint, nullptr);
    host.describe(world, "Where the character was before the last teleport.");
    host.dynamic(world, "Saved positions", fillPositions, nullptr);
}

} // namespace positions
