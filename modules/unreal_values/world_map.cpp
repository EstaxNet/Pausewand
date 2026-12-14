// The Map tab of an Unreal game, a layer per worldmap line: each tile a texture loaded through the engine (objects::loadAsset, as the artwork
// line's; one already loaded comes back at once), kept from garbage collection, followed down to its Direct3D texture
// and handed to the menu; the character's place read once a second. With mapplaces, the places of a DataTable's rows,
// read once the world is in, gone to by the game's own travel (maptravel: an actor spawned with the row's name) or by
// K2_SetActorLocation (positions::goTo). The page is modules/common/map_page's.

#include "world_map.hpp"

#include "objects.hpp"
#include "overlay.hpp"
#include "positions.hpp"
#include "core/i18n.hpp"
#include "core/manifest.hpp"
#include "unreal/calls.hpp"
#include "unreal/holder.hpp"
#include "../common/map_page.hpp"
#include "../common/overlay_screen.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <cstring>
#include <format>
#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <charconv>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace worldmap {
namespace {

constexpr int kMostTries = 30;           // passes a loaded texture may take to get its Direct3D texture
constexpr std::size_t kLoadsPerPass = 12;
// A teleported character held in the air (movement mode none) this long, while the place's ground streams in: landed
// before it, he would fall through (seen in one game: he came back to his last rest point, the game saving meanwhile).
constexpr auto kGroundWait = std::chrono::seconds(6);
constexpr const char* kMoveNone = "0";
constexpr const char* kMoveWalking = "1"; // EMovementMode // tiles loaded in one holder pass (about 20 a second): the game's frame first

const PwHost* g_host = nullptr;
xm::unreal::Holder* g_holder = nullptr;

// A tile: asked, then loaded (its texture), then shown (its Direct3D texture); or none (no such texture).
struct Tile {
    enum class State { Unasked, Asked, Shown, None } state = State::Unasked;
    std::uintptr_t texture = 0, native = 0;
    int tries = 0;
};

// A layer: a worldmap line and what is read of it.
struct Layer {
    xm::ManifestWorldMap line;
    std::vector<Tile> tiles;                 // by row from the top, then column (under g_lock)
    std::optional<mappage::Point> player;    // where the character is on the picture (under g_lock)
    std::vector<mappage::Place> places;      // the mapplace rows found, names in English, translated when shown (g_lock)
    std::vector<std::string> placeRows;      // each place's row name, for the game's own travel (maptravel) (g_lock)
    bool placesRead = false;                 // the table read (the holder's thread only)
    std::string name;                        // as the game names it (maplabel), "" until read (g_lock)
    bool nameRead = false;                   // the holder's thread only
    // The overlay's +map lines' things met on it, by actor's name (rememberThings; under g_lock).
    struct Thing {
        std::size_t line = 0;          // its mark line
        std::array<double, 3> at{};    // centimetres
        mappage::Point point;          // on the picture
        std::string title;
        bool usedUp = false;
        bool seenNow = false;          // seen this session: gone from the game near the character, picked up
        std::uintptr_t definition = 0; // its item's, once seen this session (its picture); not kept
        std::optional<unsigned> missedSince; // the overlay's walks when first missed near the character; none while seen
    };
    std::map<std::string, Thing> things;
};

std::mutex g_lock;                                           // guards the layers' tiles, points, places, and the queue
std::vector<Layer> g_layers;                                 // sized once at start
std::vector<std::pair<std::size_t, std::size_t>> g_waiting;  // tiles asked (layer, index), not shown yet
std::atomic<bool> g_passQueued = false;                      // one tiles pass at a time
std::atomic<unsigned> g_holds = 0;                           // teleports held in the air so far (moveHeld)
std::uintptr_t g_lastHeld = 0;                               // the movement component the last one held (the holder's thread)

std::vector<xm::ManifestDetect> g_marks;            // the overlay's mark lines (start's)
std::function<void*(std::uintptr_t)> g_picture;     // start's: an item definition's icon
std::vector<std::optional<std::size_t>> g_thingKinds; // by mark line: its kind on the page (+map lines)
bool g_thingsChanged = false;                         // under g_lock: not saved yet
const char* const kThingsFile = "map-things.txt";     // a thing a line: layer, actor, mark line, x y z, u v, used up, title
constexpr std::size_t kThingFields = 10;

// The tile's texture path: {x} its column, {y} its row from the top.
std::string pathOf(const xm::ManifestWorldMap& line, int column, int row)
{
    std::string path = line.path;
    for (const auto& [field, value] : {std::pair{std::string("{x}"), column}, std::pair{std::string("{y}"), row}})
        for (std::size_t at = path.find(field); at != std::string::npos; at = path.find(field, at))
            path.replace(at, field.size(), std::to_string(value));
    return path;
}

// The holder's thread: a few waiting tiles loaded and followed down to Direct3D; asked again while some wait.
void tilesPass(const xm::unreal::Reader& ue)
{
    std::vector<std::pair<std::size_t, std::size_t>> waiting;
    {
        const std::lock_guard lock(g_lock);
        waiting = g_waiting;
    }
    std::size_t loads = 0;
    for (auto it = waiting.rbegin(); it != waiting.rend(); ++it) { // the newest first: what is on screen now
        const auto [layer, index] = *it;
        const xm::ManifestWorldMap& line = g_layers[layer].line;
        Tile tile;
        {
            const std::lock_guard lock(g_lock);
            tile = g_layers[layer].tiles[index];
        }
        const int column = static_cast<int>(index % line.columns), row = static_cast<int>(index / line.columns);
        if (!tile.texture) {
            if (loads >= kLoadsPerPass)
                continue;
            if (!calls::worldSettled(ue)) {
                static bool said = false;
                if (!std::exchange(said, true))
                    g_host->log(g_host, "map: tiles wait for the world to settle");
                continue; // later: loadAsset refuses during a travel
            }
            ++loads;
            const std::string path = pathOf(line, column, row);
            tile.texture = objects::loadAsset(ue, *g_host, path, false); // one already loaded comes back at once
            if (tile.texture)
                calls::keep(ue, tile.texture);
            else
                g_host->log(g_host, ("map: cannot load " + path).c_str());
        }
        if (tile.texture)
            tile.native = objects::nativeOf(*g_host, tile.texture, line.offsets);
        if (tile.native)
            g_host->keep(reinterpret_cast<void*>(tile.native));
        const bool done = !tile.texture || tile.native || ++tile.tries >= kMostTries;
        if (tile.texture && !tile.native && done)
            g_host->log(g_host, ("map: no Direct3D texture under " + pathOf(line, column, row) + " (the worldmap line's offsets?)").c_str());
        tile.state = tile.native ? Tile::State::Shown : done ? Tile::State::None : Tile::State::Asked;
        const std::lock_guard lock(g_lock);
        g_layers[layer].tiles[index] = tile;
        if (done)
            std::erase(g_waiting, *it);
    }
}

// A tiles pass asked of the holder, unless one is waiting.
void askPass()
{
    if (g_passQueued.exchange(true))
        return;
    g_holder->run([](const xm::unreal::Reader& ue, std::uintptr_t) {
        tilesPass(ue);
        g_passQueued = false;
        const std::lock_guard lock(g_lock);
        if (!g_waiting.empty())
            askPass();
    });
}

// Numbers as a parameter's bytes for calls::fillParams ("hex:..."): doubles (Unreal 5) or floats (Unreal 4).
std::string hexOf(std::initializer_list<double> values, bool doubles)
{
    std::string hex = "hex:";
    for (const double value : values) {
        std::uint8_t bytes[8] = {};
        const float narrow = static_cast<float>(value);
        doubles ? std::memcpy(bytes, &value, 8) : std::memcpy(bytes, &narrow, 4);
        for (int i = 0; i < (doubles ? 8 : 4); ++i)
            hex += std::format("{:02X}", bytes[i]);
    }
    return hex;
}

// A world place on the picture, in pixels from its bottom left.
mappage::Point pointOf(const xm::ManifestWorldMap& line, const std::array<double, 3>& place)
{
    const auto axis = [&](char name, int sign) { return sign * (name == 'X' ? place[0] : place[1]); };
    return {(axis(line.rightAxis, line.rightSign) - line.left) * line.scale, (axis(line.upAxis, line.upSign) - line.bottom) * line.scale};
}

// Set when the game's projection cannot be asked at all (no live object, no such function, a call refused), as opposed
// to places it puts on no map of the line. The holder's thread.
bool g_projectionFailed = false;

// Where the game itself puts world places on its map (mapproject): its object's function asked, its answer in
// fractions of the picture from the top left; none outside that map (0, 0) or when it cannot be asked (said once,
// g_projectionFailed set). All the places in one pass of the game thread per map id. The holder's thread.
std::vector<std::optional<mappage::Point>> projected(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                                     const std::vector<std::array<double, 3>>& places)
{
    // A missing object looked for again only this long after (a whole object array walk).
    constexpr auto kLookAgain = std::chrono::seconds(5);
    struct Found {
        std::uintptr_t object = 0;
        std::int32_t index = 0;
        std::chrono::steady_clock::time_point looked{};
    };
    static std::map<std::string, Found> found; // by class: the layers' lines often name the same object
    static std::string said;
    std::vector<std::optional<mappage::Point>> points(places.size());
    const auto say = [](const std::string& why) {
        if (why != said)
            g_host->log(g_host, ("map: " + why).c_str());
        said = why;
    };
    const auto fail = [&](const std::string& why) {
        say(why);
        g_projectionFailed = true;
        return points;
    };
    auto& [object, index, looked] = found[line.projectClass];
    if (!object || !objects::alive(ue, *g_host, object, index)) {
        object = 0;
        const auto now = std::chrono::steady_clock::now();
        if (now - looked < kLookAgain)
            return fail("no live " + line.projectClass);
        looked = now;
        const std::uintptr_t wanted = ue.findClass(line.projectClass);
        for (std::size_t i = 0, count = wanted ? ue.objectCount() : 0; i < count && !object; ++i)
            if (const std::uintptr_t candidate = ue.object(i); candidate && ue.classOf(candidate) == wanted &&
                                                               !ue.nameOf(candidate).starts_with("Default__"))
                object = candidate;
        if (!object)
            return fail("no live " + line.projectClass);
        index = objects::indexOf(*g_host, object);
    }
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), line.projectFunction);
    std::int32_t vectorSize = 0, returnAt = -1, returnSize = 0;
    for (const xm::unreal::Field& f : function ? ue.fields(function) : std::vector<xm::unreal::Field>{}) {
        if (f.flags & xm::unreal::kReturnParm)
            returnAt = f.offset, returnSize = f.size;
        else if (f.type == "StructProperty" && !vectorSize)
            vectorSize = f.size;
    }
    if (!function || (vectorSize != 24 && vectorSize != 12) || (returnSize != 16 && returnSize != 8))
        return fail(line.projectFunction + " not found, or not a location to a 2D vector");
    const auto locationOf = [&](const std::array<double, 3>& place) { return hexOf({place[0], place[1], place[2]}, vectorSize == 24); };
    const auto read = [](std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); };
    // Each map id of the line in turn (maps sharing one picture): a place on the first that has it. An id the game
    // cannot take (no such name yet) is passed over; none taken is a failure.
    std::vector<std::size_t> left;
    for (std::size_t i = 0; i < places.size(); ++i)
        left.push_back(i);
    bool asked = false;
    for (std::size_t start = 0; start <= line.projectMap.size() && !left.empty();) {
        const std::size_t end = std::min(line.projectMap.find(',', start), line.projectMap.size());
        const std::string map = "name:" + line.projectMap.substr(start, end - start);
        start = end + 1;
        std::vector<std::vector<std::uint8_t>> blocks(left.size()); // not resized once filled: strings point into them
        std::string why;
        for (std::size_t i = 0; i < left.size() && why.empty(); ++i)
            why = calls::fillParams(ue, read, function, {locationOf(places[left[i]]), map}, blocks[i]);
        if (!why.empty()) {
            say(line.projectFunction + ": " + why);
            continue;
        }
        std::vector<void*> params;
        for (std::vector<std::uint8_t>& block : blocks)
            params.push_back(block.data());
        if (why = calls::callEach(object, function, params); !why.empty())
            return fail(line.projectFunction + ": " + why);
        asked = true;
        std::vector<std::size_t> still;
        for (std::size_t i = 0; i < left.size(); ++i) {
            double u = 0, v = 0;
            if (returnSize == 16) {
                std::memcpy(&u, blocks[i].data() + returnAt, 8);
                std::memcpy(&v, blocks[i].data() + returnAt + 8, 8);
            } else {
                float pair[2] = {};
                std::memcpy(pair, blocks[i].data() + returnAt, 8);
                u = pair[0], v = pair[1];
            }
            if (u != 0 || v != 0) // (0, 0): elsewhere than on that map
                points[left[i]] = mappage::Point{u * line.columns * line.tile, (1 - v) * line.rows * line.tile}; // the page's v goes up
            else
                still.push_back(left[i]);
        }
        left = std::move(still);
    }
    if (!asked && !left.empty())
        return fail(line.projectFunction + ": none of the map ids " + line.projectMap + " taken");
    return points;
}

