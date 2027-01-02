// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Map tab of an Unreal game, a layer per worldmap line: each tile a texture loaded through the engine (objects::loadAsset, as the artwork
// line's; one already loaded comes back at once), kept from garbage collection, followed down to its Direct3D texture
// and handed to the menu; the character's place read once a second. With map places, the places of a DataTable's rows,
// read once the world is in, gone to by the game's own travel (map travel: an actor spawned with the row's name) or by
// K2_SetActorLocation (positions::goTo). The page is modules/common/map_page's.

#include "world_map.hpp"

#include "enemies.hpp"
#include "held_reader.hpp"
#include "map_files.hpp"

#include "objects.hpp"
#include "overlay.hpp"
#include "positions.hpp"
#include "core/bytes.hpp"
#include "core/i18n.hpp"
#include "core/read_number.hpp"
#include "unreal/manifest.hpp"
#include "unreal/calls.hpp"
#include "unreal/inventory.hpp"
#include "unreal/outline.hpp"
#include "unreal/holder.hpp"
#include "../common/clock.hpp"
#include "../common/executable_path.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"
#include "../common/module.hpp"
#include "../common/overlay_screen.hpp"
#include "../common/stored.hpp"
#include "../common/title_state.hpp"

#include <pausewand.h>

#define WIN32_LEAN_AND_MEAN
#include <d3d11.h>
#include <d3d12.h>
#undef near // windef.h's, a word the code uses
#undef far

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <cstring>
#include <filesystem>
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

// How long a loaded texture may take to get its Direct3D texture: a time, not a count of passes, the game making it at its
// own pace (a slow one in the background, or streaming a world). Given up after it: the tile stays grey for the session.
constexpr auto kRenderPatience = std::chrono::seconds(60);
// The most one pass adds to that wait: the passes stop during a load or a pause, when no tile is looked at.
constexpr auto kLongestPass = std::chrono::seconds(1);
constexpr std::size_t kLoadsAtOnce = 64; // tiles the engine loads together
// The passes a tile's load has to come (20 s, one every 50 ms), and those between two asks. Counted in passes, not by the
// clock: each waits for the game, held up to a minute by a travel.
constexpr int kLooks = 400, kAskEvery = 200;
constexpr double kPartWidth = 2048; // a building's or a town's picture as first shown, in screen pixels: about the page's height

using xm::modules::g_host;
xm::unreal::Holder* g_holder = nullptr;

// A tile: asked, then loaded (its texture), then shown (its Direct3D texture); or none (no such texture).
struct Tile {
    enum class State { Unasked, Asked, Shown, None } state = State::Unasked;
    std::uintptr_t texture = 0, native = 0;
    std::uint64_t width = 0;       // the shown Direct3D texture's: a wider one comes with more detail
    bool kept = false;             // the menu draws its own copy of it (D3D12): shown still once the game frees it
    std::int32_t objectIndex = -1; // the texture's in the object table: another made at its address is not it
    std::chrono::steady_clock::duration waited{}; // for its Direct3D texture, over the passes (kRenderPatience)
    std::vector<std::uint8_t> soft;                // its soft reference, made once
    int looks = 0;                                 // passes its texture was looked for in, its load asked of the engine
};

// A layer: a worldmap line and what is read of it.
struct Layer {
    xm::ManifestWorldMap line;
    std::vector<Tile> tiles;                 // by floor, then row from the top, then column (under g_lock)
    std::size_t floor = 0;                   // the one shown: the character's, the last seen when they are away (g_lock)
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
        int region = -1;               // its region's number (mapregions), -1 not asked yet; not kept
    };
    std::map<std::string, Thing> things;
    std::vector<int> placeRegions;        // by place: its region's number, -1 not asked yet (g_lock)
    std::vector<std::string> regionNames; // by region's number: its name in the game's language (g_lock)
    bool regionsRead = false;             // the names read (the holder's thread only)
    std::vector<xm::unreal::Outline> outlines; // where the regions are, when actors outline them (the holder's thread only)
    std::vector<bool> regionVisited;      // by region's number: the player went there (mapregions visited=; g_lock)
    // The game's own pins (mappins): read once, their state asked again every few seconds (g_lock).
    struct Pin {
        mappage::Point point;
        std::array<double, 3> at{};
        std::size_t kind = 0; // on the page
        int state = -1;       // the game's, -1 none (not made yet)
        int region = -1;      // its region's number, -1 not asked yet
        std::string row, name; // a database's: its row's name, its own in the game's language ("": its kind's label)
    };
    std::vector<Pin> pins;
    bool pinsRead = false; // the holder's thread only
    std::filesystem::path saveRead; // the save its states come from, and when it was written (the holder's thread only)
    std::filesystem::file_time_type saveWritten{};
    std::size_t statesTurn = 0; // a database's: the pin whose state was asked last (the holder's thread only)
    int namePasses = 0, placesPasses = 0, pinsPasses = 0; // comesLater's, of their tables (the holder's thread only)
    bool pinsNamed = true; // a database's: false until the game gave their names (the holder's thread only)
    // askPinStates' (the holder's thread only): when it last asked, and the game's pins' places by id, kept while the
    // game's object holding them lives (another one, after a load, may give an id to another pin).
    std::chrono::steady_clock::time_point pinsAskedAt{};
    std::uintptr_t pinsSystem = 0;
    std::map<std::uint64_t, std::array<double, 3>> pinPlaces;
};

std::mutex g_lock;                                           // guards the layers' tiles, points, places, and the queue
std::vector<Layer> g_layers;                                 // sized once at start
std::vector<std::pair<std::size_t, std::size_t>> g_waiting;  // tiles asked (layer, index), not shown yet
std::uintptr_t g_followedPawn = 0;   // the character at the last pass, followed by the minimap (followCharacter); under g_lock
std::int32_t g_followedIndex = -1;   // and its place in the object table
std::string g_world;                 // the name of the level shown at the last pass; under g_lock

std::vector<xm::ManifestDetect> g_marks;            // the overlay's mark lines (start's)
std::function<void*(std::uintptr_t)> g_picture;     // start's: an item definition's icon
std::vector<std::optional<std::size_t>> g_thingKinds; // by mark line: its kind on the page (+map lines)
std::vector<std::optional<maptiles::Loader>> g_files; // by layer: the loader of the tiles read from the game's files
std::vector<std::size_t> g_pinKindsFrom;              // by layer: its first mappin line's kind on the page
bool g_thingsChanged = false;                         // under g_lock: not saved yet
const char* const kThingsFile = "map-things.txt";     // a thing a line: layer, actor, mark line, x y z, u v, used up, title
constexpr std::size_t kThingFields = 10;

// A tile's texture path, by its place in Layer::tiles: {x} its column, {y} its row from the top, {floor} its floor.
std::string pathOf(const xm::ManifestWorldMap& line, std::size_t tile)
{
    const std::size_t columns = static_cast<std::size_t>(line.columns), picture = columns * static_cast<std::size_t>(line.rows);
    std::string path = line.path;
    for (const auto& [field, value] : {std::pair{std::string("{x}"), std::to_string(tile % columns)},
                                       std::pair{std::string("{y}"), std::to_string(tile % picture / columns)},
                                       std::pair{std::string(xm::ManifestWorldMap::kFloor), std::format("{:02}", tile / picture + 1)}})
        for (std::size_t at = path.find(field); at != std::string::npos; at = path.find(field, at))
            path.replace(at, field.size(), value);
    return path;
}

// Whether `native` looks like a Direct3D object: its first word, a vtable, inside a Direct3D module. The pointer read
// down from a texture is the game's memory: before the engine makes the texture, or after it frees it, it may be
// anything (a game crashed on one, 2026-12-14), and no COM call is made on it then.
bool direct3DObject(std::uintptr_t native)
{
    std::uintptr_t vtable = 0;
    HMODULE module = nullptr;
    if (!native || !g_host->read(native, &vtable, sizeof vtable) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(vtable), &module))
        return false;
    const std::wstring name = xm::modules::modulePath(module).filename().wstring();
    return name.size() >= 4 && (_wcsnicmp(name.data(), L"d3d11", 5) == 0 || _wcsnicmp(name.data(), L"d3d12", 5) == 0);
}

// The width of a Direct3D object, and whether it is a D3D12 resource; false if it is no texture or the call faults
// (an object freed meanwhile). No C++ object here: the structured exception handler needs none to unwind.
bool queryWidth(IUnknown* unknown, std::uint64_t* width, bool* d3d12)
{
    __try {
        ID3D12Resource* resource = nullptr;
        if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D12Resource), reinterpret_cast<void**>(&resource)))) {
            *width = resource->GetDesc().Width;
            *d3d12 = true;
            resource->Release();
            return true;
        }
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)))) {
            D3D11_TEXTURE2D_DESC desc;
            texture->GetDesc(&desc);
            *width = desc.Width;
            *d3d12 = false;
            texture->Release();
            return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// A game's Direct3D texture's width, and whether it is a D3D12 one (the menu copies those); none when it is neither.
std::optional<std::pair<std::uint64_t, bool>> widthOf(std::uintptr_t native)
{
    std::uint64_t width = 0;
    bool d3d12 = false;
    if (!direct3DObject(native) || !queryWidth(reinterpret_cast<IUnknown*>(native), &width, &d3d12))
        return std::nullopt;
    return std::pair{width, d3d12};
}

// The engine streams a texture's detail: a tile's Direct3D texture is made again, first with its coarse mips only (a
// blurred tile), then whole; about every minute while the menu shows it (its drawing is not seen as a use). Seen in a
// game, 2026-12-14. So the tile shows the most detailed one seen: in D3D12 the menu's copy of it outlives the game's
// texture; in D3D11 the menu draws the game's own, followed as it changes. False: nothing to show.
// shortcut: the menu keeps its copy by the game texture's address, made once (a copy made again while the engine
// updates a texture crashed the GPU, 2026-12-15): a texture the engine makes at a freed one's address, the same tile's
// more detailed one or another tile's, keeps the first copy; if a tile is ever seen blurred or wrong for good, key the
// copies by something else than the address in the host.
bool takeNative(Tile& tile, std::uintptr_t native)
{
    if (!native)
        return tile.kept && tile.native; // the game's is being made again: the copy stays
    if (native == tile.native)
        return true;
    const auto measured = widthOf(native);
    if (!measured) // not a texture (yet): the one shown stays, else nothing
        return tile.kept && tile.native;
    const auto [width, copied] = *measured;
    if (copied && tile.kept && tile.native && width <= tile.width)
        return true; // no more detail than the copy shown
    g_host->keep(reinterpret_cast<void*>(native));
    tile.native = native, tile.width = width, tile.kept = copied;
    return true;
}

// The textures of the waiting tiles (`waiting`, the newest last), all asked of the engine together, then taken as they
// come: a whole map is some 200 tiles, too many to wait for one after the other. False: none may be asked yet.
bool loadTiles(const xm::unreal::Reader& ue, const std::vector<std::pair<std::size_t, std::size_t>>& waiting)
{
    if (!calls::worldSettled(ue)) {
        static bool said = false;
        if (!std::exchange(said, true))
            xm::modules::say("map: tiles wait for the world to settle");
        return false;
    }
    std::vector<std::pair<std::size_t, std::size_t>> loading; // without their texture, the newest first
    std::vector<Tile> tiles;
    {
        const std::lock_guard lock(g_lock);
        for (auto it = waiting.rbegin(); it != waiting.rend() && loading.size() < kLoadsAtOnce; ++it)
            if (const Tile& tile = g_layers[it->first].tiles[it->second]; !tile.texture)
                loading.push_back(*it), tiles.push_back(tile);
    }
    if (loading.empty())
        return true;
    std::vector<std::string> paths; // of those without their soft reference yet
    for (std::size_t i = 0; i < loading.size(); ++i)
        if (tiles[i].soft.empty())
            paths.push_back(pathOf(g_layers[loading[i].first].line, loading[i].second));
    auto references = objects::softReferences(ue, *g_host, paths, false);
    for (std::size_t i = 0, next = 0; i < loading.size() && !references.empty(); ++i)
        if (tiles[i].soft.empty())
            tiles[i].soft = std::move(references[next++]), tiles[i].looks = 0; // its load asked at once
    std::vector<const void*> softs;
    std::vector<std::size_t> of; // each one's tile
    for (std::size_t i = 0; i < tiles.size(); ++i)
        if (!tiles[i].soft.empty())
            softs.push_back(tiles[i].soft.data()), of.push_back(i);
    const std::vector<std::uintptr_t> found = objects::loadedSoft(ue, *g_host, softs);
    std::vector<std::uintptr_t> loaded(tiles.size(), 0);
    for (std::size_t n = 0; n < of.size(); ++n)
        loaded[of[n]] = found[n];
    std::vector<const void*> asked;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        Tile& tile = tiles[i];
        if (loaded[i]) {
            calls::keep(ue, loaded[i]);
            tile.texture = loaded[i];
            tile.objectIndex = objects::indexOf(*g_host, loaded[i]);
            tile.looks = 0;
        } else if (tile.looks >= kLooks) { // no such texture, or no soft reference made of its path
            const auto& [layer, index] = loading[i];
            xm::modules::say("map: cannot load " + pathOf(g_layers[layer].line, index));
            tile.state = tile.kept && tile.native ? Tile::State::Shown : Tile::State::None; // its copy outlives it
        } else if (tile.looks++ % kAskEvery == 0 && !tile.soft.empty()) { // again: one the game freed before it was taken here
            asked.push_back(tile.soft.data());
        }
    }
    objects::askSoft(ue, *g_host, asked);
    const std::lock_guard lock(g_lock);
    for (std::size_t i = 0; i < loading.size(); ++i) {
        if (tiles[i].state != Tile::State::Asked)
            std::erase(g_waiting, loading[i]);
        g_layers[loading[i].first].tiles[loading[i].second] = std::move(tiles[i]);
    }
    return true;
}

