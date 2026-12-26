// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Map tab of a CryEngine game: each layer's tiles read from the game's pak (split DDS: the header in the .dds, the
// full level in the highest .dds.<k>), decoded on the map's own thread and handed to the menu as pixels; the level's
// fast travel points, and the places the map pin lines show, read once from its files and named in the game's texts; the
// character's place read on the map's thread a few times a second.

#include "world_map.hpp"

#include "../common/kept_map.hpp"
#include "../common/overlay_rules.hpp"
#include "cry/manifest.hpp"
#include "cry/pak.hpp"
#include "core/i18n.hpp"
#include "../common/executable_path.hpp"
#include "core/lower_case.hpp"
#include "core/text_pieces.hpp"
#include "../common/map_page.hpp"
#include "../common/map_tiles.hpp"
#include "../common/module.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <ranges>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

namespace worldmap {
namespace {

using xm::modules::besideExecutable;

using Line = xm::cry::WorldMap;

constexpr int kMostSplit = 9;                         // a split DDS's parts .dds.1 to .dds.9
constexpr auto kThingsEvery = std::chrono::seconds(10);       // the map states and things lines asked again

using xm::modules::g_host;
using xm::modules::say;
Character g_character;
const std::vector<Line>* g_lines = nullptr; // the manifest's, alive as long as the game
const xm::cry::MapPins* g_pins = nullptr;   // its map pins line, null without one
const std::vector<xm::cry::MapThings>* g_things = nullptr; // its map things lines

mappage::Point pointOf(const Line& line, double x, double y)
{
    const auto& a = line.affine;
    return {a[0] * x + a[1] * y + a[2], a[3] * x + a[4] * y + a[5]};
}

// Where (x, y) of a layer's world is on its map.
mappage::Point pointOn(std::size_t layer, double x, double y)
{
    return pointOf((*g_lines)[layer], x, y);
}

void run();
mappage::KeptMap g_map{run, pointOn}; // the places and the character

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
        {"pl", "Polish"},  {"ru", "Russian"},  {"ja", "Japanese"}, {"ko", "Korean"}, {"zh", "Chineses"},
        {"pt", "Portuguese"}, {"cs", "Czech"}, {"uk", "Ukrainian"}, {"tr", "Turkish"}, {"vi", "Vietnamese"}, {"zh-Hant", "Chineset"}};
    const char* code = g_host->language ? g_host->language() : "en";
    const auto found = kNames.find(code ? code : "en");
    return found != kNames.end() ? found->second : "English";
}

// The pak's files a worldmap option lists ("a.xml,layers/b_*": each name, every file starting as a name ending in *).
std::vector<std::string> filesOf(const xm::cry::Pak& pak, const std::string& list)
{
    std::vector<std::string> files;
    for (const auto part : std::views::split(list, ',')) {
        std::string name(part.begin(), part.end());
        if (!name.ends_with('*')) {
            files.push_back(std::move(name));
            continue;
        }
        name.pop_back();
        std::ranges::move(pak.names(name), std::back_inserter(files));
    }
    return files;
}

// The game's texts of those files, in the menu's language: by key, in lower case.
std::unordered_map<std::string, std::string> readTexts(const Line& line)
{
    std::unordered_map<std::string, std::string> textOf;
    std::string path = line.textsPak, error;
    if (const std::size_t at = path.find("{language}"); at != std::string::npos)
        path.replace(at, std::string_view("{language}").size(), languageName());
    xm::cry::Pak pak;
    if (path.empty() || !pak.open(besideExecutable(path), error))
        return textOf;
    for (const std::string& file : filesOf(pak, line.textsFile)) {
        const auto table = pak.read(file);
        if (!table)
            continue;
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
                textOf.emplace(xm::lowered(cells[kKey]), cells[kTranslated].empty() ? cells[kEnglish] : cells[kTranslated]);
        }
    }
    return textOf;
}

// The table's value `to` by its value `from`, of each element `tag` of a pak's XML file.
std::unordered_map<std::string, std::string> readTable(const std::string& path, const std::string& file, std::string_view tag,
                                                       std::string_view from, std::string_view to)
{
    std::unordered_map<std::string, std::string> found;
    std::string error;
    xm::cry::Pak pak;
    if (!path.empty() && pak.open(besideExecutable(path), error))
        if (const auto table = pak.read(file))
            elements(*table, tag, [&](std::string_view row) { found[xm::xmlAttribute(row, from)] = xm::xmlAttribute(row, to); });
    return found;
}