// World places on the picture: by the game's projection (mapproject), else by the line's axes and scale.
std::vector<std::optional<mappage::Point>> mapPoints(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                                     const std::vector<std::array<double, 3>>& places)
{
    if (!line.projectClass.empty())
        return projected(ue, line, places);
    std::vector<std::optional<mappage::Point>> points;
    for (const std::array<double, 3>& place : places)
        points.push_back(pointOf(line, place));
    return points;
}

// A row's place: its field an FTransform (its translation after the rotation's quaternion) or an FVector, of floats
// (UE4) or doubles (UE5).
std::optional<std::array<double, 3>> placeIn(std::uintptr_t row, const xm::unreal::Field& field)
{
    struct Layout {
        std::int32_t size, translation;
        bool doubles;
    };
    constexpr Layout kLayouts[] = {{48, 16, false}, {96, 32, true}, {12, 0, false}, {24, 0, true}};
    for (const Layout& layout : kLayouts) {
        if (field.size != layout.size)
            continue;
        std::array<double, 3> place{};
        for (std::size_t i = 0; i < 3; ++i) {
            const std::uintptr_t at = row + field.offset + layout.translation + i * (layout.doubles ? 8 : 4);
            if (layout.doubles) {
                if (!g_host->read(at, &place[i], 8))
                    return std::nullopt;
            } else {
                float f = 0;
                if (!g_host->read(at, &f, 4))
                    return std::nullopt;
                place[i] = f;
            }
        }
        return place;
    }
    return std::nullopt;
}