// The tiles' thread: the waiting tiles loaded and followed down to Direct3D; asked again while some wait.
void tilesPass(const xm::unreal::Reader& ue)
{
    std::vector<std::pair<std::size_t, std::size_t>> waiting;
    {
        const std::lock_guard lock(g_lock);
        waiting = g_waiting;
    }
    static std::chrono::steady_clock::time_point lastPass{}, since{};
    static std::size_t shownSince = 0;
    const auto now = std::chrono::steady_clock::now();
    const auto sinceLast = std::min<std::chrono::steady_clock::duration>(now - std::exchange(lastPass, now), kLongestPass);
    if (!shownSince)
        since = now;
    for (const auto& [layer, index] : waiting) {
        const std::lock_guard lock(g_lock);
        Tile& tile = g_layers[layer].tiles[index];
        if (tile.texture && !objects::alive(ue, *g_host, tile.texture, tile.objectIndex))
            tile.texture = 0, tile.looks = 0; // freed while it was waited for: loaded again
    }
    if (!loadTiles(ue, waiting))
        return;
    for (const auto& item : waiting) {
        const auto [layer, index] = item;
        const xm::ManifestWorldMap& line = g_layers[layer].line;
        Tile tile;
        {
            const std::lock_guard lock(g_lock);
            tile = g_layers[layer].tiles[index];
        }
        if (!tile.texture)
            continue; // on its way, or given up
        const bool shown = takeNative(tile, objects::nativeOf(*g_host, tile.texture, line.offsets));
        tile.waited += sinceLast; // not from zero at a reload: a texture freed each time is given up too
        const bool done = shown || tile.waited > kRenderPatience;
        if (!tile.native && done)
            xm::modules::say("map: no Direct3D texture under " + pathOf(line, index) + " (the worldmap line's offsets?)");
        tile.state = shown ? Tile::State::Shown : done ? Tile::State::None : Tile::State::Asked;
        shownSince += shown;
        const std::lock_guard lock(g_lock);
        g_layers[layer].tiles[index] = tile;
        if (done)
            std::erase(g_waiting, item);
    }
    const std::lock_guard lock(g_lock);
    if (g_waiting.empty() && shownSince > 1)
        xm::modules::say(std::format("map: {} tiles shown in {} ms", shownSince,
                                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count()));
    if (g_waiting.empty())
        shownSince = 0;
}

// While the page shows tiles (one asked within this long), the shown ones are followed every few seconds: their
// texture's detail streamed (takeNative), the texture itself freed and loaded again.
std::atomic<long long> g_tilesShownAt{0}; // when the page last asked a tile (nowMs)
constexpr long long kPageShownMs = 2000, kTilesCheckMs = 2000;

using xm::modules::nowMs;

// The shown tiles followed (the tiles' thread).
void checkTiles(const xm::unreal::Reader& ue)
{
    static long long checkedAt = 0;
    const long long now = nowMs();
    if (now - g_tilesShownAt.load() > kPageShownMs || now - checkedAt < kTilesCheckMs)
        return;
    checkedAt = now;
    for (std::size_t l = 0; l < g_layers.size(); ++l) {
        Layer& layer = g_layers[l];
        for (std::size_t i = 0; i < layer.tiles.size(); ++i) {
            Tile tile;
            {
                const std::lock_guard lock(g_lock);
                tile = layer.tiles[i];
            }
            if (tile.state != Tile::State::Shown || !tile.texture)
                continue; // only its copy left (its reload failed): kept as it is
            if (objects::alive(ue, *g_host, tile.texture, tile.objectIndex)) {
                if (!takeNative(tile, objects::nativeOf(*g_host, tile.texture, layer.line.offsets)))
                    tile = Tile{}; // nothing to show: loaded again when the page asks it
            } else if (tile.kept && tile.width >= static_cast<std::uint64_t>(layer.line.tile)) {
                tile.texture = 0; // its copy has every detail: nothing to load again
            } else if (tile.kept) {
                tile.texture = 0, tile.state = Tile::State::Asked, tile.waited = {}; // loaded again, its copy shown meanwhile
            } else {
                tile = Tile{};
            }
            const std::lock_guard lock(g_lock);
            layer.tiles[i] = tile;
            if (tile.state == Tile::State::Asked)
                g_waiting.emplace_back(l, i);
        }
    }
}

// The tiles' own thread: the holder's, busy for seconds after a load and at each look of the overlay, kept them waiting.
void followTiles(xm::unreal::Holder& holder)
{
    static HeldReader reader(holder);
    std::thread([] {
        constexpr DWORD kPassMs = 50;
        for (;; Sleep(kPassMs)) {
            const xm::unreal::Reader* ue = reader.get();
            if (!ue)
                continue;
            checkTiles(*ue);
            bool waiting = false;
            {
                const std::lock_guard lock(g_lock);
                waiting = !g_waiting.empty();
            }
            if (waiting)
                tilesPass(*ue);
        }
    }).detach();
}

// Numbers as a parameter's bytes for calls::fillParams ("hex:..."): doubles (Unreal 5) or floats (Unreal 4).
std::string hexOf(std::initializer_list<double> values, bool doubles)
{
    std::string hex = "hex:";
    for (const double value : values) {
        std::uint8_t bytes[8] = {};
        const float narrow = static_cast<float>(value);
        doubles ? std::memcpy(bytes, &value, 8) : std::memcpy(bytes, &narrow, 4);
        hex += xm::bytes::toHex(bytes, doubles ? 8 : 4);
    }
    return hex;
}

constexpr std::int32_t kVectorDoubles = 24, kVectorFloats = 12; // an FVector's size: UE5's, UE4's

// An FVector of `size` bytes (one of the two) at `bytes`, in this process.
std::array<double, 3> vectorIn(const std::uint8_t* bytes, std::int32_t size)
{
    std::array<double, 3> vector{};
    if (size == kVectorDoubles) {
        std::memcpy(vector.data(), bytes, kVectorDoubles);
        return vector;
    }
    float narrow[3];
    std::memcpy(narrow, bytes, kVectorFloats);
    return {narrow[0], narrow[1], narrow[2]};
}

// The size of the world place a function takes, its first structure; 0 when that is no FVector.
std::int32_t vectorParameter(const xm::unreal::Reader& ue, std::uintptr_t function)
{
    for (const xm::unreal::Field& f : function ? ue.fields(function) : std::vector<xm::unreal::Field>{})
        if (!(f.flags & xm::unreal::kReturnParm) && f.type == "StructProperty" && f.size)
            return f.size == kVectorDoubles || f.size == kVectorFloats ? f.size : 0;
    return 0;
}

// A world place on the picture, in pixels from its bottom left.
mappage::Point pointOf(const xm::ManifestWorldMap& line, const std::array<double, 3>& place)
{
    const auto axis = [&](char name, int sign) { return sign * (name == 'X' ? place[0] : place[1]); };
    return {(axis(line.rightAxis, line.rightSign) - line.left) * line.scale, (axis(line.upAxis, line.upSign) - line.bottom) * line.scale};
}

// Whether a point falls on the layer's picture.
bool onPicture(const xm::ManifestWorldMap& line, const mappage::Point& point)
{
    return point.u >= 0 && point.u < static_cast<double>(line.columns) * line.tile && point.v >= 0 && point.v < static_cast<double>(line.rows) * line.tile;
}

// Whether the game is in a level the line is the map of (world=), or the line names none.
bool worldShown(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line)
{
    return line.world.empty() || line.ofWorld(ue.nameOf(ue.viewportWorld()));
}

// Whether a layer (`line` is its own) is only a part of the world, a building or a town, the rest being on a next map: one
// placed by its axes with another after it.
bool partOfWorld(const xm::ManifestWorldMap& line)
{
    return !line.floors.empty() || !line.world.empty() || (line.projectClass.empty() && &line != &g_layers.back().line);
}

// Whether the layer shows a place there, at that height: a part of the world only within its picture.
bool shows(const xm::ManifestWorldMap& line, const mappage::Point& point, double height)
{
    return line.atHeight(height) && (!partOfWorld(line) || onPicture(line, point));
}

// Set when the game's projection cannot be asked at all (no live object, no such function, a call refused), as opposed
// to places it puts on no map of the line. By thread.
thread_local bool g_projectionFailed = false; // the minimap's thread asks too

// A live object of that class (not a default one), kept by class while it lives; 0 when there is none (looked for again
// only some seconds later: a whole walk of the object table). The holder's thread.
std::uintptr_t liveObject(const xm::unreal::Reader& ue, const std::string& className)
{
    constexpr auto kLookAgain = std::chrono::seconds(5);
    struct Found {
        std::uintptr_t object = 0;
        std::int32_t index = 0;
        std::chrono::steady_clock::time_point looked{};
    };
    static std::map<std::string, Found> found; // by class: the layers' lines often name the same object
    static std::mutex lock; // the holder's thread and the minimap's
    const std::lock_guard held(lock);
    auto& [object, index, looked] = found[className];
    if (object && objects::alive(ue, *g_host, object, index))
        return object;
    object = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - looked < kLookAgain)
        return 0;
    looked = now;
    const std::uintptr_t wanted = ue.findClass(className);
    if (wanted)
        object = ue.firstObject([&](std::uintptr_t candidate) { return ue.classOf(candidate) == wanted && !objects::isDefault(ue, candidate); });
    if (object)
        index = objects::indexOf(*g_host, object);
    return object;
}

