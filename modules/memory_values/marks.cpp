#include "marks.hpp"

#include "game.hpp"
#include "core/i18n.hpp"
#include "../common/overlay.hpp"

#include <pausewand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <unordered_map>
#include <thread>
#include <vector>

namespace marks {
namespace {

using namespace game;

constexpr auto kViewEvery = std::chrono::milliseconds(8); // the view read again: about once a frame
constexpr std::uint64_t kMostCharacters = 4096;           // a longer list is no list: a wrong place
constexpr std::size_t kAxes = 3;

// A point of the game's axes in the page's (z up, right-handed): with +yup, y and z swapped (the game's y up, its axes
// left-handed: swapping two turns them right-handed).
void toPage(const float* game, double* page)
{
    const bool yUp = g_manifest->camera->yUp;
    page[0] = game[0];
    page[1] = yUp ? game[2] : game[1];
    page[2] = yUp ? game[1] : game[2];
}

// The camera as the game keeps it: its matrix (right, up, forward, place: four rows of four floats) and vertical field
// of view in radians.
struct GameCamera {
    static constexpr std::size_t kFloats = 16, kUpRow = 4, kForwardRow = 8, kPlaceRow = 12; // the rows, in floats
    float matrix[kFloats] = {};
    float fov = 0;
};

// The camera now; none when it cannot be read or is no camera (a loading screen).
std::optional<GameCamera> readCamera()
{
    const xm::memory::Camera& line = *g_manifest->camera;
    const auto at = addressOf(line.place);
    GameCamera camera;
    if (!at || !readBytes(*at + line.matrix, camera.matrix, sizeof(camera.matrix)) || !readBytes(*at + line.fov, &camera.fov, sizeof(camera.fov)) ||
        !std::ranges::all_of(camera.matrix, [](float value) { return std::isfinite(value); }) || !(camera.fov > 0) || !std::isfinite(camera.fov))
        return std::nullopt;
    return camera;
}

std::optional<overlay::View> view(std::string& error)
{
    // A plain memory read: paced here, else the view's thread spins.
    std::this_thread::sleep_for(kViewEvery);
    const auto camera = readCamera();
    if (!camera) {
        error = "camera line: the game's camera could not be read";
        return std::nullopt;
    }
    overlay::View out{};
    toPage(camera->matrix + GameCamera::kPlaceRow, out.place);
    toPage(camera->matrix + GameCamera::kForwardRow, out.ahead);
    toPage(camera->matrix + GameCamera::kUpRow, out.up);
    out.fov = camera->fov;
    return out;
}

// ---- The characters line's list: each entry a character's pointer first, then what the hops reach from it.

struct Entries {
    std::uintptr_t begin = 0, end = 0;
};

// The list's entries now; none when it cannot be read or is no list.
std::optional<Entries> entries()
{
    const xm::memory::Characters& line = *g_manifest->characters;
    const auto list = addressOf(line.list);
    const auto begin = list ? readPointer(*list) : std::nullopt;
    const auto end = list ? readPointer(*list + sizeof(std::uintptr_t)) : std::nullopt;
    if (!begin || !end || *end < *begin || (*end - *begin) / line.entry > kMostCharacters)
        return std::nullopt;
    return Entries{*begin, *end};
}

// Calls `each(entry)` for every entry of the list.
template <typename Each>
void eachEntry(const Entries& list, Each each)
{
    const std::uint32_t size = g_manifest->characters->entry;
    for (std::uintptr_t entry = list.begin; entry + size <= list.end; entry += size)
        each(entry);
}

using Point3 = std::array<float, kAxes>;

// An entry's character's place, in the game's axes; none when unread.
std::optional<Point3> placeOf(std::uintptr_t entry)
{
    const auto at = xm::memory::follow(entry, g_manifest->characters->position, readPointer);
    Point3 place{};
    return at && readBytes(*at, place.data(), sizeof(place)) ? std::optional(place) : std::nullopt;
}

// Where an entry's character's health lies; none without health lines or when unreachable.
std::optional<std::uintptr_t> healthAt(std::uintptr_t entry)
{
    const xm::memory::Characters& line = *g_manifest->characters;
    return line.health.hops.empty() ? std::nullopt : xm::memory::follow(entry, line.health, readPointer);
}

template <typename A, typename B>
double metresBetween(const A& a, const B& b)
{
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

// Whether a character holds every filter's value (byte@ or u16@ in the character itself).
bool kept(std::uintptr_t character, const xm::memory::MarkLine& mark)
{
    return xm::memory::holdsAll(
        mark.filters, 0, [&](std::uint32_t at) { return readAs<std::uint8_t>(character + at); },
        [&](std::uint32_t at) { return readAs<std::uint16_t>(character + at); });
}

// Names by the character's row id, read once each (the overlay's points thread); a category's texts once.
std::mutex g_namesLock;
std::map<std::int32_t, std::string> g_names;       // under g_namesLock
std::optional<Texts> g_nameTexts;                  // under g_namesLock
std::optional<ParamRows> g_nameRows;               // under g_namesLock: the name line's table, once the game has it
std::unordered_map<std::uint64_t, std::uintptr_t> g_rowData; // under g_namesLock: row id to its data

// The name line's table rows and texts, read once each the game has them (under g_namesLock); false until both are.
bool nameSources(const xm::memory::CharacterName& line)
{
    if (!g_nameRows) {
        auto rows = tableRows(line.table);
        if (!rows || rows->empty())
            return false; // the tables not loaded yet: asked again
        for (const auto& [row, data] : *rows)
            g_rowData[row] = data;
        g_nameRows = std::move(rows);
    }
    if (!g_nameTexts) {
        const auto table = addressOf(*g_manifest->messages);
        const auto texts = table ? readPointer(*table) : std::nullopt;
        const auto fmg = texts && *texts ? readPointer(*texts + static_cast<std::uintptr_t>(line.category) * sizeof(std::uintptr_t)) : std::nullopt;
        Texts read = fmg && *fmg ? readTexts(*fmg) : Texts{};
        if (read.empty())
            return false; // the texts not loaded yet: asked again, as the catalog does
        g_nameTexts = std::move(read);
    }
    return true;
}

// A character's name (characters line's name=), "" when it has none (the game names its bosses and people, not every
// foe) or it cannot be read yet.
std::string nameOf(std::uintptr_t character)
{
    const auto& line = g_manifest->characters->name;
    const auto id = line ? readAs<std::int32_t>(character + line->at) : std::nullopt;
    if (!id)
        return {};
    std::lock_guard lock(g_namesLock);
    if (const auto known = g_names.find(*id); known != g_names.end())
        return known->second;
    if (!nameSources(*line))
        return {};
    std::string name;
    if (const auto data = g_rowData.find(static_cast<std::uint64_t>(*id)); data != g_rowData.end())
        if (const auto text = readAs<std::int32_t>(data->second + line->rowAt); text && *text > 0)
            if (const auto found = g_nameTexts->find(*text); found != g_nameTexts->end() && !xm::memory::unnamed(found->second))
                name = utf8(found->second);
    g_names[*id] = name;
    return name;
}

// A character's health bar (its health over its most, 0 to 1); none without health lines or when unread.
std::optional<float> healthOf(std::uintptr_t entry)
{
    const auto health = healthAt(entry);
    const auto most = health ? xm::memory::follow(entry, g_manifest->characters->most, readPointer) : std::nullopt;
    std::int32_t now = 0, full = 0;
    if (!most || !readBytes(*health, &now, sizeof(now)) || !readBytes(*most, &full, sizeof(full)) || full <= 0)
        return std::nullopt;
    return std::clamp(static_cast<float>(now) / static_cast<float>(full), 0.0f, 1.0f);
}

// ---- The assets line's objects (asset marks): every map's objects whose name an asset mark asks for, read again every
// kAssetsEvery (maps load and unload as the character goes); placed in the character's frame at each view.

constexpr auto kAssetsEvery = std::chrono::seconds(2);
constexpr std::size_t kMostMaps = 1024;          // more nodes is no tree of maps: a wrong place
constexpr std::uint64_t kMostObjects = 1 << 16;  // a longer list is no map's objects
constexpr std::size_t kNameChars = 32;           // an object's name read up to there (a prefix is shorter)
// An MSVC std::map's node: its children, a byte saying the head node, then its key (a map's int) and value (a pointer).
constexpr std::uint32_t kNodeLeft = 0, kNodeParent = 8, kNodeRight = 0x10, kNodeIsHead = 0x19, kNodeKey = 0x20, kNodeValue = 0x28;
// The area line's int with tiles: the map, the tile's column and row, a part (0: the tile itself).
constexpr unsigned kMapShift = 24, kColumnShift = 16, kRowShift = 8, kByteMask = 0xFF;

struct Asset {
    std::uint32_t map = 0; // the area int of the map holding it
    Point3 local{};        // in that map's frame
    std::uintptr_t id = 0;
};
std::mutex g_assetsLock;
std::vector<std::vector<Asset>> g_assets;           // under g_assetsLock: by mark line (empty for a characters' mark)
std::chrono::steady_clock::time_point g_assetsRead; // under g_assetsLock

// An object's name, read as ASCII from its UTF-16 (the names are plain); "" when unread.
std::string nameAt(std::uintptr_t at)
{
    std::array<char16_t, kNameChars> wide{};
    if (!readBytes(at, wide.data(), sizeof(wide)))
        return {};
    std::string name;
    for (const char16_t c : wide) {
        if (c == 0)
            break;
        name += static_cast<char>(c);
    }
    return name;
}

// One map's objects, each one an asset mark asks for added to its line's list.
void readMapObjects(std::uint32_t map, std::uintptr_t value, std::vector<std::vector<Asset>>& out)
{
    const xm::memory::Assets& line = *g_manifest->assets;
    const auto begin = readPointer(value + line.list), end = readPointer(value + line.list + sizeof(std::uintptr_t));
    if (!begin || !end || *end < *begin || (*end - *begin) / sizeof(std::uintptr_t) > kMostObjects)
        return;
    for (std::uintptr_t at = *begin; at < *end; at += sizeof(std::uintptr_t)) {
        const auto object = readPointer(at);
        const auto part = object && *object ? readPointer(*object + line.part) : std::nullopt;
        const auto text = part && *part ? readPointer(*part) : std::nullopt;
        const std::string name = text && *text ? nameAt(*text) : std::string{};
        if (name.empty())
            continue;
        for (std::size_t i = 0; i < g_manifest->marks.size(); ++i) {
            const auto& prefixes = g_manifest->marks[i].assets;
            if (std::ranges::none_of(prefixes, [&](const std::string& prefix) { return name.starts_with(prefix); }))
                continue;
            Asset asset{map, {}, *object};
            if (readBytes(*part + line.position, asset.local.data(), sizeof(asset.local)))
                out[i].push_back(asset);
        }
    }
}

// Every map of the tree walked (an MSVC std::map: from its head node, the head marking each end).
std::vector<std::vector<Asset>> readAssets()
{
    std::vector<std::vector<Asset>> out(g_manifest->marks.size());
    const auto tree = addressOf(g_manifest->assets->tree);
    const auto head = tree ? readPointer(*tree) : std::nullopt;
    const auto root = head && *head ? readPointer(*head + kNodeParent) : std::nullopt;
    if (!root)
        return out;
    std::vector<std::uintptr_t> pending{*root};
    for (std::size_t seen = 0; !pending.empty() && seen < kMostMaps; ++seen) {
        const std::uintptr_t node = pending.back();
        pending.pop_back();
        const auto isHead = node ? readAs<std::uint8_t>(node + kNodeIsHead) : std::nullopt;
        if (!isHead || *isHead != 0)
            continue;
        const auto map = readAs<std::uint32_t>(node + kNodeKey);
        const auto value = readPointer(node + kNodeValue);
        if (map && value && *value)
            readMapObjects(*map, *value, out);
        for (const std::uint32_t child : {kNodeLeft, kNodeRight})
            if (const auto next = readPointer(node + child); next && *next)
                pending.push_back(*next);
    }
    return out;
}

// A map's frame turned into the area's (the tile's corner added); none when it is another map, or a part of a tile
// (a coarser one) other than the character's own map.
std::optional<Point3> inArea(std::uint32_t map, const Point3& local, std::uint32_t characterMap)
{
    const bool sameMap = (map >> kMapShift) == (characterMap >> kMapShift);
    const bool bothTiles = (map & kByteMask) == 0 && (characterMap & kByteMask) == 0; // part 0: the tile itself
    if (map != characterMap && !(sameMap && bothTiles))
        return std::nullopt;
    const float size = static_cast<float>(g_manifest->tile);
    return Point3{local[0] + static_cast<float>((map >> kColumnShift) & kByteMask) * size, local[1],
                  local[2] + static_cast<float>((map >> kRowShift) & kByteMask) * size};
}

// The asset mark's objects within range, placed in the character's frame: its position plus how far each lies from
// where it stands in the area's frame.
bool assetPoints(std::size_t line, double range, const double* eye, std::vector<overlay::Point>& found, std::string& error)
{
    std::vector<Asset> assets;
    {
        std::lock_guard lock(g_assetsLock);
        if (g_assets.empty() || std::chrono::steady_clock::now() - g_assetsRead > kAssetsEvery) {
            g_assets = readAssets();
            g_assetsRead = std::chrono::steady_clock::now();
        }
        assets = g_assets[line];
    }
    const auto area = valueAt(*g_manifest->area, xm::memory::Kind::Int);
    const auto position = addressOf(*g_manifest->position), located = addressOf(*g_manifest->located);
    Point3 moved{}, here{};
    if (!area || !position || !located || !readBytes(*position, moved.data(), sizeof(moved)) || !readBytes(*located, here.data(), sizeof(here))) {
        error = "assets: where the character stands could not be read";
        return false;
    }
    const Point3 own = *inArea(*area, here, *area); // its own map is always in the area's frame
    for (const Asset& asset : assets) {
        const auto at = inArea(asset.map, asset.local, *area);
        if (!at)
            continue;
        Point3 place{};
        for (std::size_t i = 0; i < kAxes; ++i)
            place[i] = moved[i] + ((*at)[i] - own[i]);
        double page[kAxes];
        toPage(place.data(), page);
        if (metresBetween(page, eye) > range)
            continue;
        overlay::Point point;
        point.x = page[0], point.y = page[1], point.z = page[2];
        point.id = std::format("{:x}", asset.id);
        point.line = line;
        point.bar = -1.0f;
        found.push_back(std::move(point));
    }
    return true;
}

bool points(std::size_t line, double range, int, std::vector<overlay::Point>& found, std::string& error)
{
    const xm::memory::MarkLine& mark = g_manifest->marks[line];
    const auto camera = readCamera();
    if (!camera) {
        error = "camera line: the camera could not be read";
        return false;
    }
    double eye[kAxes];
    toPage(camera->matrix + GameCamera::kPlaceRow, eye);
    if (!mark.assets.empty())
        return assetPoints(line, range, eye, found, error);
    const auto list = entries();
    if (!list) {
        error = "characters line: the list could not be read";
        return false;
    }
    eachEntry(*list, [&](std::uintptr_t entry) {
        const auto character = readPointer(entry);
        const auto place = character && *character && kept(*character, mark) ? placeOf(entry) : std::nullopt;
        if (!place)
            return;
        double page[kAxes];
        toPage(place->data(), page);
        if (metresBetween(page, eye) > range)
            return;
        overlay::Point point;
        point.x = page[0], point.y = page[1], point.z = page[2];
        point.id = std::format("{:x}", *character);
        point.title = nameOf(*character);
        using Named = xm::memory::MarkLine::Named;
        if ((mark.named == Named::Named && point.title.empty()) || (mark.named == Named::Unnamed && !point.title.empty()))
            return; // +named / +unnamed: by the name the game gives it
        point.line = line;
        point.hostile = mark.hostile;
        if (const auto bar = healthOf(entry)) {
            if (mark.hostile && *bar <= 0)
                return; // dead
            point.bar = mark.hostile ? *bar : -1.0f;
        }
        found.push_back(std::move(point));
    });
    return true;
}

constexpr double kKillRange = 40; // metres: Kill nearby enemies (its description says so)

// On the game's thread: the kill line's characters within kKillRange of the player get no health left.
void killNearby()
{
    const auto mark = std::ranges::find(g_manifest->marks, g_manifest->kill, &xm::memory::MarkLine::label);
    const auto player = addressOf(*g_manifest->position);
    const auto list = entries();
    Point3 centre{};
    if (!player || !readBytes(*player, centre.data(), sizeof(centre)) || !list) {
        g_host->notify(xm::tr("Load a save first"));
        return;
    }
    int killed = 0;
    eachEntry(*list, [&](std::uintptr_t entry) {
        const auto character = readPointer(entry);
        const auto place = character && *character && kept(*character, *mark) ? placeOf(entry) : std::nullopt;
        const auto health = place ? healthAt(entry) : std::nullopt;
        std::int32_t now = 0;
        if (!health || !readBytes(*health, &now, sizeof(now)) || now <= 0 || metresBetween(*place, centre) > kKillRange)
            return;
        const std::int32_t none = 0;
        if (writeBytes(*health, &none, sizeof(none)))
            ++killed;
    });
    say(std::format("kill: {} characters of {} within {} m", killed, mark->label, kKillRange));
    g_host->notify(xm::trf("Characters killed nearby: {}", killed).c_str());
}

} // namespace

void addKill(const PwHost* host, PwPage* page)
{
    host->action(page, "Kill nearby enemies", [](void*) { onGameThread(killNearby); }, nullptr);
    host->describe(page, xm::tr("Every enemy within 40 m dies, through the game's own death."));
}

void start(const PwHost* host, std::function<bool()> ready)
{
    overlay::Source source;
    for (const xm::memory::MarkLine& mark : g_manifest->marks)
        source.marks.push_back({mark.label, mark.icon, false});
    source.view = view;
    source.points = points;
    source.ready = std::move(ready);
    source.say = say;
    if (!g_manifest->overlayHides.empty())
        source.hides = [] { // the game's map, its menus: nothing over them
            return std::ranges::any_of(g_manifest->overlayHides, [](const xm::memory::Manifest::OverlayHide& line) {
                const auto byte = valueAt(line.place, xm::memory::Kind::Byte);
                return byte && (*byte >> line.bit & 1u) != 0;
            });
        };
    overlay::start(host, std::move(source));
}

} // namespace marks