// A DataTable row's text field (an FText, or a structure holding a localization key) in the game's language: a function
// for the table's rows, none when the field is no text. The holder's thread.
std::optional<std::function<std::string(std::uintptr_t row)>> rowTexts(const xm::unreal::Reader& ue, std::uintptr_t rowStruct,
                                                                         const std::string& name)
{
    const auto field = objects::fieldOf(ue, rowStruct, name);
    const auto keyParts = field && field->type == "StructProperty" ? calls::keyedTextParts(ue, field->structure) : std::nullopt;
    if (!field || (field->type != "TextProperty" && !keyParts))
        return std::nullopt;
    return [&ue, offset = field->offset, keyParts](std::uintptr_t row) {
        const std::uintptr_t at = row + static_cast<std::uintptr_t>(offset);
        return keyParts ? objects::keyedTextOf(ue, *g_host, at, keyParts->first, keyParts->second) : objects::textOf(ue, *g_host, at);
    };
}

// Whether a row's name is `wanted`: an FName ignores case, and the engine spells it as it first met it.
bool sameName(const std::string& name, const std::string& wanted)
{
    return _stricmp(name.c_str(), wanted.c_str()) == 0;
}

// The layer's name as the game gives it (maplabel), once. The holder's thread.
void readName(const xm::unreal::Reader& ue, Layer& layer)
{
    layer.nameRead = true;
    const xm::ManifestWorldMap& line = layer.line;
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, line.labelTable, false);
    const auto texts = table ? rowTexts(ue, objects::rowStructOf(ue, *g_host, table), line.labelField) : std::nullopt;
    std::string name;
    for (const objects::TableRow& row : texts ? objects::tableRows(ue, *g_host, table) : std::vector<objects::TableRow>{})
        if (sameName(row.name, line.labelRow))
            name = (*texts)(row.row);
    if (name.empty())
        g_host->log(g_host, std::format("map: no {} text in row {} of {}", line.labelField, line.labelRow, line.labelTable).c_str());
    const std::lock_guard lock(g_lock);
    layer.name = std::move(name);
}