// Where the game itself puts world places on its map (mapproject): its object's function asked, its answer in
// fractions of the picture from the top left; none outside that map (0, 0) or when it cannot be asked (said once,
// g_projectionFailed set). All the places in one pass of the game thread per map id. The holder's thread.
std::vector<std::optional<mappage::Point>> projected(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                                     const std::vector<std::array<double, 3>>& places)
{
    static std::mutex lock; // the holder's thread and the minimap's
    const std::lock_guard held(lock);
    static std::string said;
    std::vector<std::optional<mappage::Point>> points(places.size());
    const auto say = [](const std::string& why) {
        if (why != said)
            xm::modules::say("map: " + why);
        said = why;
    };
    const auto fail = [&](const std::string& why) {
        say(why);
        g_projectionFailed = true;
        return points;
    };
    const std::uintptr_t object = liveObject(ue, line.projectClass);
    if (!object)
        return fail("no live " + line.projectClass);
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), line.projectFunction);
    const std::int32_t vectorSize = vectorParameter(ue, function);
    const xm::unreal::Field returned = ue.returnField(function).value_or(xm::unreal::Field{.offset = -1});
    const std::int32_t returnAt = returned.offset, returnSize = returned.size;
    if (!vectorSize || (returnSize != 16 && returnSize != 8))
        return fail(line.projectFunction + " not found, or not a location to a 2D vector");
    const auto locationOf = [&](const std::array<double, 3>& place) { return hexOf({place[0], place[1], place[2]}, vectorSize == kVectorDoubles); };
    const auto read = objects::gameRead(g_host);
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

// mapPoints, or none while the game's map is not up yet (its projection failing, said in the log): to ask again later.
std::optional<std::vector<std::optional<mappage::Point>>> placedOnMap(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                                                      const std::vector<std::array<double, 3>>& places)
{
    g_projectionFailed = false;
    auto points = mapPoints(ue, line, places);
    return g_projectionFailed ? std::nullopt : std::optional(std::move(points));
}

// mapPoints, the holes of a game's projection crossed: a painted map is stretched over the world by patches, with gaps a
// few metres wide between some, where the game answers nothing. A place in one is set between its two edges, along the
// direction it is narrowest; a place off the map has no edge on one side, and stays off it.
std::vector<std::optional<mappage::Point>> mapPointsWhole(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                                          const std::vector<std::array<double, 3>>& places)
{
    auto points = mapPoints(ue, line, places);
    if (line.projectClass.empty())
        return points;
    constexpr std::array<double, 5> kStepsCm{200, 400, 600, 900, 1300};
    constexpr double kDiagonal = 0.70710678;
    constexpr std::array<std::array<double, 2>, 4> kDirections{{{1, 0}, {0, 1}, {kDiagonal, kDiagonal}, {kDiagonal, -kDiagonal}}};
    std::vector<std::size_t> missing;
    std::vector<std::array<double, 3>> probes; // by missing place, direction, side, step
    for (std::size_t i = 0; i < places.size(); ++i)
        if (!points[i]) {
            missing.push_back(i);
            for (const auto& [x, y] : kDirections)
                for (const double side : {-1.0, 1.0})
                    for (const double step : kStepsCm)
                        probes.push_back({places[i][0] + x * side * step, places[i][1] + y * side * step, places[i][2]});
        }
    if (missing.empty())
        return points;
    const auto found = mapPoints(ue, line, probes);
    std::size_t next = 0;
    for (const std::size_t i : missing) {
        double narrowest = 0;
        for (std::size_t direction = 0; direction < kDirections.size(); ++direction) {
            std::optional<mappage::Point> edge[2];
            double distance[2] = {};
            for (int side = 0; side < 2; ++side, next += kStepsCm.size())
                for (std::size_t step = 0; step < kStepsCm.size() && !edge[side]; ++step)
                    if (found[next + step])
                        edge[side] = found[next + step], distance[side] = kStepsCm[step];
            const double width = distance[0] + distance[1];
            if (!edge[0] || !edge[1] || (narrowest > 0 && width >= narrowest))
                continue;
            narrowest = width;
            const double share = distance[0] / width;
            points[i] = mappage::Point{std::lerp(edge[0]->u, edge[1]->u, share), std::lerp(edge[0]->v, edge[1]->v, share)};
        }
    }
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
    const xm::ManifestWorldMap& line = layer.line;
    if (const auto text = line.labelRow.empty() ? xm::textKey(line.labelTable) : std::nullopt) {
        const std::string key = text->keyOf(line.label.substr(0, line.label.find_first_not_of("0123456789")));
        auto name = objects::keyedText(ue, *g_host, text->space, key);
        if (!name)
            return; // the game paused or loading: read again next second
        layer.nameRead = true;
        if (name->empty())
            xm::modules::say("map: no text " + text->space + ":" + key);
        const std::lock_guard lock(g_lock);
        layer.name = std::move(*name);
        return;
    }
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, line.labelTable, false);
    if (objects::comesLater(table, layer.namePasses))
        return;
    layer.nameRead = true;
    const auto texts = table ? rowTexts(ue, objects::rowStructOf(ue, *g_host, table), line.labelField) : std::nullopt;
    std::string name;
    for (const objects::TableRow& row : texts ? objects::tableRows(ue, *g_host, table) : std::vector<objects::TableRow>{})
        if (sameName(row.name, line.labelRow))
            name = (*texts)(row.row);
    if (name.empty())
        xm::modules::say(std::format("map: no {} text in row {} of {}", line.labelField, line.labelRow, line.labelTable));
    const std::lock_guard lock(g_lock);
    layer.name = std::move(name);
}

// The mapplace rows of the mapplaces table: each one's label, row name and world place, appended.
void readTablePlaces(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line, std::uintptr_t table,
                     std::vector<std::string>& labels, std::vector<std::string>& rows, std::vector<std::array<double, 3>>& spots)
{
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    const auto field = rowStruct ? objects::fieldOf(ue, rowStruct, line.placesField) : std::nullopt;
    // Only a place's structures: another of the same size (an FRotator, an FText) would give places anywhere.
    const std::string kind = field && field->type == "StructProperty" && field->structure ? ue.nameOf(field->structure) : "";
    if (kind != "Transform" && kind != "Vector") {
        xm::modules::say("map: no Transform or Vector field " + line.placesField + " in the rows of " + line.placesTable);
        return;
    }
    // The rows' own names (mapplaces' third word).
    const auto nameOf = line.placesNames.empty() ? std::nullopt : rowTexts(ue, rowStruct, line.placesNames);
    if (!line.placesNames.empty() && !nameOf)
        xm::modules::say("map: " + line.placesNames + " is no text field of the rows of " + line.placesTable);
    const bool named = nameOf.has_value();
    // The rows shown and their world places, then all placed at once (the game's projection: a pass per map id).
    for (const objects::TableRow& row : objects::tableRows(ue, *g_host, table)) {
        auto shown = std::ranges::find_if(line.places, [&](const auto& place) { return sameName(row.name, place.first); });
        if (shown == line.places.end()) // "mapplace * <label>": every row not named, under that label
            shown = std::ranges::find(line.places, std::string("*"), &std::pair<std::string, std::string>::first);
        if (shown == line.places.end() && !named)
            continue;
        if (const auto place = placeIn(row.row, *field)) {
            std::string label = shown != line.places.end() ? shown->second : (*nameOf)(row.row); // a mapplace line's label first
            labels.push_back(label.empty() ? row.name : std::move(label));
            rows.push_back(row.name);
            spots.push_back(*place);
        }
    }
}

// Whether a layer has places to read: a table's (map places) or its own (map place ... at=).
bool hasPlaces(const xm::ManifestWorldMap& line)
{
    return !line.placesTable.empty() || !line.spots.empty();
}

// The holder's thread, once the world is in: the mapplace rows of the mapplaces table, with their place, then the map's
// own places (map place ... at=). Said once in the log when the table or its field cannot be read.
void readPlaces(const xm::unreal::Reader& ue, Layer& layer)
{
    const xm::ManifestWorldMap& line = layer.line;
    std::vector<std::string> labels, rows; // each spot's label and its table row ("" for a place of its own)
    std::vector<std::array<double, 3>> spots;
    const auto names = line.placesNumbered() ? xm::textKey(line.placesTable) : std::nullopt;
    if (!line.placesTable.empty() && !names) {
        const std::uintptr_t table = objects::loadAsset(ue, *g_host, line.placesTable, false);
        if (objects::comesLater(table, layer.placesPasses))
            return;
        readTablePlaces(ue, line, table, labels, rows, spots);
    }
    for (const xm::ManifestWorldMap::Spot& spot : line.spots) {
        if (spot.pin()) // readInlinePins'
            continue;
        auto name = names ? objects::keyedText(ue, *g_host, names->space, names->keyOf(spot.label)) : std::string{};
        if (!name) // the game paused or loading: read again next second
            return;
        labels.push_back(name->empty() ? spot.label : std::move(*name));
        rows.push_back(names ? spot.label : std::string{});
        spots.push_back(spot.at);
    }
    const auto placed = placedOnMap(ue, line, spots);
    if (!placed) // read again next second
        return;
    layer.placesRead = true;
    const auto& points = *placed;
    std::vector<mappage::Place> places;
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < spots.size(); ++i) {
        if (!points[i] || !shows(line, *points[i], spots[i][2]))
            continue;
        places.push_back({*points[i], spots[i][0], spots[i][1], spots[i][2], true, labels[i]});
        kept.push_back(rows[i]);
    }
    const auto ownPlaces = static_cast<std::size_t>(std::ranges::count_if(line.spots, [](const auto& spot) { return !spot.pin(); }));
    xm::modules::say(std::format("map: {} places from {} map place lines", places.size(), line.places.size() + ownPlaces));
    const std::lock_guard lock(g_lock);
    layer.places = std::move(places);
    layer.placeRows = std::move(kept);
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
    std::vector<std::uint8_t> params;
    why = objects::callFilled(ue, *g_host, object, function, args, params);
    if (!why.empty()) {
        why = std::format("{}: {}", name, why);
        return 0;
    }
    const auto answer = ue.returnField(function);
    if (!answer || answer->size != 8)
        return 1;
    std::uintptr_t returned = 0;
    std::memcpy(&returned, params.data() + answer->offset, 8);
    if (!returned)
        why = std::format("{} returned none", name);
    return returned;
}

// The structure a function takes, its World and Owner the level and the character; empty without one. The holder's thread.
std::vector<std::uint8_t> worldAndOwner(const xm::unreal::Reader& ue, std::uintptr_t function, std::uintptr_t pawn)
{
    std::vector<std::uint8_t> named;
    for (const xm::unreal::Field& p : function ? ue.fields(function) : std::vector<xm::unreal::Field>{}) {
        if (p.type != "StructProperty" || !p.structure || p.size < 16)
            continue;
        named.resize(static_cast<std::size_t>(p.size));
        for (const auto& [name, value] : {std::pair("World", ue.outerOf(ue.outerOf(pawn))), std::pair("Owner", pawn)})
            if (const auto place = objects::fieldOf(ue, p.structure, name); place && place->type == "ObjectProperty")
                std::memcpy(named.data() + place->offset, &value, sizeof(value));
    }
    return named;
}