// A layer's places: the POI objects of its level's files. Those marked fast travel, named by their own label, else their
// location's; then those the map pin lines show by their type, named by their own label, else the type's.
std::vector<mappage::Place> readPlaces(const Line& line)
{
    std::vector<mappage::Place> places;
    std::string error;
    xm::cry::Pak level;
    if (line.placesPak.empty() || !level.open(besideExecutable(line.placesPak), error))
        return places;
    const auto locations = readTable(line.labelsPak, line.labelsFile, "ui_map_label", "location_id", "ui_name");
    const auto types = g_pins ? readTable(g_pins->typesPak, g_pins->typesFile, "poi_type", "poi_type_id", "label")
                              : std::unordered_map<std::string, std::string>{};
    const auto texts = readTexts(line);
    const auto textOf = [&](const std::string& key) {
        const auto found = texts.find(xm::lowered(key.starts_with('@') ? key.substr(1) : key));
        return key.empty() || found == texts.end() ? std::string() : found->second;
    };
    const auto labelIn = [](const std::unordered_map<std::string, std::string>& table, const std::string& id) {
        const auto found = table.find(id);
        return found != table.end() ? found->second : std::string();
    };
    const auto add = [&](std::string_view object) {
        if (xm::xmlAttribute(object, "Type") != "POI" || xm::xmlAttribute(object, "Name").starts_with("test_")) // the makers' own trials, left in the level
            return;
        const std::string type = labelIn(types, xm::xmlAttribute(object, "POITypeId"));
        std::size_t kind = 0; // the travel points', then each map pin line's
        std::string unnamed = "Fast travel point"; // translated when shown
        if (xm::xmlAttribute(object, "IsFastTravel") != "1") {
            const auto shows = [&](const xm::syntax::PinKind& k) {
                return std::ranges::any_of(k.types, [&](const std::string& key) { return xm::lowered(type) == xm::lowered(g_pins->names + key); });
            };
            const auto shown = g_pins && !type.empty() ? std::ranges::find_if(g_pins->kinds, shows) : std::vector<xm::syntax::PinKind>::const_iterator{};
            if (!g_pins || type.empty() || shown == g_pins->kinds.end())
                return;
            kind = 1 + static_cast<std::size_t>(shown - g_pins->kinds.begin());
            unnamed = shown->label;
        }
        double xyz[3] = {};
        const std::string pos = xm::xmlAttribute(object, "Pos"); // "x,y,z"
        const char* at = pos.data();
        const char* end = pos.data() + pos.size();
        for (double& value : xyz) {
            const auto [next, failure] = std::from_chars(at, end, value);
            if (failure != std::errc{})
                return;
            at = next < end && *next == ',' ? next + 1 : next;
        }
        std::string name = textOf(xm::xmlAttribute(object, "CustomLabel"));
        if (name.empty())
            name = textOf(kind ? type : labelIn(locations, xm::xmlAttribute(object, "LocationId")));
        mappage::Place place{pointOf(line, xyz[0], xyz[1]), xyz[0], xyz[1], xyz[2] + mappage::kAboveGround, true, name.empty() ? unnamed : name};
        place.kind = kind;
        place.uncovered = !(g_pins && g_pins->states); // with a map states line, until the game says it is known
        places.push_back(std::move(place));
    };
    for (const std::string& file : filesOf(level, line.placesFile))
        if (const auto objects = level.read(file))
            elements(*objects, "Object", add);
    return places;
}

// The places of every layer, read by the first of the map's and the overlay's threads to ask, again in another language of
// the menu (their names).
std::shared_ptr<const std::vector<std::vector<mappage::Place>>> allPlaces()
{
    static std::mutex reading;
    static std::string language; // under reading, as what was read in it
    static std::shared_ptr<const std::vector<std::vector<mappage::Place>>> read;
    const std::lock_guard lock(reading);
    if (std::string now = languageName(); !read || now != language) {
        language = std::move(now);
        std::vector<std::vector<mappage::Place>> places;
        for (const Line& line : *g_lines)
            places.push_back(readPlaces(line));
        read = std::make_shared<const std::vector<std::vector<mappage::Place>>>(std::move(places));
    }
    return read;
}