// The holder's thread, once the world is in: the mapplace rows of the mapplaces table, with their place. Said once
// in the log when the table or its field cannot be read.
void readPlaces(const xm::unreal::Reader& ue, Layer& layer)
{
    layer.placesRead = true;
    const xm::ManifestWorldMap& line = layer.line;
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, line.placesTable, false);
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    const auto field = rowStruct ? objects::fieldOf(ue, rowStruct, line.placesField) : std::nullopt;
    // Only a place's structures: another of the same size (an FRotator, an FText) would give places anywhere.
    const std::string kind = field && field->type == "StructProperty" && field->structure ? ue.nameOf(field->structure) : "";
    if (kind != "Transform" && kind != "Vector") {
        g_host->log(g_host, ("map: no Transform or Vector field " + line.placesField + " in the rows of " + line.placesTable).c_str());
        return;
    }
    // The rows' own names (mapplaces' third word).
    const auto nameOf = line.placesNames.empty() ? std::nullopt : rowTexts(ue, rowStruct, line.placesNames);
    if (!line.placesNames.empty() && !nameOf)
        g_host->log(g_host, ("map: " + line.placesNames + " is no text field of the rows of " + line.placesTable).c_str());
    const bool named = nameOf.has_value();
    // The rows shown and their world places, then all placed at once (the game's projection: a pass per map id).
    const std::vector<objects::TableRow> tableRows = objects::tableRows(ue, *g_host, table);
    std::vector<const objects::TableRow*> kept;
    std::vector<const std::pair<std::string, std::string>*> lines; // each kept row's mapplace line, or none
    std::vector<std::array<double, 3>> spots;
    for (const objects::TableRow& row : tableRows) {
        auto shown = std::ranges::find_if(line.places, [&](const auto& place) { return sameName(row.name, place.first); });
        if (shown == line.places.end()) // "mapplace * <label>": every row not named, under that label
            shown = std::ranges::find(line.places, std::string("*"), &std::pair<std::string, std::string>::first);
        if (shown == line.places.end() && !named)
            continue;
        if (const auto place = placeIn(row.row, *field)) {
            kept.push_back(&row);
            lines.push_back(shown != line.places.end() ? &*shown : nullptr);
            spots.push_back(*place);
        }
    }
    g_projectionFailed = false;
    const std::vector<std::optional<mappage::Point>> points = mapPoints(ue, line, spots);
    if (g_projectionFailed) { // the game's map not up yet (said in the log): read again next second
        layer.placesRead = false;
        return;
    }
    std::vector<mappage::Place> places;
    std::vector<std::string> rows;
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (!points[i])
            continue;
        std::string label = lines[i] ? lines[i]->second : (*nameOf)(kept[i]->row); // a mapplace line's label first
        places.push_back({*points[i], spots[i][0], spots[i][1], spots[i][2], true, label.empty() ? kept[i]->name : std::move(label)});
        rows.push_back(kept[i]->name);
    }
    g_host->log(g_host, std::format("map: {} places from {} mapplace lines", places.size(), line.places.size()).c_str());
    const std::lock_guard lock(g_lock);
    layer.places = std::move(places);
    layer.placeRows = std::move(rows);
}