// The game's own travel to a numbered place (map travel <class>.<function>): an object of that class made, its field set to
// the number, its function called with a structure naming the world and its owner. "" once asked, or why not. The holder's
// thread.
std::string travelToNumber(const xm::unreal::Reader& ue, std::uintptr_t pawn, const xm::ManifestWorldMap& line, const std::string& number)
{
    if (!calls::worldSettled(ue)) // a travel asked during another took the game down
        return "a level is loading";
    if (!enemies::knows(ue, pawn)) // the title screen's character, or a load's stand-in
        return "the character is not set up yet";
    const std::uintptr_t travelClass = ue.findClass(line.travelClass);
    const std::uintptr_t statics = objects::defaultOf(ue, *g_host, ue.findClass("GameplayStatics"));
    const std::uintptr_t function = travelClass ? calls::findFunction(ue, travelClass, line.travelFunction.c_str()) : 0;
    const auto field = travelClass ? objects::fieldOf(ue, travelClass, line.travelField) : std::nullopt;
    const std::vector<std::uint8_t> named = worldAndOwner(ue, function, pawn);
    std::int32_t id = 0;
    if (!statics || named.empty() || !field || field->type != "IntProperty" || !xm::readNumber(std::string_view(number), id))
        return std::format("no {}.{} taking a structure, or no number {}", line.travelClass, line.travelFunction, line.travelField);
    std::string why;
    const std::uintptr_t made = callOn(ue, statics, "SpawnObject", {std::format("{:X}", travelClass), std::format("{:X}", pawn)}, why);
    if (!made)
        return why;
    if (!g_host->write(made + static_cast<std::uintptr_t>(field->offset), &id, sizeof(id)))
        return "its number not written";
    callOn(ue, made, line.travelFunction.c_str(), {"hex:" + xm::bytes::toHex(named.data(), named.size())}, why);
    return why;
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

// A place clicked twice: the game's own travel there (maptravel), else the character moved there at once, on the
// holder's thread.
void go(std::size_t index, const mappage::Place& place)
{
    const Layer& layer = g_layers[index];
    std::string row;
    const xm::ManifestWorldMap::PinKind* pinKind = nullptr; // a pin with the game's own travel: its kind (kept as long as the game)
    {
        const std::lock_guard lock(g_lock);
        for (std::size_t i = 0; i < layer.places.size() && i < layer.placeRows.size(); ++i)
            if (layer.places[i].x == place.x && layer.places[i].y == place.y && layer.places[i].z == place.z)
                row = layer.placeRows[i];
        for (const Layer::Pin& pin : layer.pins)
            if (!pin.row.empty() && pin.at == std::array{place.x, place.y, place.z} && pin.kind == place.kind)
                if (const auto& kind = layer.line.pinKinds[pin.kind - g_pinKindsFrom[index]]; !kind.travelClass.empty())
                    row = pin.row, pinKind = &kind;
    }
    // The game's travel loads the place's levels, the game held meanwhile (seen up to 50 s for a far place): the menu,
    // open over it, would show a game seemingly frozen. Closed, as the game's own map closes.
    const bool travelling = pinKind || (!layer.line.travelClass.empty() && !row.empty());
    if (travelling)
        g_host->play("x");
    // A place of the manifest's own (map place ... at=): its altitude the game's data, not always the ground's.
    const bool ownPlace = std::ranges::any_of(layer.line.spots, [&](const auto& spot) { return spot.at == std::array{place.x, place.y, place.z}; });
    g_holder->run([at = std::array{place.x, place.y, place.z}, name = place.name, row, travelling, pinKind, ownPlace, line = &layer.line](const xm::unreal::Reader& ue, std::uintptr_t pawn) {
        std::string why;
        bool gone = false;
        if (travelling) {
            why = positions::leaving(ue, pawn, at, [&] {
                if (!pinKind)
                    return line->travelFunction.empty() ? travel(ue, pawn, *line, row) : travelToNumber(ue, pawn, *line, row);
                const std::uintptr_t object = liveObject(ue, pinKind->travelClass);
                std::string failed = object ? "" : "no " + pinKind->travelClass;
                if (object)
                    callOn(ue, object, pinKind->travelFunction.c_str(), {"text:" + row}, failed);
                return failed;
            });
            gone = why.empty();
        } else {
            gone = positions::goHeld(ue, pawn, at, why, ownPlace);
        }
        if (!gone)
            xm::modules::say("map: teleport to " + name + ": " + why);
        mappage::sayGone(name, gone);
    });
}

// The layer a place is on, the first as the page's, and where on it. The layers of the game's own projections other than
// `last` only now and then: each is a question to the game. The follow's thread.
std::optional<std::pair<std::size_t, mappage::Point>> layerAt(const xm::unreal::Reader& ue, const std::array<double, 3>& place, std::size_t last)
{
    constexpr long long kEveryLayerMs = 1000;
    static long long askedAt = 0;
    for (std::size_t layer = 0; layer < g_layers.size(); ++layer) {
        const xm::ManifestWorldMap& line = g_layers[layer].line; // never changed once started
        if ((!line.projectClass.empty() && layer != last) || !worldShown(ue, line))
            continue;
        if (const auto point = mapPointsWhole(ue, line, {place}).front(); point && shows(line, *point, place[2]))
            return std::pair(layer, *point);
    }
    if (nowMs() - askedAt < kEveryLayerMs)
        return std::nullopt;
    askedAt = nowMs();
    for (std::size_t layer = 0; layer < g_layers.size(); ++layer)
        if (!g_layers[layer].line.projectClass.empty())
            if (const auto point = mapPoints(ue, g_layers[layer].line, {place}).front())
                return std::pair(layer, *point);
    return std::nullopt;
}

// How many map pixels a metre covers at `place` (centimetres) on `layer`, where it is `point`: a second place asked once a
// second at most (a question to the game), 0 the other times. The other side asked when the first is off the map (its
// edge). The follow's thread.
double pixelsPerMetre(const xm::unreal::Reader& ue, std::size_t layer, const std::array<double, 3>& place, const mappage::Point& point)
{
    constexpr long long kEveryMs = 1000;
    constexpr double kAsideMetres = 10; // far enough that a painted map's pixels tell, near enough to stay on its patch
    static long long askedAt = 0;
    static std::size_t askedLayer = 0;
    if (nowMs() - askedAt < kEveryMs && layer == askedLayer) // another layer: measured at once, its minimap waits for it
        return 0;
    askedAt = nowMs(), askedLayer = layer;
    const double aside = kAsideMetres * objects::kCmPerMetre;
    const auto points = mapPointsWhole(ue, g_layers[layer].line, {{place[0] + aside, place[1], place[2]}, {place[0] - aside, place[1], place[2]}});
    const auto& near = points[0] ? points[0] : points[1];
    return near ? std::hypot(near->u - point.u, near->v - point.v) / kAsideMetres : 0;
}

// While the minimap is drawn, where the character is on the map, asked several times a second apart from the pass of every
// second (the holder's thread may be busy much longer). Asked of the game each time, the enemies too: between two places
// of a painted map nothing tells how it is stretched.
void followCharacter(xm::unreal::Holder& holder)
{
    static HeldReader reader(holder);
    std::thread([] {
        std::size_t lastLayer = 0;
        for (;; std::this_thread::sleep_for(mappage::followEvery())) {
            const xm::unreal::Reader* known = reader.get();
            if (!known || !mappage::minimapShown() || !calls::worldSettled(*known))
                continue;
            const xm::unreal::Reader& ue = *known;
            std::uintptr_t pawn = 0;
            std::int32_t index = -1;
            {
                const std::lock_guard lock(g_lock);
                pawn = g_followedPawn, index = g_followedIndex;
            }
            const auto place = pawn && objects::alive(ue, *g_host, pawn, index) ? objects::placeOf(ue, *g_host, pawn) : std::nullopt;
            if (!place || ((*place)[0] == 0 && (*place)[1] == 0 && (*place)[2] == 0))
                continue;
            const auto on = layerAt(ue, *place, lastLayer);
            if (!on)
                continue;
            lastLayer = on->first;
            mappage::follow({on->first, on->second, objects::metres((*place)[0]), objects::metres((*place)[1]), pixelsPerMetre(ue, on->first, *place, on->second)},
                            [&ue](std::size_t layer, std::vector<std::array<double, 3>> foes) {
                                for (auto& foe : foes)
                                    for (double& axis : foe)
                                        axis *= objects::kCmPerMetre;
                                return mapPointsWhole(ue, g_layers[layer].line, foes);
                            });
        }
    }).detach();
}

// ---- The page's source: the render thread's.

void* tile(std::size_t layer, std::size_t, std::uint32_t x, std::uint32_t y, bool& pending)
{
    const xm::ManifestWorldMap& line = g_layers[layer].line;
    if (x >= static_cast<std::uint32_t>(line.columns) || y >= static_cast<std::uint32_t>(line.rows))
        return nullptr;
    std::size_t index = (line.rows - 1 - y) * line.columns + x; // the page's rows go up, the textures' down
    g_tilesShownAt = nowMs(); // the page shows tiles: checkTiles keeps them sharp
    if (g_files[layer])
        return g_files[layer]->tile(layer, 0, x, y, 0, pending);
    const std::lock_guard lock(g_lock);
    index += g_layers[layer].floor * line.columns * line.rows;
    Tile& asked = g_layers[layer].tiles[index];
    if (asked.state == Tile::State::Shown || (asked.state == Tile::State::Asked && asked.kept && asked.native))
        return reinterpret_cast<void*>(asked.native); // loaded again: its copy meanwhile
    if (asked.state == Tile::State::None)
        return nullptr;
    pending = true;
    if (asked.state == Tile::State::Unasked) {
        asked.state = Tile::State::Asked;
        g_waiting.emplace_back(layer, index);
    }
    return nullptr;
}

// ---- Calls by batches: the game asked about many things in one pass on its thread.

// The function called on `object` once per argument list, all in one pass on the game's thread: each call's
// parameters after it (its return value inside); none if one could not be filled or the calls failed.
std::optional<std::vector<std::vector<std::uint8_t>>> callBatch(const xm::unreal::Reader& ue, std::uintptr_t object, std::uintptr_t function,
                                                                const std::vector<std::vector<std::string>>& arguments)
{
    std::vector<std::vector<std::uint8_t>> blocks;
    if (!objects::callForEach(ue, *g_host, object, function, arguments, blocks).empty())
        return std::nullopt;
    return blocks;
}

// The text of an FString a call gave back, at `bytes` in this process.
std::string textIn(const std::uint8_t* bytes)
{
    constexpr std::int32_t kLongest = 1024; // characters: a name, a path
    return objects::stringOf(*g_host, bytes, kLongest);
}

// Whether a call can take it as a "text:" argument.
bool ascii(const std::string& text)
{
    return std::ranges::all_of(text, [](unsigned char c) { return c < 0x80; });
}

// The texts a static function gives for keys, in the game's language: "" for one it does not have (it gives the key back,
// in brackets). None when it cannot be asked, `known` false when there is no such function. The holder's thread.
// shortcut: the strings returned are never freed (one per key, once per session).
std::optional<std::vector<std::string>> textsOf(const xm::unreal::Reader& ue, const std::string& className, const std::string& functionName,
                                                const std::vector<std::string>& keys, bool& known)
{
    std::vector<std::vector<std::string>> arguments;
    for (const std::string& key : keys)
        arguments.push_back({"text:" + key});
    const std::uintptr_t library = objects::defaultOf(ue, *g_host, ue.findClass(className));
    const std::uintptr_t function = library ? calls::findFunction(ue, ue.classOf(library), functionName) : 0;
    const auto returned = ue.returnField(function);
    known = returned.has_value();
    const auto blocks = returned ? callBatch(ue, library, function, arguments) : std::nullopt;
    if (!blocks) {
        static std::set<std::string> said; // once for each
        if (said.insert(className + "." + functionName).second)
            xm::modules::say(std::format("map: no names from {}.{}", className, functionName));
        return std::nullopt;
    }
    std::vector<std::string> texts;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        texts.push_back(textIn((*blocks)[i].data() + returned->offset));
        if (xm::unreal::untranslated(texts.back(), keys[i]))
            texts.back().clear();
    }
    return texts;
}

// ---- Regions (mapregions): each place's region, asked of the game a few at a time, named by its table's row.
// Or found by the menu in the outlines actors of the world draw on the ground.

