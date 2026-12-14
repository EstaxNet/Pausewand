// The Map tab of a CryEngine game: each layer's tiles read from the game's pak (split DDS: the header in the .dds, the
// full level in the highest .dds.<k>), decoded on the map's own thread and handed to the menu as pixels; the level's
// fast travel points read once from its level file and named through the labels table and the game's texts; the
// character's place read on the map's thread a few times a second.

#include "world_map.hpp"

#include "cry/manifest.hpp"
#include "cry/pak.hpp"
#include "core/i18n.hpp"
#include "../common/executable_path.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"

#include <pausewand.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace worldmap {
namespace {

using xm::modules::besideExecutable;

using Line = xm::cry::WorldMap;

constexpr auto kCharacterEvery = std::chrono::milliseconds(250);
constexpr int kMostSplit = 9;                         // a split DDS's parts .dds.1 to .dds.9
constexpr double kAboveGround = 0.5;                  // a teleport lands this high over the point (metres)

const PwHost* g_host = nullptr;
Character g_character;
const std::vector<Line>* g_lines = nullptr; // the manifest's, alive as long as the game

// Shared between the render thread and the map's thread, under g_lock.
std::mutex g_lock;
std::vector<std::vector<mappage::Place>> g_places;                   // by layer
std::optional<std::pair<std::size_t, mappage::Point>> g_player;      // its layer and point
bool g_started = false;

mappage::Point pointOf(const Line& line, double x, double y)
{
    const auto& a = line.affine;
    return {a[0] * x + a[1] * y + a[2], a[3] * x + a[4] * y + a[5]};
}

// ---- The map's thread.

// A tile's RGBA pixels, `tile` square: the split DDS's header and its level that size (a larger texture's smaller
// level: the parts halve from the highest down); empty when absent, smaller, or not decoded.
std::vector<std::uint8_t> readTile(const xm::cry::Pak& pak, const Line& line, int number)
{
    std::string path = line.tiles;
    path.replace(path.find("{n}"), 3, std::to_string(number));
    const auto header = pak.read(path);
    constexpr std::size_t kHeader = 128, kFourCcAt = 84, kHeightAt = 12, kWidthAt = 16;
    if (!header || header->size() < kHeader)
        return {};
    std::uint32_t height = 0, width = 0;
    std::memcpy(&height, header->data() + kHeightAt, 4);
    std::memcpy(&width, header->data() + kWidthAt, 4);
    const std::string_view fourCc(header->data() + kFourCcAt, 4);
    std::string error;
    int w = 0, h = 0;
    int highest = 0;
    for (int part = kMostSplit; part >= 1 && !highest; --part)
        if (pak.read(path + "." + std::to_string(part)))
            highest = part;
    for (int part = highest; part >= 1; --part) {
        const int shift = highest - part; // each part down halves the size
        if (static_cast<int>(width >> shift) != line.tile || static_cast<int>(height >> shift) != line.tile)
            continue;
        const auto level = pak.read(path + "." + std::to_string(part));
        const auto kind = fourCc == "DXT1" ? xm::cry::PixelKind::Bc1 : fourCc == "DXT5" ? xm::cry::PixelKind::Bc3 : xm::cry::PixelKind::Bc7;
        return level ? xm::cry::decodePixels(kind, *level, line.tile, line.tile, error) : std::vector<std::uint8_t>{};
    }
    if (highest)
        return {}; // split, but no level of that size
    auto rgba = xm::cry::decodeDds(*header, w, h, error); // not split: the whole texture in the .dds
    return w == line.tile && h == line.tile ? rgba : std::vector<std::uint8_t>{};
}

// The value of attribute `name` in an XML element's text; "" without.
std::string attribute(std::string_view element, std::string_view name)
{
    const std::string key = " " + std::string(name) + "=\"";
    const std::size_t at = element.find(key);
    if (at == std::string_view::npos)
        return {};
    const std::size_t start = at + key.size(), end = element.find('"', start);
    return end == std::string_view::npos ? std::string() : std::string(element.substr(start, end - start));
}

// Each element `<tag ...>` of an XML text, its attributes' text.
template <typename Each>
void elements(std::string_view text, std::string_view tag, Each each)
{
    const std::string open = "<" + std::string(tag) + " ";
    for (std::size_t at = text.find(open); at != std::string_view::npos; at = text.find(open, at + 1)) {
        const std::size_t end = text.find('>', at);
        if (end == std::string_view::npos)
            return;
        each(text.substr(at, end - at));
    }
}

// The game's language name for the menu's ("fr": French), as its texts paks are named.
std::string languageName()
{
    static const std::unordered_map<std::string, std::string> kNames = {
        {"en", "English"}, {"fr", "French"},   {"de", "German"},  {"es", "Spanish"}, {"it", "Italian"},
        {"pl", "Polish"},  {"ru", "Russian"},  {"ja", "Japanese"}, {"ko", "Korean"}, {"zh", "Chineses"}};
    const char* code = g_host->language ? g_host->language() : "en";
    const auto found = kNames.find(code ? code : "en");
    return found != kNames.end() ? found->second : "English";
}

// A layer's places: the POI objects of its level file marked fast travel, named after their location's label in the
// game's texts; a fast travel point's own label where none.
std::vector<mappage::Place> readPlaces(const Line& line)
{
    std::vector<mappage::Place> places;
    if (line.placesPak.empty())
        return places;
    std::string error;
    xm::cry::Pak level, labels, texts;
    if (!level.open(besideExecutable(line.placesPak), error))
        return places;
    const auto objects = level.read(line.placesFile);
    if (!objects)
        return places;
    // Location id -> its label's text key -> its text.
    std::unordered_map<std::string, std::string> keyOf, textOf;
    if (!line.labelsPak.empty() && labels.open(besideExecutable(line.labelsPak), error))
        if (const auto table = labels.read(line.labelsFile))
            elements(*table, "ui_map_label", [&](std::string_view row) { keyOf[attribute(row, "location_id")] = attribute(row, "ui_name"); });
    std::string textsPak = line.textsPak;
    if (const std::size_t at = textsPak.find("{language}"); at != std::string::npos)
        textsPak.replace(at, std::string_view("{language}").size(), languageName());
    if (!textsPak.empty() && texts.open(besideExecutable(textsPak), error))
        if (const auto table = texts.read(line.textsFile)) {
            // <Row><Cell>key</Cell><Cell>English</Cell><Cell>translated</Cell></Row>
            constexpr std::string_view kCell = "<Cell>", kEnd = "</Cell>";
            const std::string_view rows(*table);
            for (std::size_t at = rows.find("<Row>"); at != std::string_view::npos; at = rows.find("<Row>", at + 1)) {
                std::vector<std::string> cells;
                const std::size_t rowEnd = rows.find("</Row>", at);
                for (std::size_t c = rows.find(kCell, at); c != std::string_view::npos && c < rowEnd; c = rows.find(kCell, c + 1)) {
                    const std::size_t end = rows.find(kEnd, c);
                    cells.emplace_back(rows.substr(c + kCell.size(), end - c - kCell.size()));
                }
                constexpr std::size_t kKey = 0, kEnglish = 1, kTranslated = 2;
                if (cells.size() > kTranslated)
                    textOf[cells[kKey]] = cells[kTranslated].empty() ? cells[kEnglish] : cells[kTranslated];
            }
        }
    elements(*objects, "Object", [&](std::string_view object) {
        if (attribute(object, "Type") != "POI" || attribute(object, "IsFastTravel") != "1")
            return;
        double xyz[3] = {};
        const std::string pos = attribute(object, "Pos"); // "x,y,z"
        const char* at = pos.data();
        const char* end = pos.data() + pos.size();
        for (double& value : xyz) {
            const auto [next, failure] = std::from_chars(at, end, value);
            if (failure != std::errc{})
                return;
            at = next < end && *next == ',' ? next + 1 : next;
        }
        const double x = xyz[0], y = xyz[1], z = xyz[2];
        const auto key = keyOf.find(attribute(object, "LocationId"));
        const auto text = key != keyOf.end() ? textOf.find(key->second) : textOf.end();
        const std::string name = text != textOf.end() ? text->second : xm::tr("Fast travel point");
        places.push_back({pointOf(line, x, y), x, y, z + kAboveGround, true, name});
    });
    return places;
}

// The places of every layer, then the character's place read a few times a second.
void run()
{
    std::vector<std::vector<mappage::Place>> places;
    for (const Line& line : *g_lines)
        places.push_back(readPlaces(line));
    {
        const std::lock_guard lock(g_lock);
        g_places = std::move(places);
    }
    for (;; std::this_thread::sleep_for(kCharacterEvery)) {
        const auto where = g_character.here();
        std::optional<std::pair<std::size_t, mappage::Point>> player;
        for (std::size_t i = 0; where && i < g_lines->size(); ++i)
            if ((*g_lines)[i].level == where->level)
                player = std::pair(i, pointOf((*g_lines)[i], where->x, where->y));
        const std::lock_guard lock(g_lock);
        g_player = player;
    }
}

// A tile's pixels for the loader (its thread): from the layer's pak, opened the first time.
std::vector<std::uint8_t> readLayerTile(std::size_t layer, std::uint32_t x, std::uint32_t y)
{
    static std::vector<std::optional<xm::cry::Pak>> paks(g_lines->size()); // the loader's thread only
    const Line& line = (*g_lines)[layer];
    if (!paks[layer]) {
        std::string error;
        xm::cry::Pak pak;
        if (!pak.open(besideExecutable(line.pak), error))
            g_host->log(g_host, ("map: " + line.pak + ": " + error).c_str());
        paks[layer] = std::move(pak);
    }
    const int number = line.first + static_cast<int>((line.rows - 1 - y) * line.columns + x); // the page's rows go up, the tiles' down
    return readTile(*paks[layer], line, number);
}

std::optional<maptiles::Loader> g_loader;

// ---- The page's source: the render thread's.

void* tile(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, bool& pending)
{
    const Line& line = (*g_lines)[layer];
    if (x >= static_cast<std::uint32_t>(line.columns) || y >= static_cast<std::uint32_t>(line.rows))
        return nullptr;
    return g_loader->tile(layer, level, x, y, 0, pending);
}

mappage::Snapshot snapshot()
{
    const std::lock_guard lock(g_lock);
    if (!g_started) {
        g_started = true;
        std::thread(run).detach();
    }
    mappage::Snapshot now;
    now.player.assign(g_lines->size(), std::nullopt);
    if (g_player) {
        now.player[g_player->first] = g_player->second;
        now.playerLayer = g_player->first;
        now.playerDirect = true;
    }
    now.places = g_places;
    now.places.resize(g_lines->size());
    return now;
}

void go(std::size_t layer, const mappage::Place& place)
{
    const Where target{(*g_lines)[layer].level, place.x, place.y, place.z};
    const std::string name = place.name;
    g_character.onWorker([target, name] {
        std::string why;
        mappage::sayGone(name, g_character.go(target, why));
    });
}

} // namespace

void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::cry::WorldMap>& lines)
{
    if (lines.empty())
        return;
    g_host = host;
    g_character = std::move(character);
    g_lines = &lines;
    // Every layer's tiles one size (the first's): the loader's pictures are.
    g_loader.emplace(host, "crymap", lines.front().tile, lines.front().tile,
                     [](std::size_t layer, std::size_t, std::uint32_t x, std::uint32_t y, std::uint32_t) { return readLayerTile(layer, x, y); });
    mappage::Source source;
    for (const Line& line : lines)
        source.layers.push_back({line.label, {{1, 0, 0}}, line.tile, line.tile});
    source.tile = tile;
    source.ready = [](std::size_t) { return true; };
    source.middle = [](std::size_t layer) {
        const Line& line = (*g_lines)[layer];
        return mappage::Point{line.columns * line.tile / 2.0, line.rows * line.tile / 2.0};
    };
    source.snapshot = snapshot;
    source.go = go;
    source.kinds = {{"Travel points", 0xFF7FD8F0, true, "pin"}}; // its places, one kind: a legend line hiding them, drawn as such
    mappage::add(host, root, "Map", std::move(source)); // the layers are the regions, the tab is the map
}

} // namespace worldmap