// Calls `name` on `object` with calls::fillParams' words; the object it returns, 1 when it returns none, 0 on failure
// or a null object returned (said in `why`). The holder's thread.
std::uintptr_t callOn(const xm::unreal::Reader& ue, std::uintptr_t object, const char* name, const std::vector<std::string>& args,
                      std::string& why)
{
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0;
    if (!function) {
        why = std::format("{} not found", name);
        return 0;
    }
    const auto read = [](std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); };
    std::vector<std::uint8_t> params;
    why = calls::fillParams(ue, read, function, args, params);
    if (why.empty())
        why = calls::call(object, function, params.data());
    if (!why.empty()) {
        why = std::format("{}: {}", name, why);
        return 0;
    }
    for (const xm::unreal::Field& f : ue.fields(function))
        if (f.flags & xm::unreal::kReturnParm && f.size == 8) {
            std::uintptr_t returned = 0;
            std::memcpy(&returned, params.data() + f.offset, 8);
            if (!returned)
                why = std::format("{} returned none", name);
            return returned;
        }
    return 1;
}

// The game's own travel to a place's row (maptravel), as its map's buttons do it: an actor of the travel class spawned,
// its string field set to the row's name before it begins; the actor loads the place's levels, then moves the character
// there. "" once spawned, or why not. The holder's thread.
std::string travel(const xm::unreal::Reader& ue, std::uintptr_t pawn, const xm::ManifestWorldMap& line, const std::string& row)
{
    const std::uintptr_t actorClass = line.travelClass.starts_with('/') ? objects::loadAsset(ue, *g_host, line.travelClass, true)
                                                                        : ue.findClass(line.travelClass);
    const std::uintptr_t statics = objects::defaultOf(ue, *g_host, ue.findClass("GameplayStatics"));
    const std::uintptr_t system = objects::defaultOf(ue, *g_host, ue.findClass("KismetSystemLibrary"));
    if (!actorClass || !statics || !system)
        return actorClass ? "no GameplayStatics or KismetSystemLibrary" : "no class " + line.travelClass;
    // An identity transform as the spawn's parameter takes it: rotation (0, 0, 0, 1), translation, scale (1, 1, 1),
    // each four floats (Unreal 4) or doubles (Unreal 5).
    std::int32_t size = 0;
    for (const xm::unreal::Field& f : ue.fields(calls::findFunction(ue, ue.classOf(statics), "BeginDeferredActorSpawnFromClass")))
        if (f.name == "SpawnTransform")
            size = f.size;
    if (size != 48 && size != 96)
        return std::format("a spawn transform of {} bytes", size);
    const std::string transform = hexOf({0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 0}, size == 96);
    std::string why;
    constexpr const char* kClassDefault = "0"; // the collision handling the game's own map buttons give (its class's)
    const std::uintptr_t actor = callOn(ue, statics, "BeginDeferredActorSpawnFromClass",
                                        {std::format("{:X}", pawn), std::format("{:X}", actorClass), transform, kClassDefault}, why);
    if (!actor)
        return why;
    if (!callOn(ue, system, "SetStringPropertyByName", {std::format("{:X}", actor), "name:" + line.travelField, "text:" + row}, why) ||
        !callOn(ue, statics, "FinishSpawningActor", {std::format("{:X}", actor), transform}, why)) {
        std::string ignored;
        callOn(ue, actor, "K2_DestroyActor", {}, ignored); // not left half made
        return why;
    }
    return {};
}

// The character's movement component (ACharacter::CharacterMovement); 0 for a pawn without one.
std::uintptr_t movementOf(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const std::uintptr_t at = objects::fieldAddress(ue, *g_host, pawn, "CharacterMovement");
    std::uintptr_t movement = 0;
    if (at)
        g_host->read(at, &movement, sizeof movement);
    return movement;
}