// The regions' outlines: every actor of the line's class, its spline's points in the world, its region named by the text
// of its key (one without a text is no region the player knows). False until they are there. The holder's thread.
bool readOutlines(const xm::unreal::Reader& ue, Layer& layer)
{
    const std::uintptr_t first = liveObject(ue, layer.line.regionClass); // looked for every few seconds at most
    if (!first)
        return false;
    const std::uintptr_t actorClass = ue.classOf(first);
    const auto root = objects::fieldOf(ue, actorClass, "RootComponent"), name = objects::fieldOf(ue, actorClass, layer.line.regionField);
    std::uintptr_t component = 0;
    if (!root || !name || name->type != "StrProperty" || !g_host->read(first + static_cast<std::uintptr_t>(root->offset), &component, sizeof component) || !component)
        return true; // not what the line says: never asked again
    const auto inside = [&](const std::optional<xm::unreal::Field>& field, const char* next) {
        return field && field->structure ? objects::fieldOf(ue, field->structure, next) : std::nullopt;
    };
    const auto curves = objects::fieldOf(ue, ue.classOf(component), "SplineCurves");
    const auto position = inside(curves, "Position"), points = inside(position, "Points");
    const auto value = points && points->elementStructure ? objects::fieldOf(ue, points->elementStructure, "OutVal") : std::nullopt;
    if (!value || points->elementSize <= 0)
        return true;
    std::vector<xm::unreal::Outline> outlines;
    std::vector<std::string> keys;
    ue.eachObject([&](std::uintptr_t actor) {
        std::array<std::uint8_t, objects::kFStringBytes> text{};
        std::uintptr_t spline = 0, data = 0;
        std::int32_t made = 0;
        if (ue.classOf(actor) != actorClass || !g_host->read(actor + static_cast<std::uintptr_t>(root->offset), &spline, sizeof spline) || !spline ||
            !g_host->read(actor + static_cast<std::uintptr_t>(name->offset), text.data(), text.size()))
            return;
        const std::uintptr_t array = spline + static_cast<std::uintptr_t>(curves->offset + position->offset + points->offset);
        constexpr std::int32_t kMostPoints = 4096; // more: not an outline
        const auto attachment = objects::attachmentOf(ue, *g_host, spline); // shortcut: an actor attached to another is not looked through
        if (!attachment || !g_host->read(array, &data, sizeof data) || !g_host->read(array + sizeof data, &made, sizeof made) || made < 3 || made > kMostPoints)
            return;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(made) * static_cast<std::size_t>(points->elementSize));
        const std::string called = textIn(text.data());
        if (called.empty() || !ascii(called) || !g_host->read(data, bytes.data(), bytes.size()))
            return;
        xm::unreal::Outline outline;
        for (std::int32_t p = 0; p < made; ++p) {
            const std::uint8_t* at = bytes.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(points->elementSize) + value->offset;
            const auto world = xm::unreal::outOf(*attachment, vectorIn(at, value->size));
            outline.points.push_back({world[0], world[1]});
        }
        outlines.push_back(std::move(outline)), keys.push_back(called);
    });
    bool known = false;
    const auto names = textsOf(ue, layer.line.regionNamesClass, layer.line.regionNamesFunction, keys, known);
    if (!names)
        return !known; // the game did not answer: again next second
    std::vector<std::string> regions{""}; // 0: none
    for (std::size_t i = 0; i < outlines.size(); ++i)
        if (!(*names)[i].empty()) {
            outlines[i].region = static_cast<int>(regions.size());
            regions.push_back((*names)[i]);
            layer.outlines.push_back(std::move(outlines[i]));
        }
    xm::modules::say(std::format("map: {} regions outlined by {} of {} actors", regions.size() - 1, layer.line.regionClass, keys.size()));
    const std::lock_guard lock(g_lock);
    layer.regionNames = std::move(regions);
    return true;
}

// The regions' names, in their table's order (row 0: none). The holder's thread; false while the table is not there.
bool readRegionNames(const xm::unreal::Reader& ue, Layer& layer)
{
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, layer.line.regionTable, false);
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    const auto text = rowStruct ? rowTexts(ue, rowStruct, layer.line.regionField) : std::nullopt;
    if (!text)
        return false;
    std::vector<std::string> names;
    for (const objects::TableRow& row : objects::tableRows(ue, *g_host, table))
        names.push_back((*text)(row.row));
    const std::lock_guard lock(g_lock);
    layer.regionNames = std::move(names);
    return true;
}

// The region numbers of world places (none where the game could not be asked). The holder's thread.
std::vector<std::optional<int>> regionsOf(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line,
                                          const std::vector<std::array<double, 3>>& places)
{
    std::vector<std::optional<int>> numbers(places.size());
    const std::uintptr_t object = places.empty() ? 0 : liveObject(ue, line.regionClass);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), line.regionFunction) : 0;
    const auto returned = ue.returnField(function);
    const std::int32_t vectorSize = vectorParameter(ue, function);
    if (!returned || returned->type != "IntProperty" || !vectorSize)
        return numbers;
    std::vector<std::vector<std::string>> arguments;
    for (const auto& [x, y, z] : places)
        arguments.push_back({hexOf({x, y, z}, vectorSize == kVectorDoubles)});
    const auto blocks = callBatch(ue, object, function, arguments);
    for (std::size_t i = 0; blocks && i < places.size(); ++i) {
        int number = 0;
        std::memcpy(&number, (*blocks)[i].data() + returned->offset, sizeof number);
        numbers[i] = number;
    }
    return numbers;
}

// The regions the player went to, asked again every few seconds (the holder's thread): one call per region.
void askVisited(const xm::unreal::Reader& ue, Layer& layer)
{
    constexpr auto kAskAgain = std::chrono::seconds(5);
    static std::chrono::steady_clock::time_point askedAt{};
    const auto now = std::chrono::steady_clock::now();
    if (layer.line.regionVisited.empty() || now - askedAt < kAskAgain)
        return;
    askedAt = now;
    const std::uintptr_t object = liveObject(ue, layer.line.regionClass);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), layer.line.regionVisited) : 0;
    const auto returned = ue.returnField(function);
    std::size_t count = 0;
    {
        const std::lock_guard lock(g_lock);
        count = layer.regionNames.size();
    }
    if (!returned || returned->type != "BoolProperty" || count == 0) {
        static bool said = false;
        if (function && !std::exchange(said, true))
            xm::modules::say("map: " + layer.line.regionVisited + " gives no bool");
        return;
    }
    std::vector<std::vector<std::string>> arguments;
    for (std::size_t i = 0; i < count; ++i)
        arguments.push_back({std::to_string(i)});
    const auto blocks = callBatch(ue, object, function, arguments);
    if (!blocks)
        return;
    std::vector<bool> visited(count);
    for (std::size_t i = 0; i < count; ++i)
        visited[i] = (*blocks)[i][static_cast<std::size_t>(returned->offset)] != 0;
    const std::lock_guard lock(g_lock);
    layer.regionVisited = std::move(visited);
}

// Some of the layer's places and things without a region asked theirs (the holder's thread).
void askRegions(const xm::unreal::Reader& ue, Layer& layer)
{
    constexpr std::size_t kAskedPerPass = 48, kFoundPerPass = 4096; // the game's thread spared: a few dozen calls a second
    const bool outlined = layer.line.regionOutlines();
    const std::size_t perPass = outlined ? kFoundPerPass : kAskedPerPass;
    if (!layer.regionsRead && !(layer.regionsRead = outlined ? readOutlines(ue, layer) : readRegionNames(ue, layer)))
        return;
    askVisited(ue, layer);
    std::vector<std::array<double, 3>> spots;
    std::vector<std::size_t> placesAsked;
    std::vector<std::string> thingsAsked;
    std::vector<std::size_t> pinsAsked;
    {
        const std::lock_guard lock(g_lock);
        layer.placeRegions.resize(layer.places.size(), -1);
        for (std::size_t i = 0; i < layer.places.size() && spots.size() < perPass; ++i)
            if (layer.placeRegions[i] < 0)
                spots.push_back({layer.places[i].x, layer.places[i].y, layer.places[i].z}), placesAsked.push_back(i);
        for (const auto& [id, thing] : layer.things)
            if (thing.region < 0 && spots.size() < perPass)
                spots.push_back(thing.at), thingsAsked.push_back(id);
        for (std::size_t i = 0; i < layer.pins.size() && spots.size() < perPass; ++i)
            if (layer.pins[i].region < 0)
                spots.push_back(layer.pins[i].at), pinsAsked.push_back(i);
    }
    if (spots.empty())
        return;
    std::vector<std::optional<int>> numbers;
    if (outlined)
        for (const auto& spot : spots)
            numbers.push_back(xm::unreal::regionAt(layer.outlines, spot[0], spot[1]));
    else
        numbers = regionsOf(ue, layer.line, spots);
    const std::lock_guard lock(g_lock);
    for (std::size_t i = 0; i < placesAsked.size(); ++i)
        if (numbers[i] && placesAsked[i] < layer.placeRegions.size())
            layer.placeRegions[placesAsked[i]] = *numbers[i];
    for (std::size_t i = 0; i < thingsAsked.size(); ++i)
        if (const auto known = layer.things.find(thingsAsked[i]); known != layer.things.end() && numbers[placesAsked.size() + i])
            known->second.region = *numbers[placesAsked.size() + i];
    for (std::size_t i = 0, from = placesAsked.size() + thingsAsked.size(); i < pinsAsked.size(); ++i)
        if (pinsAsked[i] < layer.pins.size() && numbers[from + i])
            layer.pins[pinsAsked[i]].region = *numbers[from + i];
}

// ---- The game's own pins (mappins): where each is and its kind from a DataTable, its state from the game.

// "hex:" and the bytes of a 64-bit value, as a call's parameter (an object's address, a pin's id).
std::string hexOf(std::uint64_t value)
{
    return "hex:" + xm::bytes::toHex(&value, sizeof value);
}

// The names the kinds' functions give to a database's pins. False when the game did not answer (a load under way): to be asked again. The holder's
// thread.
bool namePins(const xm::unreal::Reader& ue, Layer& layer, std::size_t index)
{
    bool answered = true;
    for (std::size_t k = 0; k < layer.line.pinKinds.size(); ++k) {
        const xm::ManifestWorldMap::PinKind& kind = layer.line.pinKinds[k];
        std::vector<Layer::Pin*> pins; // changed by this thread only: read here without the lock
        std::vector<std::string> keys;
        for (Layer::Pin& pin : layer.pins)
            if (!kind.namesClass.empty() && pin.kind == g_pinKindsFrom[index] + k && pin.name.empty() && ascii(pin.row)) // text: takes ASCII only
                pins.push_back(&pin), keys.push_back(pin.row);
        if (pins.empty())
            continue;
        bool known = false;
        auto names = textsOf(ue, kind.namesClass, kind.namesFunction, keys, known);
        if (!names) {
            answered = answered && !known; // no such function: not asked again
            continue;
        }
        const std::lock_guard lock(g_lock);
        for (std::size_t i = 0; i < pins.size(); ++i)
            pins[i]->name = std::move((*names)[i]);
    }
    return answered;
}