// What the game says of the running level's places (the map states line): `told` called for each of `places` found in its
// list, by where it stands, with its state. False when none is (another build).
bool eachState(std::vector<mappage::Place>& places, const std::function<void(mappage::Place&, std::int32_t)>& told)
{
    constexpr std::uint32_t kMostPlaces = 10000; // more: no list of places
    constexpr int kMostState = 8;                // more: no state
    constexpr double kSame = 0.5;                // metres: the file's place and the game's are the same
    const xm::cry::MapPins::States& line = *g_pins->states;
    const auto pointerAt = [](std::uintptr_t at) {
        std::uintptr_t value = 0;
        return at && g_host->read(at, &value, sizeof(value)) ? value : 0;
    };
    const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleA(line.module.c_str()));
    const std::uintptr_t root = module ? pointerAt(module + line.offset) : 0;
    const std::uintptr_t manager = root ? pointerAt(root + line.manager) : 0;
    const std::uintptr_t head = manager ? pointerAt(manager + line.list) : 0;
    bool any = false;
    std::uintptr_t node = pointerAt(head);
    for (std::uint32_t seen = 0; node && node != head && seen < kMostPlaces; ++seen, node = pointerAt(node)) {
        const std::uintptr_t item = pointerAt(node + line.item);
        const std::uintptr_t shape = item ? pointerAt(item + line.shape) : 0;
        float xyz[3] = {};
        std::int32_t state = 0;
        if (!shape || !g_host->read(shape + line.place, xyz, sizeof(xyz)) || !g_host->read(item + line.state, &state, sizeof(state)) || state < 0 ||
            state > kMostState)
            continue;
        for (mappage::Place& place : places)
            if (std::abs(place.x - xyz[0]) < kSame && std::abs(place.y - xyz[1]) < kSame)
                told(place, state), any = true;
    }
    return any;
}

// Whether the player knows each of the running level's places. None found in the game's list: all known, rather than a
// map that hides everything.
void readStates(std::vector<mappage::Place>& places)
{
    if (eachState(places, [](mappage::Place& place, std::int32_t state) { place.uncovered = state > 0; }))
        return;
    for (mappage::Place& place : places)
        place.uncovered = true;
    static bool said = false;
    if (!std::exchange(said, true))
        say("map states: none of the places found in the game (another build?): this region's are all shown as known");
}

// What the map things lines give in the level of layer `layer`, their kinds from `kind` on; a line refused is said when
// its error changes, and leaves its things out.
std::vector<mappage::Place> readThings(std::size_t layer, std::size_t kind)
{
    static std::vector<std::string> said(g_things->size());
    std::vector<mappage::Place> places;
    for (std::size_t i = 0; i < g_things->size(); ++i, ++kind) {
        const xm::cry::MapThings& line = (*g_things)[i];
        std::string out;
        if (!g_character.lua(line.lua, out)) {
            xm::modules::sayChanged(said[i], "map things " + line.label + ": " + out);
            continue;
        }
        said[i].clear();
        std::istringstream rows(out);
        for (std::string row; std::getline(rows, row);) {
            const auto title = std::min(row.find('\t'), row.size()), state = std::min(row.find('\t', title + 1), row.size());
            std::istringstream numbers(row.substr(0, title));
            double x = 0, y = 0, z = 0;
            if (!(numbers >> x >> y >> z))
                continue;
            const std::string name = title < row.size() ? row.substr(title + 1, state - title - 1) : std::string();
            mappage::Place place{pointOf((*g_lines)[layer], x, y), x, y, z + mappage::kAboveGround, true, name.empty() ? line.label : name};
            place.kind = kind;
            place.taken = line.ends && state < row.size() && row.substr(state + 1) == "done";
            places.push_back(std::move(place));
        }
    }
    return places;
}