// The character moved there with no gravity until the ground has had time to stream in, then walking again (on the
// holder's thread, kGroundWait later). A direct move as positions::goTo makes it.
bool moveHeld(const xm::unreal::Reader& ue, std::uintptr_t pawn, const std::array<double, 3>& at, std::string& why)
{
    const std::uintptr_t movement = movementOf(ue, pawn);
    std::string ignored;
    const bool held = movement && callOn(ue, movement, "SetMovementMode", {kMoveNone, "0"}, ignored);
    const bool gone = positions::goTo(ue, pawn, at, why);
    if (held && !gone)
        callOn(ue, movement, "SetMovementMode", {kMoveWalking, "0"}, ignored); // not moved: walking at once
    else if (held) {
        g_lastHeld = movement;
        std::thread([hold = ++g_holds, movement, index = objects::indexOf(*g_host, movement)] {
            std::this_thread::sleep_for(kGroundWait);
            // The component held, not the pawn then possessed (a mount left meanwhile would stay held for good).
            g_holder->run([hold, movement, index](const xm::unreal::Reader& ue, std::uintptr_t) {
                std::string ignored;
                if (hold != g_holds && g_lastHeld == movement) // a later teleport holds it now: its own wait lets it land
                    return;
                if (objects::alive(ue, *g_host, movement, index))
                    callOn(ue, movement, "SetMovementMode", {kMoveWalking, "0"}, ignored);
            });
        }).detach();
    }
    return gone;
}

// A place clicked twice: the game's own travel there (maptravel), else the character moved there at once, on the
// holder's thread.
void go(std::size_t index, const mappage::Place& place)
{
    const Layer& layer = g_layers[index];
    std::string row;
    {
        const std::lock_guard lock(g_lock);
        for (std::size_t i = 0; i < layer.places.size() && i < layer.placeRows.size(); ++i)
            if (layer.places[i].x == place.x && layer.places[i].y == place.y && layer.places[i].z == place.z)
                row = layer.placeRows[i];
    }
    // The game's travel loads the place's levels, the game held meanwhile (seen up to 50 s for a far place): the menu,
    // open over it, would show a game seemingly frozen. Closed, as the game's own map closes.
    const bool travelling = !layer.line.travelClass.empty() && !row.empty();
    if (travelling)
        g_host->play("x");
    g_holder->run([at = std::array{place.x, place.y, place.z}, name = place.name, row, travelling, line = &layer.line](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        std::string why;
        bool gone = false;
        if (travelling) {
            why = positions::leaving(ue, pawn, at, [&] { return travel(ue, pawn, *line, row); });
            gone = why.empty();
        } else {
            gone = moveHeld(ue, pawn, at, why);
        }
        if (!gone)
            g_host->log(g_host, ("map: teleport to " + name + ": " + why).c_str());
        mappage::sayGone(name, gone);
    });
}

// ---- The page's source: the render thread's.

void* tile(std::size_t layer, std::size_t, std::uint32_t x, std::uint32_t y, bool& pending)
{
    const xm::ManifestWorldMap& line = g_layers[layer].line;
    if (x >= static_cast<std::uint32_t>(line.columns) || y >= static_cast<std::uint32_t>(line.rows))
        return nullptr;
    const std::size_t index = (line.rows - 1 - y) * line.columns + x; // the page's rows go up, the textures' down
    const std::lock_guard lock(g_lock);
    Tile& asked = g_layers[layer].tiles[index];
    if (asked.state == Tile::State::Shown)
        return reinterpret_cast<void*>(asked.native);
    if (asked.state == Tile::State::None)
        return nullptr;
    pending = true;
    if (asked.state == Tile::State::Unasked) {
        asked.state = Tile::State::Asked;
        g_waiting.emplace_back(layer, index);
        askPass();
    }
    return nullptr;
}

// ---- The things of the overlay's +map lines met around the character, remembered by layer and kept in the player's
// store: the map shows them, used up or not (their kind's progress), as the character goes.