// `pins` (all but their point) placed on the layer's picture, those it shows published (`pictured`: within it only): how many. None when they
// cannot be placed now: read again next second. The holder's thread.
std::optional<std::size_t> placePins(const xm::unreal::Reader& ue, Layer& layer, std::vector<Layer::Pin> pins, bool pictured = false)
{
    std::vector<std::array<double, 3>> spots;
    for (const Layer::Pin& pin : pins)
        spots.push_back(pin.at);
    const auto points = placedOnMap(ue, layer.line, spots);
    layer.pinsRead = points.has_value();
    if (!points)
        return std::nullopt;
    std::vector<Layer::Pin> kept;
    for (std::size_t i = 0; i < pins.size(); ++i)
        if (const auto& point = (*points)[i]; point && (pictured ? onPicture(layer.line, *point) : shows(layer.line, *point, pins[i].at[2]))) {
            pins[i].point = *point;
            kept.push_back(std::move(pins[i]));
        }
    const std::size_t count = kept.size();
    const std::lock_guard lock(g_lock);
    layer.pins = std::move(kept);
    return count;
}

// The pins of a database's tables, placed on the layer's picture (the holder's thread).
void readDatabase(const xm::unreal::Reader& ue, Layer& layer, std::size_t index)
{
    const xm::ManifestWorldMap& line = layer.line;
    // The game's map not up yet (its projection failing): read again next second. Asked of one place first, the database
    // being long to read.
    if (!placedOnMap(ue, line, std::vector<std::array<double, 3>>(1))) {
        layer.pinsRead = false;
        return;
    }
    std::vector<Layer::Pin> pins;
    for (const mapfiles::Place& place : mapfiles::places(g_host, line.pinsTable.substr(xm::ManifestWorldMap::kDatabase.size()), line.pinKinds))
        pins.push_back({.at = place.at, .kind = g_pinKindsFrom[index] + place.kind, .row = place.name});
    if (placePins(ue, layer, std::move(pins), true)) // outside it, another world's
        layer.pinsNamed = false;
}

constexpr auto kSavesEvery = std::chrono::seconds(10); // how often the saves' folder is looked at for a newer one

// A path from its UTF-8 text (the engine's, the manifest's).
std::filesystem::path utf8Path(std::string_view text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// The game's Saved folder, asked of the engine once; empty until it answers (the holder's thread).
const std::filesystem::path& savedFolder(const xm::unreal::Reader& ue)
{
    static std::filesystem::path folder;
    const std::uintptr_t library = folder.empty() ? objects::defaultOf(ue, *g_host, objects::classNamed(ue, *g_host, "KismetSystemLibrary")) : 0;
    const std::uintptr_t function = library ? calls::findFunction(ue, ue.classOf(library), "GetProjectSavedDirectory") : 0;
    const auto returned = ue.returnField(function);
    const auto blocks = returned ? callBatch(ue, library, function, {{}}) : std::nullopt;
    if (blocks) {
        if (const std::string saved = textIn(blocks->front().data() + returned->offset); !saved.empty())
            folder = utf8Path(saved);
    }
    return folder;
}

// Its saves' folder: the Saved folder's SaveGames; empty until the engine answers (the holder's thread).
std::filesystem::path savesFolder(const xm::unreal::Reader& ue)
{
    const std::filesystem::path& saved = savedFolder(ue);
    return saved.empty() ? saved : saved / "SaveGames";
}

// The files of the character's slots as the game lists them now, "<slot>.sav"; none when it did not answer for all of them
// (the holder's thread). shortcut: the arrays returned are never freed (a few hundred bytes every kSavesEvery).
std::optional<std::vector<std::filesystem::path>> slotFiles(const xm::unreal::Reader& ue, const xm::ManifestWorldMap& line)
{
    constexpr std::int32_t kMostSlots = 256; // more: misread
    std::vector<std::filesystem::path> slots;
    const std::uintptr_t object = liveObject(ue, line.pinsSlotsClass);
    for (const std::string& name : line.pinsSlotsFunctions) {
        const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0;
        const auto returned = ue.returnField(function);
        const std::int32_t stride = returned && returned->elementStructure ? ue.structSize(returned->elementStructure) : 0;
        const auto blocks = stride > 0 ? callBatch(ue, object, function, {{}}) : std::nullopt;
        const auto array = blocks ? calls::arrayIn(blocks->front(), returned->offset) : std::nullopt;
        if (!array) {
            static bool said = false;
            if (object && stride <= 0 && !std::exchange(said, true))
                xm::modules::say(std::format("map: no {}.{} giving an array of slots", line.pinsSlotsClass, name));
            return std::nullopt;
        }
        for (std::int32_t i = 0; i < std::min(array->count, kMostSlots); ++i) {
            std::uint8_t text[16] = {}; // an FString: the entry's first field
            if (!g_host->read(array->data + static_cast<std::uintptr_t>(i) * stride, text, sizeof(text)))
                return std::nullopt;
            const std::string slot = textIn(text) + ".sav";
            slots.emplace_back(std::u8string(slot.begin(), slot.end()));
        }
    }
    return slots;
}

// Whether the layer's pins are to be looked for in the saves now, every kSavesEvery: not before there are pins.
bool savesDue(Layer& layer)
{
    const auto now = std::chrono::steady_clock::now();
    if (layer.pins.empty() || now - layer.pinsAskedAt < kSavesEvery)
        return false;
    layer.pinsAskedAt = now;
    return true;
}

// The newest of a folder's files that `takes` accepts, and when it was written: an empty path when there is none; nullopt
// when the folder cannot be read. `Files`: the folder's own files, or its sub-folders' too.
template <class Files, class Takes>
std::optional<std::pair<std::filesystem::path, std::filesystem::file_time_type>> newestFile(const std::filesystem::path& folder, const Takes& takes)
{
    std::filesystem::path newest;
    std::filesystem::file_time_type written{};
    std::error_code failed;
    for (Files at(folder, failed), end; !failed && at != end; at.increment(failed))
        if (takes(at->path()))
            if (const auto when = at->last_write_time(failed); !failed && (newest.empty() || when > written))
                newest = at->path(), written = when;
    return failed ? std::nullopt : std::optional(std::pair{newest, written});
}

// The pins' states as the character's newest save has them, looked for every kSavesEvery and read when the game wrote
// one since (the holder's thread).
void readSavedStates(const xm::unreal::Reader& ue, Layer& layer)
{
    if (!savesDue(layer))
        return;
    const std::filesystem::path folder = savesFolder(ue);
    const auto slots = folder.empty() ? std::nullopt : slotFiles(ue, layer.line);
    if (!slots)
        return;
    const auto save = newestFile<std::filesystem::recursive_directory_iterator>(folder, [&](const std::filesystem::path& file) {
        return std::ranges::contains(*slots, file.filename()); // compared as paths: another file's name may not convert
    });
    if (!save || *save == std::pair{layer.saveRead, layer.saveWritten})
        return;
    const auto& [newest, written] = *save;
    mapfiles::States states; // a character without a save yet: none, not the last one's
    if (!newest.empty()) {
        auto read = mapfiles::savedStates(g_host, newest, layer.line.pinsSaveImage, layer.line.pinsSaveTable);
        if (!read)
            return; // being written: tried again
        states = std::move(*read);
    }
    layer.saveRead = newest, layer.saveWritten = written;
    const std::lock_guard lock(g_lock);
    for (Layer::Pin& pin : layer.pins)
        if (const auto state = states.find(pin.row); state != states.end())
            pin.state = state->second;
        else
            pin.state = -1; // not met yet
}

// Inline pins' states out of the newest save of their folder (map pins inline state=saves:), read again once a newer one is
// written (the holder's thread): a pin whose spawn id the save no longer holds is taken.
// shortcut: the folder's newest save, not the one loaded (an older one loaded shows the newest's until the next save); ask
// the game which slot is loaded if players mix campaigns.
void readPackedSaves(const xm::unreal::Reader& ue, Layer& layer)
{
    if (!savesDue(layer))
        return;
    const std::filesystem::path& saved = savedFolder(ue);
    if (saved.empty())
        return;
    const auto save = newestFile<std::filesystem::directory_iterator>(saved / utf8Path(layer.line.pinsSaveFolder),
                                                                      [](const std::filesystem::path& file) { return file.extension() == ".sav"; });
    if (!save || save->first.empty() || *save == std::pair{layer.saveRead, layer.saveWritten})
        return;
    const auto& [newest, written] = *save;
    std::vector<std::string> ids;   // the pins are changed by this thread only: read here without the lock
    std::vector<std::size_t> which; // each id's pin
    for (std::size_t i = 0; i < layer.pins.size(); ++i)
        if (!layer.pins[i].row.empty())
            ids.push_back(layer.pins[i].row), which.push_back(i);
    const auto found = mapfiles::idsInSave(g_host, newest, ids);
    if (!found)
        return; // being written: tried again
    layer.saveRead = newest, layer.saveWritten = written;
    const std::lock_guard lock(g_lock);
    for (std::size_t n = 0; n < which.size(); ++n)
        layer.pins[which[n]].state = (*found)[n] ? xm::ManifestWorldMap::kThere : xm::ManifestWorldMap::kGone;
}

// A database's pins' states, asked of the game by name, some at each call (the holder's thread): all of them first, then
// again from the start, as the player takes things.
void askStates(const xm::unreal::Reader& ue, Layer& layer)
{
    constexpr std::size_t kPerCall = 200;
    const xm::ManifestWorldMap& line = layer.line;
    const std::uintptr_t object = liveObject(ue, line.pinsClass);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), line.pinsStateFunction) : 0;
    const auto returned = ue.returnField(function);
    if (!returned || returned->size < 1) {
        static bool said = false;
        if (object && !std::exchange(said, true))
            xm::modules::say(std::format("map: no {}.{} giving a state", line.pinsClass, line.pinsStateFunction));
        return;
    }
    std::vector<std::size_t> asked; // the pins are changed by this thread only: read here without the lock
    std::vector<std::vector<std::string>> arguments;
    for (std::size_t n = 0; n < std::min(kPerCall, layer.pins.size()); ++n) {
        layer.statesTurn = (layer.statesTurn + 1) % layer.pins.size();
        if (!ascii(layer.pins[layer.statesTurn].row))
            continue;
        asked.push_back(layer.statesTurn);
        arguments.push_back({"text:" + layer.pins[layer.statesTurn].row});
    }
    const auto blocks = asked.empty() ? std::nullopt : callBatch(ue, object, function, arguments);
    if (!blocks)
        return; // a load under way: asked again at the next turn
    const std::lock_guard lock(g_lock);
    for (std::size_t i = 0; i < asked.size(); ++i)
        layer.pins[asked[i]].state = (*blocks)[i][static_cast<std::size_t>(returned->offset)];
}

// The pins written in the manifest (map pins inline): its map place ... type= lines, each of its type's kind, placed on
// the layer's picture (the holder's thread). A pin with an id keeps it as its row: its state read in the saves (readPackedSaves).
void readInlinePins(const xm::unreal::Reader& ue, Layer& layer, std::size_t index)
{
    const xm::ManifestWorldMap& line = layer.line;
    std::vector<Layer::Pin> pins;
    for (const xm::ManifestWorldMap::Spot& spot : line.spots) {
        const auto kind = line.kindOf(spot.type);
        if (kind == line.pinKinds.end()) // a travel place (no type): readPlaces'
            continue;
        pins.push_back({.at = spot.at, .kind = g_pinKindsFrom[index] + static_cast<std::size_t>(kind - line.pinKinds.begin()),
                        .row = spot.id, .name = spot.label});
    }
    if (const auto placed = placePins(ue, layer, std::move(pins)))
        xm::modules::say(std::format("map: {} pins from the manifest", *placed));
}