// The places of every layer, then the character's place read a few times a second, and the level's things now and then
// while the map is shown.
void run()
{
    std::shared_ptr<const std::vector<std::vector<mappage::Place>>> read; // allPlaces', as last published
    std::vector<std::vector<mappage::Place>> places;                      // the same, with their states
    const std::size_t firstThings = 1 + (g_pins ? g_pins->kinds.size() : 0); // their kinds, after the travel points' and the pins'
    std::chrono::steady_clock::time_point thingsAt;
    for (;; std::this_thread::sleep_for(mappage::followEvery())) {
        if (auto now = allPlaces(); now != read) { // at first, then in another language of the menu
            read = std::move(now);
            places = *read;
            thingsAt = {};
            const std::lock_guard lock(g_map.lock);
            g_map.places = places;
        }
        const auto where = g_character.here();
        const std::size_t layer = where ? static_cast<std::size_t>(std::ranges::find(*g_lines, where->level, &Line::level) - g_lines->begin()) : g_lines->size();
        g_map.standing(layer, where ? where->x : 0, where ? where->y : 0);
        const auto now = std::chrono::steady_clock::now();
        if (layer == g_lines->size() || (g_things->empty() && !(g_pins && g_pins->states)) || now - thingsAt < kThingsEvery || !mappage::shownNow())
            continue;
        thingsAt = now;
        if (g_pins && g_pins->states)
            readStates(places[layer]);
        std::vector<mappage::Place> all = places[layer]; // the level's own, then its things now
        std::ranges::move(readThings(layer, firstThings), std::back_inserter(all));
        const std::lock_guard lock(g_map.lock);
        g_map.places[layer] = std::move(all);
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
            say("map: " + line.pak + ": " + error);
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

void go(std::size_t layer, const mappage::Place& place)
{
    mappage::sendTo(g_character, Where{(*g_lines)[layer].level, place.x, place.y, place.z}, place.name);
}

} // namespace

bool pointsLeft(const std::vector<std::string>& pins, double range, std::vector<overlay::Point>& points, std::string& error)
{
    constexpr std::int32_t kDiscovered = 2; // the map states line's: below, unknown or only shown on the map
    const auto where = g_character.here();
    if (!where) {
        error = "the character's place could not be read";
        return false;
    }
    const auto layer = static_cast<std::size_t>(std::ranges::find(*g_lines, where->level, &Line::level) - g_lines->begin());
    if (layer == g_lines->size())
        return true; // a level without a map
    std::vector<mappage::Place> around;
    const auto places = allPlaces(); // held: the map's thread may read them again in another language
    for (const mappage::Place& place : (*places)[layer])
        if (place.kind > 0 && std::ranges::contains(pins, g_pins->kinds[place.kind - 1].label) && // 0: the travel points'
            overlay::metresFrom({where->x, where->y, where->z}, {place.x, place.y, place.z}) <= range)
            around.push_back(place);
    if (around.empty())
        return true;
    const bool told = eachState(around, [&](const mappage::Place& place, std::int32_t state) {
        if (state >= kDiscovered)
            return;
        overlay::Point point{place.x, place.y, place.z};
        point.title = xm::tr(place.name.c_str());
        point.id = std::format("pin{:.0f},{:.0f}", place.x, place.y);
        points.push_back(std::move(point));
    });
    if (!told)
        error = "map states: none of the places found in the game (another build?)";
    return told;
}

void add(const PwHost* host, PwPage* root, Character character, const std::vector<xm::cry::WorldMap>& lines, const xm::cry::MapPins* pins,
         const std::vector<xm::cry::MapThings>& things)
{
    if (lines.empty())
        return;
    g_character = std::move(character);
    g_lines = &lines;
    g_pins = pins;
    g_things = &things;
    // Every layer's tiles one size (the first's): the loader's pictures are.
    g_loader.emplace(host, "crymap", lines.front().tile, lines.front().tile,
                     [](std::size_t layer, std::size_t, std::uint32_t x, std::uint32_t y, std::uint32_t) { return readLayerTile(layer, x, y); });
    mappage::Source source;
    for (const Line& line : lines)
        source.layers.push_back({line.label, {{1, 0, 0}}, line.tile, line.tile});
    source.tile = tile;
    g_map.giveTo(source);
    source.middle = [](std::size_t layer) {
        const Line& line = (*g_lines)[layer];
        return mappage::Point{line.columns * line.tile / 2.0, line.rows * line.tile / 2.0};
    };
    source.go = go;
    source.kinds = {mappage::travelKind()}; // its places, one kind: a legend line hiding them, drawn as such
    source.uncovers = pins && pins->states;
    if (pins)
        for (const xm::syntax::PinKind& kind : pins->kinds)
            source.kinds.push_back(mappage::pinKind(kind));
    for (const xm::cry::MapThings& line : things) {
        mappage::Kind kind{line.label, mappage::kThingColour, false, line.icon};
        kind.progress = line.ends;
        source.kinds.push_back(std::move(kind));
    }
    mappage::add(host, root, "Map", std::move(source)); // the layers are the regions, the tab is the map
}

} // namespace worldmap