// The things saved; read once at start. Their layer and line by label: another manifest's leave the unknown out.
void loadThings()
{
    const std::size_t size = g_host->fileRead(kThingsFile, nullptr, 0);
    if (size == static_cast<std::size_t>(-1))
        return;
    std::string text(size, '\0');
    g_host->fileRead(kThingsFile, text.data(), text.size());
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::vector<std::string> fields;
        for (std::size_t at = start; at <= end;) {
            const std::size_t tab = std::min(text.find('\t', at), end);
            fields.push_back(text.substr(at, tab - at));
            at = tab + 1;
        }
        start = end + 1;
        if (fields.size() != kThingFields)
            continue;
        const auto layer = std::ranges::find_if(g_layers, [&](const Layer& each) { return each.line.label == fields[0]; });
        const auto mark = std::ranges::find(g_marks, fields[2], &xm::ManifestDetect::label);
        if (layer == g_layers.end() || mark == g_marks.end())
            continue;
        Layer::Thing thing;
        thing.line = static_cast<std::size_t>(mark - g_marks.begin());
        double numbers[5] = {};
        bool read = true;
        for (std::size_t i = 0; i < 5; ++i)
            read = read && std::from_chars(fields[3 + i].data(), fields[3 + i].data() + fields[3 + i].size(), numbers[i]).ec == std::errc{};
        if (!read || !g_thingKinds[thing.line])
            continue;
        thing.at = {numbers[0], numbers[1], numbers[2]};
        thing.point = {numbers[3], numbers[4]};
        thing.usedUp = fields[8] == "1";
        thing.title = fields[9];
        layer->things[fields[1]] = std::move(thing);
    }
}

// The things written back, when they changed. Under g_lock.
void saveThings()
{
    if (!g_thingsChanged)
        return;
    g_thingsChanged = false;
    std::string text;
    for (const Layer& layer : g_layers)
        for (const auto& [id, thing] : layer.things)
            text += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", layer.line.label, id, g_marks[thing.line].label, thing.at[0], thing.at[1],
                                thing.at[2], thing.point.u, thing.point.v, thing.usedUp ? 1 : 0, thing.title);
    g_host->fileWrite(kThingsFile, text.data(), text.size());
}

// A game's title on one line: some break theirs ("Bracelet\nd'ambre"), which the file's lines and tabs cannot hold.
std::string oneLine(std::string title)
{
    std::ranges::replace_if(title, [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
    return title;
}

// The overlay's last pass on the layer the character is on: each thing remembered (its place on the picture), used up
// as the game says; one seen this session, near the character and gone from the game while the overlay walked the whole
// object table again, picked up (an item the game destroys). The holder's thread.
void rememberThings(const xm::unreal::Reader& ue, std::size_t index, const std::array<double, 3>& here)
{
    constexpr double kGoneCm = 2000;   // nearer than this, a thing gone is not one only left behind
    // Walks begun after the first miss: one whole walk since weighed every live object again (a load or a save reloaded
    // makes new objects, met only as the walk reaches them).
    constexpr unsigned kGoneWalks = 2;
    static unsigned long long used = 0; // the pass taken last
    unsigned long long when = 0;
    unsigned walks = 0;
    const std::vector<overlay::Thing> seen = overlay::things(when, walks);
    if (when == 0 || when == used)
        return;
    used = when;
    Layer& layer = g_layers[index];
    std::vector<std::array<double, 3>> spots;
    for (const overlay::Thing& thing : seen)
        spots.push_back(thing.at);
    const std::vector<std::optional<mappage::Point>> points = spots.empty() ? std::vector<std::optional<mappage::Point>>{} : mapPoints(ue, layer.line, spots);
    const std::lock_guard lock(g_lock);
    std::set<std::string> now;
    for (std::size_t i = 0; i < seen.size() && i < points.size(); ++i) {
        const overlay::Thing& thing = seen[i];
        if (!points[i] || thing.line >= g_thingKinds.size() || !g_thingKinds[thing.line])
            continue; // not on this layer's picture
        now.insert(thing.id);
        auto [kept, made] = layer.things.try_emplace(thing.id);
        Layer::Thing& known = kept->second;
        g_thingsChanged = g_thingsChanged || made || known.usedUp != thing.usedUp || known.title != oneLine(thing.title);
        known = {thing.line, thing.at, *points[i], oneLine(thing.title), thing.usedUp, true, thing.definition, std::nullopt};
    }
    // The projection failing (a load under way) places none: nothing says a thing is gone then.
    const bool unplaced = !points.empty() && std::ranges::none_of(points, [](const auto& point) { return point.has_value(); });
    for (auto& [id, known] : layer.things) {
        const bool near = std::hypot(known.at[0] - here[0], known.at[1] - here[1], known.at[2] - here[2]) < kGoneCm;
        if (now.contains(id) || !known.seenNow || known.usedUp || !near) {
            known.missedSince.reset();
            continue;
        }
        if (unplaced)
            continue;
        if (!known.missedSince) {
            known.missedSince = walks;
        } else if (walks - *known.missedSince >= kGoneWalks) {
            known.usedUp = true;
            g_thingsChanged = true;
        }
    }
    static unsigned long long savedAt = 0;
    constexpr unsigned long long kSaveEveryMs = 10000;
    if (when - savedAt >= kSaveEveryMs) {
        savedAt = when;
        saveThings();
    }
}

mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    mappage::Snapshot now;
    for (std::size_t i = 0; i < g_layers.size(); ++i) {
        const Layer& layer = g_layers[i];
        now.player.push_back(layer.player);
        if (layer.player && !now.playerLayer) {
            now.playerLayer = i; // the first layer it is on (projected layers: only the map it is on)
            now.playerDirect = true; // no dungeon frames
        }
        now.places.push_back(layer.places);
        for (const auto& [id, thing] : layer.things) {
            mappage::Place place{thing.point, thing.at[0], thing.at[1], thing.at[2], true,
                                 thing.title.empty() ? g_marks[thing.line].label : thing.title, *g_thingKinds[thing.line]};
            place.taken = thing.usedUp;
            if (thing.definition)
                place.picture = std::format("{:x}", thing.definition);
            now.places.back().push_back(std::move(place));
        }
        now.layerNames.push_back(layer.name);
        // Each map is a region of its own: its places said to lie there (their card, the region's progress).
        const std::string region = layer.name.empty() ? std::string(xm::tr(layer.line.label.c_str())) : layer.name;
        for (mappage::Place& place : now.places.back()) {
            place.name = xm::tr(place.name.c_str()); // the language chosen now: the player may change it
            place.region = region;
        }
    }
    return now;
}

} // namespace