// The pins of the layer's table, those of a mappin line's types, placed on its picture (the holder's thread).
void readPins(const xm::unreal::Reader& ue, Layer& layer, std::size_t index)
{
    const xm::ManifestWorldMap& line = layer.line;
    if (line.pinsDatabase() || line.pinsInline()) {
        layer.pinsRead = true;
        (line.pinsDatabase() ? readDatabase : readInlinePins)(ue, layer, index);
        return;
    }
    const std::uintptr_t table = objects::loadAsset(ue, *g_host, line.pinsTable, false);
    if (objects::comesLater(table, layer.pinsPasses))
        return;
    layer.pinsRead = true;
    const std::uintptr_t rowStruct = objects::rowStructOf(ue, *g_host, table);
    const auto place = rowStruct ? objects::fieldOf(ue, rowStruct, line.pinsPlace) : std::nullopt;
    const auto type = rowStruct ? objects::fieldOf(ue, rowStruct, line.pinsType) : std::nullopt;
    if (!place || !type || type->size != 1) {
        xm::modules::say("map: no " + line.pinsPlace + " and one-byte " + line.pinsType + " in the rows of " + line.pinsTable);
        return;
    }
    std::vector<Layer::Pin> pins;
    for (const objects::TableRow& row : objects::tableRows(ue, *g_host, table)) {
        std::uint8_t value = 0;
        if (!g_host->read(row.row + type->offset, &value, 1))
            continue;
        const auto kind = line.kindOf(value);
        const auto at = kind != line.pinKinds.end() ? placeIn(row.row, *place) : std::nullopt;
        if (at)
            pins.push_back({.at = *at, .kind = g_pinKindsFrom[index] + static_cast<std::size_t>(kind - line.pinKinds.begin())});
    }
    if (const auto placed = placePins(ue, layer, std::move(pins)))
        xm::modules::say(std::format("map: {} pins from {}", *placed, line.pinsTable));
}

// The pins' states, asked again every few seconds (the holder's thread): the game's own pins (its TMap), each one's
// place and state through the library's functions; a table's pin takes the state of the game's at its place.
void askPinStates(const xm::unreal::Reader& ue, Layer& layer)
{
    constexpr auto kAskAgain = std::chrono::seconds(10);
    constexpr double kSamePlaceCm = 1;     // the game's pin and the table's row: the same place, read from the same data
    constexpr std::size_t kMostPins = 4096; // more: the map misread
    const auto now = std::chrono::steady_clock::now();
    if (now - layer.pinsAskedAt < kAskAgain)
        return;
    layer.pinsAskedAt = now;
    const xm::ManifestWorldMap& line = layer.line;
    const std::uintptr_t system = liveObject(ue, line.pinsClass);
    if (system != layer.pinsSystem)
        layer.pinPlaces.clear(), layer.pinsSystem = system;
    std::map<std::uint64_t, std::array<double, 3>>& placeOf = layer.pinPlaces;
    const std::uintptr_t library = objects::defaultOf(ue, *g_host, ue.findClass(line.pinsLibrary));
    const std::uintptr_t placeFunction = library ? calls::findFunction(ue, ue.classOf(library), line.pinsPlaceFunction) : 0;
    const std::uintptr_t stateFunction = library ? calls::findFunction(ue, ue.classOf(library), line.pinsStateFunction) : 0;
    const auto placeField = ue.returnField(placeFunction), stateField = ue.returnField(stateFunction);
    const std::int32_t placeSize = placeField ? placeField->size : 0;
    if (!system || !placeField || !stateField || (placeSize != kVectorDoubles && placeSize != kVectorFloats) || stateField->size < 1) {
        static bool said = false;
        if (system && !std::exchange(said, true))
            xm::modules::say("map: no " + line.pinsPlaceFunction + " returning a vector or " + line.pinsStateFunction + " returning in " +
                                 line.pinsLibrary);
        return;
    }
    std::vector<std::uint64_t> ids;
    for (const std::uintptr_t element : objects::mapElements(*g_host, system + line.pinsMap, line.pinsStride)) {
        std::uint64_t id = 0;
        if (ids.size() < kMostPins && g_host->read(element, &id, 8) && id)
            ids.push_back(id);
    }
    // Each id through a library function taking the system and the id: the bytes of its return value, or none.
    const auto ask = [&](std::uintptr_t function, const xm::unreal::Field& returned, const std::vector<std::uint64_t>& asked) {
        std::vector<std::vector<std::string>> arguments;
        for (const std::uint64_t id : asked)
            arguments.push_back({hexOf(static_cast<std::uint64_t>(system)), hexOf(id)});
        auto blocks = callBatch(ue, library, function, arguments).value_or(std::vector<std::vector<std::uint8_t>>{});
        for (auto& block : blocks)
            block = std::vector<std::uint8_t>(block.begin() + returned.offset, block.begin() + returned.offset + returned.size);
        return blocks;
    };
    std::vector<std::uint64_t> unplaced;
    for (const std::uint64_t id : ids)
        if (!placeOf.contains(id))
            unplaced.push_back(id);
    const auto places = ask(placeFunction, *placeField, unplaced);
    for (std::size_t i = 0; i < places.size(); ++i)
        placeOf[unplaced[i]] = vectorIn(places[i].data(), placeSize);
    const auto states = ask(stateFunction, *stateField, ids); // its first byte: an enum's value
    if (states.size() != ids.size())
        return;
    const std::lock_guard lock(g_lock);
    for (Layer::Pin& pin : layer.pins)
        pin.state = -1;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto at = placeOf.find(ids[i]);
        if (at == placeOf.end())
            continue;
        for (Layer::Pin& pin : layer.pins)
            if (std::abs(pin.at[0] - at->second[0]) < kSamePlaceCm && std::abs(pin.at[1] - at->second[1]) < kSamePlaceCm &&
                std::abs(pin.at[2] - at->second[2]) < kSamePlaceCm)
                pin.state = states[i][0];
    }
}

// ---- The things of the overlay's +map lines met around the character, remembered by layer and kept in the player's
// store: the map shows them, used up or not (their kind's progress), as the character goes.

// Whether an actor was made while playing (a body's loot bag): its name's number near the top of an int's range
// ("BP_LootBagContainer_C_2147479090"), another each session; a placed one keeps its own ("..._UAID_..._1785865722" or
// a small number). Never remembered: it would come back under another name, the old one a phantom.
bool spawned(const std::string& id)
{
    constexpr std::uint64_t kSpawnedFrom = 2'000'000'000;
    const std::size_t underscore = id.rfind('_');
    std::uint64_t number = 0;
    const char* const last = id.data() + id.size();
    // A placed actor's UAID ends in a number of its own, which may reach that range too.
    return !id.contains("_UAID_") && underscore != std::string::npos && std::from_chars(id.data() + underscore + 1, last, number).ptr == last &&
           number >= kSpawnedFrom;
}