void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const std::vector<xm::ManifestWorldMap>& lines,
           const std::vector<xm::ManifestDetect>& marks, std::function<void*(std::uintptr_t definition)> picture)
{
    if (lines.empty())
        return;
    g_host = host;
    g_holder = &holder;
    g_marks = marks;
    g_picture = std::move(picture);
    for (const xm::ManifestWorldMap& line : lines)
        g_layers.push_back({line, std::vector<Tile>(static_cast<std::size_t>(line.columns) * line.rows)});
    // A kind per +map line, after the travel points: its label, its icon, the overlay's colour for it.
    std::vector<mappage::Kind> kinds = {{"Travel points", 0xFF7FD8F0, true, "pin"}};
    g_thingKinds.assign(marks.size(), std::nullopt);
    for (std::size_t l = 0; l < marks.size(); ++l)
        if (marks[l].onMap) {
            g_thingKinds[l] = kinds.size();
            kinds.push_back({marks[l].label, screen::lineColor(l), false, marks[l].icon, "", true});
        }
    loadThings();
    objects::everySecond(holder, [](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        const auto place = objects::placeOf(ue, *g_host, pawn);
        const bool set = place && ((*place)[0] != 0 || (*place)[1] != 0 || (*place)[2] != 0); // all 0: the character not placed yet
        for (Layer& layer : g_layers) {
            if (!layer.placesRead && !layer.line.placesTable.empty() && calls::worldSettled(ue))
                readPlaces(ue, layer);
            if (!layer.nameRead && !layer.line.labelTable.empty() && calls::worldSettled(ue))
                readName(ue, layer);
            const auto point = set ? mapPoints(ue, layer.line, {*place}).front() : std::nullopt;
            const std::lock_guard lock(g_lock);
            layer.player = point;
        }
        if (set)
            for (std::size_t i = 0; i < g_layers.size(); ++i)
                if (g_layers[i].player) { // the first layer the character is on (snapshot's)
                    rememberThings(ue, i, *place);
                    break;
                }
    });
    mappage::Source source;
    for (const xm::ManifestWorldMap& line : lines)
        source.layers.push_back({line.label, {{1, 0, 0}}, line.tile, line.tile});
    source.tile = tile;
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t layer) {
        const xm::ManifestWorldMap& line = g_layers[layer].line;
        return mappage::Point{line.columns * line.tile / 2.0, line.rows * line.tile / 2.0};
    };
    source.snapshot = snapshot;
    source.go = go;
    // The route's guidance: a place of the layer the character is on, in the overlay's metres (the world's own frame).
    source.guide = [](std::size_t index, const mappage::Place& place) -> std::optional<std::array<double, 3>> {
        constexpr double kCmPerMetre = 100;
        const std::lock_guard lock(g_lock);
        const auto here = std::ranges::find_if(g_layers, [](const Layer& layer) { return layer.player.has_value(); });
        if (here == g_layers.end() || static_cast<std::size_t>(here - g_layers.begin()) != index)
            return std::nullopt; // another map than the character's
        return std::array{place.x / kCmPerMetre, place.y / kCmPerMetre, place.z / kCmPerMetre};
    };
    source.kinds = std::move(kinds); // the travel points, then the things met
    if (g_picture)
        source.picture = [](const std::string& key) -> void* {
            std::uintptr_t definition = 0;
            std::from_chars(key.data(), key.data() + key.size(), definition, 16);
            return definition ? g_picture(definition) : nullptr;
        };
    mappage::add(host, root, lines.size() == 1 ? lines.front().label : "Map", std::move(source)); // several: the tab is the map
}

} // namespace worldmap