// The things saved; read once at start. Their layer and line by label: another manifest's leave the unknown out.
void loadThings()
{
    for (const std::string& line : xm::modules::storedLines(g_host, kThingsFile)) {
        const std::vector<std::string> fields = xm::partsOf(line, '\t');
        if (fields.size() != kThingFields)
            continue;
        const auto layer = std::ranges::find_if(g_layers, [&](const Layer& each) { return each.line.label == fields[0]; });
        const auto mark = std::ranges::find(g_marks, fields[2], &xm::ManifestDetect::label);
        if (layer == g_layers.end() || mark == g_marks.end() || spawned(fields[1]))
            continue; // a spawned one saved by an older version: left out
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

// Whether a +map line's things get used up: it says how (a state, what is held). Else they stay (a merchant met, gone
// elsewhere for a while), and count no progress.
bool usedUpSometimes(const xm::ManifestDetect& mark)
{
    return (mark.held && xm::numberedText(mark.titlePath)) || std::ranges::any_of(mark.conditions, [](const auto& c) { return c.name.empty() && c.tag.empty() && !c.own; });
}

// The layer's things seen this session, near the character and not in `now` (the last pass's) for long enough: picked up.
// `unplaced`: the pass could place none, and says nothing of them. Under g_lock.
void markGone(Layer& layer, const std::set<std::string>& now, const std::array<double, 3>& here, unsigned walks, bool unplaced)
{
    constexpr double kGoneCm = 2000;   // nearer than this, a thing gone is not one only left behind
    // Walks begun after the first miss: one whole walk since weighed every live object again (a load or a save reloaded
    // makes new objects, met only as the walk reaches them).
    constexpr unsigned kGoneWalks = 2;
    for (auto& [id, known] : layer.things) {
        if (!usedUpSometimes(g_marks[known.line]))
            continue;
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
}

// The overlay's last pass on the layer the character is on: each thing remembered (its place on the picture), used up
// as the game says; one seen this session, near the character and gone from the game while the overlay walked the whole
// object table again, picked up (an item the game destroys). The holder's thread.
void rememberThings(const xm::unreal::Reader& ue, std::size_t index, const std::array<double, 3>& here)
{
    constexpr double kMovedCm = 100; // first met this session farther than this from its saved place: saved again
    static unsigned long long used = 0; // the pass taken last
    unsigned long long when = 0;
    unsigned walks = 0;
    const std::vector<unrealoverlay::Thing> seen = unrealoverlay::things(when, walks);
    if (when == 0 || when == used)
        return;
    used = when;
    Layer& layer = g_layers[index];
    std::vector<std::array<double, 3>> spots;
    for (const unrealoverlay::Thing& thing : seen)
        spots.push_back(thing.at);
    const std::vector<std::optional<mappage::Point>> points = spots.empty() ? std::vector<std::optional<mappage::Point>>{} : mapPoints(ue, layer.line, spots);
    const std::lock_guard lock(g_lock);
    std::set<std::string> now;
    for (std::size_t i = 0; i < seen.size() && i < points.size(); ++i) {
        const unrealoverlay::Thing& thing = seen[i];
        if (!points[i] || !shows(layer.line, *points[i], thing.at[2]) || thing.line >= g_thingKinds.size() || !g_thingKinds[thing.line] || spawned(thing.id))
            continue; // not on this layer's picture, or made while playing
        now.insert(thing.id);
        auto [kept, made] = layer.things.try_emplace(thing.id);
        Layer::Thing& known = kept->second;
        const bool moved = !known.seenNow && std::hypot(known.at[0] - thing.at[0], known.at[1] - thing.at[1], known.at[2] - thing.at[2]) > kMovedCm;
        g_thingsChanged = g_thingsChanged || made || moved || known.usedUp != thing.usedUp || known.title != mappage::oneLine(thing.title);
        const int region = made || moved ? -1 : known.region; // asked once a session, at the right place
        known = {thing.line, thing.at, *points[i], mappage::oneLine(thing.title), thing.usedUp, true, thing.definition, std::nullopt, region};
    }
    // The projection failing (a load under way) places none: nothing says a thing is gone then.
    const bool unplaced = !points.empty() && std::ranges::none_of(points, [](const auto& point) { return point.has_value(); });
    markGone(layer, now, here, walks, unplaced);
    static unsigned long long savedAt = 0;
    constexpr unsigned long long kSaveEveryMs = 10000;
    if (when - savedAt >= kSaveEveryMs) {
        savedAt = when;
        saveThings();
    }
}

// Whether two layers show the same world, both placed by their axes (a building's floors, the land around it, the maps of
// the level shown): a move and the route go from one to the other. The game's projections: each its own. Under g_lock.
bool sameWorld(const Layer& a, const Layer& b)
{
    const auto here = [](const Layer& layer) { return layer.line.projectClass.empty() && (layer.line.world.empty() || layer.line.ofWorld(g_world)); };
    return &a == &b || (here(a) && here(b));
}

// A layer's name as the page shows it: several maps the game calls the same (a cave's depths) are told apart by their order.
// Under g_lock.
std::string layerName(std::size_t index)
{
    const std::string& name = g_layers[index].name;
    const auto alike = std::ranges::count(g_layers.begin(), g_layers.begin() + static_cast<std::ptrdiff_t>(index), name, &Layer::name);
    return name.empty() || alike == 0 ? name : std::format("{} ({})", name, alike + 1);
}

// A thing met and a pin of the game's as the page shows them, their region aside. Under g_lock.
mappage::Place placeOf(const Layer::Thing& thing)
{
    mappage::Place place{thing.point, thing.at[0], thing.at[1], thing.at[2], true,
                         thing.title.empty() ? g_marks[thing.line].label : thing.title, *g_thingKinds[thing.line]};
    place.taken = thing.usedUp;
    if (thing.definition)
        place.picture = std::format("{:x}", thing.definition);
    return place;
}

// Taken once done, uncovered once the game shows it (its region's visit aside).
mappage::Place placeOf(const Layer::Pin& pin, const xm::ManifestWorldMap& line, const xm::ManifestWorldMap::PinKind& kind)
{
    mappage::Place place{pin.point, pin.at[0], pin.at[1], pin.at[2], true, pin.name.empty() ? kind.label : pin.name, pin.kind};
    const bool hasState = line.pinsHaveState() && !kind.stateless;
    place.taken = hasState && pin.state == line.pinsDone;
    place.uncovered = !hasState || std::ranges::contains(line.pinsKnown, pin.state);
    return place;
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
        // A region's name by its number; the layer's own for none, or not known yet.
        const std::string layerRegion = layer.name.empty() ? std::string(xm::tr(layer.line.label.c_str())) : layer.name;
        const auto regionName = [&](int number) {
            return number > 0 && static_cast<std::size_t>(number) < layer.regionNames.size() && !layer.regionNames[number].empty()
                       ? layer.regionNames[number] : layerRegion;
        };
        // Uncovered unless its region is known and not visited yet (no region, or not asked: shown).
        const auto uncovered = [&](int number) {
            return number <= 0 || static_cast<std::size_t>(number) >= layer.regionVisited.size() || layer.regionVisited[number];
        };
        now.places.push_back(layer.places);
        for (std::size_t p = 0; p < now.places.back().size(); ++p) {
            const int number = p < layer.placeRegions.size() ? layer.placeRegions[p] : -1;
            now.places.back()[p].region = regionName(number);
            now.places.back()[p].uncovered = uncovered(number);
        }
        for (const auto& [id, thing] : layer.things) {
            mappage::Place place = placeOf(thing);
            place.region = regionName(thing.region);
            place.uncovered = uncovered(thing.region);
            now.places.back().push_back(std::move(place));
        }
        for (const Layer::Pin& pin : layer.pins) {
            mappage::Place place = placeOf(pin, layer.line, layer.line.pinKinds[pin.kind - g_pinKindsFrom[i]]);
            place.region = regionName(pin.region);
            now.places.back().push_back(std::move(place));
        }
        now.layerNames.push_back(layerName(i));
        for (mappage::Place& place : now.places.back())
            place.name = xm::tr(place.name.c_str()); // the language chosen now: the player may change it
    }
    for (std::size_t i = 0; i < g_layers.size(); ++i) {
        const Layer& layer = g_layers[i];
        const bool same = now.playerLayer && sameWorld(g_layers[*now.playerLayer], layer);
        // The game's own travel to a number loads its level; not from the title screen, without a save.
        const bool travels = !layer.line.travelFunction.empty() && !xm::modules::g_titleShown;
        now.reached.push_back(same || travels);
        now.playerDirect = now.playerDirect || travels;
        if (travels && !same) // but what lies there is moved to within its level only
            for (std::size_t p = layer.places.size(); p < now.places[i].size(); ++p)
                now.places[i][p].direct = false;
    }
    return now;
}

// The kinds of places: the travel points, one per +map line (its label, its icon, the overlay's colour for it), then the
// pins' of each layer (g_thingKinds and g_pinKindsFrom say where each stands).
std::vector<mappage::Kind> kindsOf(const std::vector<xm::ManifestWorldMap>& lines, const std::vector<xm::ManifestDetect>& marks)
{
    std::vector<mappage::Kind> kinds = {mappage::travelKind()};
    g_thingKinds.assign(marks.size(), std::nullopt);
    for (std::size_t l = 0; l < marks.size(); ++l)
        if (marks[l].onMap) {
            g_thingKinds[l] = kinds.size();
            // What stays in a family of its own: among the things to find, theirs would no longer count its progress.
            const bool progress = usedUpSometimes(marks[l]);
            kinds.push_back({marks[l].label, screen::lineColor(l), false, marks[l].icon, progress ? "" : "Points of interest", progress});
        }
    for (const xm::ManifestWorldMap& line : lines) {
        // A layer showing the same kinds as the one before (a building in the same world): theirs, one line in the filters.
        const auto before = &line == &lines.front() ? nullptr : &line - 1;
        const auto same = [](const xm::ManifestWorldMap::PinKind& a, const xm::ManifestWorldMap::PinKind& b) {
            return a.label == b.label && a.icon == b.icon && a.travelClass.empty() == b.travelClass.empty() && a.stateless == b.stateless;
        };
        if (before && !line.pinKinds.empty() && line.pinsHaveState() == before->pinsHaveState() && std::ranges::equal(line.pinKinds, before->pinKinds, same)) {
            g_pinKindsFrom.push_back(g_pinKindsFrom.back());
            continue;
        }
        g_pinKindsFrom.push_back(kinds.size());
        for (const xm::ManifestWorldMap::PinKind& kind : line.pinKinds)
            if (const bool travel = !kind.travelClass.empty(); travel || !line.pinsHaveState() || kind.stateless) // no progress to count
                kinds.push_back({kind.label, travel ? mappage::travelKind().colour : mappage::kPinColour, travel, kind.icon});
            else
                kinds.push_back({kind.label, mappage::kPinColour, false, kind.icon, "", true});
    }
    return kinds;
}

// Each second, on the holder's thread: what the layers' tables and the game say now, and where the character is.
void followWorld(const xm::unreal::Reader& ue, std::uintptr_t pawn)
{
    const auto place = objects::placeOf(ue, *g_host, pawn);
    const bool set = place && ((*place)[0] != 0 || (*place)[1] != 0 || (*place)[2] != 0); // all 0: the character not placed yet
    {
        const std::lock_guard lock(g_lock); // before the rest, which may take seconds once a save is in
        g_followedPawn = set ? pawn : 0;
        g_followedIndex = set ? objects::indexOf(*g_host, pawn) : -1;
        g_world = ue.nameOf(ue.viewportWorld());
    }
    for (Layer& layer : g_layers) {
        if (!layer.placesRead && hasPlaces(layer.line) && calls::worldSettled(ue))
            readPlaces(ue, layer);
        if (!layer.nameRead && !layer.line.labelTable.empty() && calls::worldSettled(ue))
            readName(ue, layer);
        if (!layer.line.pinsTable.empty() && calls::worldSettled(ue)) {
            if (!layer.pinsRead)
                readPins(ue, layer, static_cast<std::size_t>(&layer - g_layers.data()));
            if (!layer.pinsNamed)
                layer.pinsNamed = namePins(ue, layer, static_cast<std::size_t>(&layer - g_layers.data()));
            if (!layer.line.pinsSaveTable.empty() && set)
                readSavedStates(ue, layer);
            if (!layer.line.pinsSaveFolder.empty() && set)
                readPackedSaves(ue, layer);
            const bool shown = nowMs() - g_tilesShownAt.load() <= kPageShownMs; // only the page shows them: the game's thread spared
            if (layer.line.pinsDatabase() && !layer.line.pinsStateFunction.empty() && set && shown)
                askStates(ue, layer);
            if (!layer.line.pinsDatabase() && !layer.line.pinsInline() && shown) // the game's own pins' states
                askPinStates(ue, layer);
        }
        auto point = set && worldShown(ue, layer.line) ? mapPoints(ue, layer.line, {*place}).front() : std::nullopt;
        if (point && !shows(layer.line, *point, (*place)[2]))
            point.reset(); // out of the building: the next map's
        const std::lock_guard lock(g_lock);
        layer.player = point;
        if (point && !layer.line.floors.empty())
            layer.floor = layer.line.floorAt((*place)[2]);
    }
    if (set && calls::worldSettled(ue))
        for (Layer& layer : g_layers)
            if (layer.line.regionOutlines()) // the menu's own work: for every layer, not only the one the character is on
                askRegions(ue, layer);
    if (set)
        for (std::size_t i = 0; i < g_layers.size(); ++i)
            if (g_layers[i].player) { // the first layer the character is on (snapshot's)
                rememberThings(ue, i, *place);
                if (!g_layers[i].line.regionFunction.empty() && calls::worldSettled(ue))
                    askRegions(ue, g_layers[i]);
                break;
            }
}

// What the page asks of the layers.
mappage::Source sourceOf(std::vector<mappage::Kind> kinds)
{
    mappage::Source source;
    for (const Layer& layer : g_layers)
        source.layers.push_back({.label = layer.line.label, .levels = {{1, 0, 0}}, .tileWidth = layer.line.tile, .tileHeight = layer.line.tile,
                                 .zoom = partOfWorld(layer.line) ? kPartWidth / (layer.line.columns * layer.line.tile) : 0});
    source.tile = tile;
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t layer) {
        const xm::ManifestWorldMap& line = g_layers[layer].line;
        return mappage::Point{line.columns * line.tile / 2.0, line.rows * line.tile / 2.0};
    };
    source.snapshot = snapshot;
    source.go = go;
    // The route's guidance: a place of the world the character is in, in the overlay's metres (the world's own frame).
    source.guide = [](std::size_t index, const mappage::Place& place) -> std::optional<std::array<double, 3>> {
        const std::lock_guard lock(g_lock);
        const auto here = std::ranges::find_if(g_layers, [](const Layer& layer) { return layer.player.has_value(); });
        if (here == g_layers.end() || index >= g_layers.size() || !sameWorld(*here, g_layers[index]))
            return std::nullopt; // another map than the character's
        return objects::metres(std::array{place.x, place.y, place.z});
    };
    source.kinds = std::move(kinds);
    source.uncovers = std::ranges::any_of(g_layers, [](const Layer& layer) {
        return !layer.line.regionVisited.empty() || (layer.line.pinsDatabase() && layer.line.pinsHaveState());
    });
    if (g_picture)
        source.picture = [](const std::string& key) -> void* {
            std::uintptr_t definition = 0;
            std::from_chars(key.data(), key.data() + key.size(), definition, 16);
            return definition ? g_picture(definition) : nullptr;
        };
    return source;
}

} // namespace

void start(const PwHost* host, PwPage* root, xm::unreal::Holder& holder, const std::vector<xm::ManifestWorldMap>& lines,
           const std::vector<xm::ManifestDetect>& marks, std::function<void*(std::uintptr_t definition)> picture)
{
    if (lines.empty())
        return;
    g_holder = &holder;
    g_marks = marks;
    g_picture = std::move(picture);
    for (const xm::ManifestWorldMap& line : lines) {
        g_layers.push_back({line, std::vector<Tile>(static_cast<std::size_t>(line.columns) * line.rows * std::max<std::size_t>(1, line.floors.size()))});
        g_files.emplace_back();
        if (line.path.starts_with(xm::ManifestWorldMap::kChunk)) // a loader, and its thread, for each such map
            g_files.back().emplace(host, "unreal-map", line.tile, line.tile,
                                   [line](std::size_t, std::size_t, std::uint32_t x, std::uint32_t y, std::uint32_t) {
                                       return mapfiles::tile(g_host, line, static_cast<int>(x), line.rows - 1 - static_cast<int>(y));
                                   });
    }
    std::vector<mappage::Kind> kinds = kindsOf(lines, marks);
    loadThings();
    followTiles(holder);
    followCharacter(holder);
    objects::everySecond(holder, followWorld);
    mappage::add(host, root, "Map", sourceOf(std::move(kinds))); // never a lone map's own label: the tabs are ordered by title
}

} // namespace worldmap
