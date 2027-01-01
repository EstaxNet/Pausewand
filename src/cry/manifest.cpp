// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "cry/manifest.hpp"

#include "core/loot_rules.hpp"
#include "core/manifest_syntax.hpp"
#include "core/read_number.hpp"
#include "core/text_pieces.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>
#include <sstream>
#include <iterator>
#include <tuple>
#include <utility>

namespace xm::cry {
namespace {

// The keys whose line is one value: the rest of the line, kept as it is.
constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"script", &Manifest::script},   {"define", &Manifest::define},
    {"ready", &Manifest::ready},     {"playing", &Manifest::playing}, {"title", &Manifest::title}, {"holddrawing", &Manifest::holdDrawing}, {"gold", &Manifest::gold}, {"currency", &Manifest::currency},       {"carried", &Manifest::carried},
    {"catalog", &Manifest::catalog}, {"give", &Manifest::give},       {"remove", &Manifest::remove},
    {"speed", &Manifest::speed},     {"position", &Manifest::position}, {"teleport", &Manifest::teleport},
    {"fov", &Manifest::fov},         {"setfov", &Manifest::setFov},   {"camera", &Manifest::camera},
    {"overlayhide", &Manifest::overlayHide}, {"freecamera", &Manifest::freeCamera}, {"fly", &Manifest::fly},
};

// The rows whose payload is Lua, each added to its list; all on the Player page (button and switch: below, with a page).
constexpr std::pair<std::string_view, std::vector<Line> Manifest::*> kRowKeys[] = {
    {"hold", &Manifest::holds}, {"show", &Manifest::shows}, {"level", &Manifest::levels},
};

// An offset in hexadecimal, with or without its 0x.
bool hex(std::string_view text, std::uint32_t& out)
{
    if (text.starts_with("0x"))
        text.remove_prefix(2);
    return readNumber(text, out, 16);
}

// "<class>+<hex>"; none when it does not read.
std::optional<ObjectNumber> objectNumberOf(std::string_view place)
{
    const std::size_t plus = place.find('+');
    ObjectNumber read;
    if (plus == std::string_view::npos || plus == 0 || !hex(place.substr(plus + 1), read.offset))
        return std::nullopt;
    read.name = place.substr(0, plus);
    return read;
}

// A hold's view=<base>:<class>+<hex>, head=<base>:<hex> and maybe eyes=<base>,<hex>... and aim=<hex>, into `hold`; false
// when they do not read.
bool viewRead(const syntax::Row& row, Line& hold)
{
    Line::View view;
    std::string camera, hidden;
    std::string unknown;
    if (!syntax::onlyKnown(row, {"view", "head", "eyes", "aim"}, {}, unknown) || !syntax::halves(row.option("view"), view.built, camera) ||
        !syntax::halves(row.option("head"), view.headShown, hidden) || !hex(hidden, view.headHidden))
        return false;
    const auto object = objectNumberOf(camera);
    if (!object)
        return false;
    view.camera = *object;
    if (row.options.contains("eyes")) {
        std::string place = row.option("eyes");
        std::ranges::replace(place, ',', ' ');
        view.eyes = memory::placeOf(syntax::wordsOf(place));
        if (!view.eyes)
            return false;
    }
    if (row.options.contains("aim") && !hex(row.option("aim"), view.aiming.emplace()))
        return false;
    hold.view = std::move(view);
    return true;
}

// A hold's loot= options and its two Luas, into `hold`; false when they do not go together. Without loot=, none is there.
bool lootRead(const syntax::Row& row, bool pausewand, Line& hold)
{
    const auto source = loot::sourceNamed(row.option("loot"));
    if (!source)
        return row.options.empty() && row.flags.empty();
    const syntax::Setting lists{.options = row.options};
    Loot loot{.source = *source, .owned = row.flags.contains("owned"), .quest = row.flags.contains("quest"), .types = syntax::listed(lists, "types"),
              .grades = syntax::listed(lists, "grades"), .combat = row.option("combat"), .full = row.option("full"),
              .load = row.option("load"), .limit = row.option("limit")};
    for (std::string& type : loot.types)
        std::ranges::replace(type, '_', ' ');
    const auto luas = syntax::onOff(row.payload);
    if (pausewand || !readNumber(row.option("near"), loot.within) || loot.within <= 0 || !luas || !luas->first.contains("{range}") ||
        !luas->second.contains("{items}") || (loot.types.empty() && row.options.contains("types")) ||
        (loot.grades.empty() && row.options.contains("grades")) || loot.load.empty() != loot.limit.empty() || (!loot.load.empty() && loot.full.empty()))
        return false;
    std::tie(hold.lua, loot.take) = *luas;
    hold.loot = std::move(loot);
    return true;
}

// A soul's GUID as the game's tables write it: 8-4-4-4-12 hexadecimal digits and their dashes.
constexpr std::size_t kGuidLength = 36;


} // namespace

// A worldmap line's words after its kind; none when one is missing or wrong.
std::optional<WorldMap> worldMapOf(const std::string& rest)
{
    std::vector<std::string> words = syntax::wordsOf(rest);
    if (words.empty())
        return std::nullopt;
    WorldMap map{.label = words[0]};
    std::map<std::string, std::string> options;
    for (std::size_t k = 1; k < words.size(); ++k) {
        const std::size_t equal = words[k].find('=');
        if (equal == std::string::npos || !options.emplace(words[k].substr(0, equal), words[k].substr(equal + 1)).second)
            return std::nullopt;
    }
    const auto take = [&](const std::string& key) {
        std::string value = syntax::valueOf(options, key);
        options.erase(key);
        return value;
    };
    // "<pak>:<file>": both halves, or none when the option is absent; false when it is malformed.
    const auto pair = [](const std::string& text, std::string& pak, std::string& file) {
        return text.empty() || syntax::halves(text, pak, file);
    };
    map.level = take("level");
    const std::string tiles = take("tiles"), grid = take("grid"), tile = take("tile"), affine = take("affine"), first = take("first");
    const bool pairs = pair(take("places"), map.placesPak, map.placesFile) && pair(take("labels"), map.labelsPak, map.labelsFile) &&
                       pair(take("texts"), map.textsPak, map.textsFile);
    const std::size_t x = grid.find('x');
    std::size_t parts = 0;
    for (std::size_t start = 0; start <= affine.size() && parts < map.affine.size(); ++parts) {
        const std::size_t end = std::min(affine.find(',', start), affine.size());
        if (!readNumber(std::string_view(affine).substr(start, end - start), map.affine[parts]))
            return std::nullopt;
        start = end + 1;
    }
    if (!options.empty() || !pairs || map.level.empty() || !pair(tiles, map.pak, map.tiles) || map.tiles.empty() ||
        map.tiles.find("{n}") == std::string::npos || x == std::string::npos ||
        !readNumber(std::string_view(grid).substr(0, x), map.columns) || !readNumber(std::string_view(grid).substr(x + 1), map.rows) ||
        !readNumber(tile, map.tile) || (!first.empty() && !readNumber(first, map.first)) || map.first < 0 ||
        map.columns <= 0 || map.rows <= 0 || map.tile <= 0 || parts != map.affine.size() ||
        std::count(affine.begin(), affine.end(), ',') != static_cast<std::ptrdiff_t>(map.affine.size() - 1))
        return std::nullopt;
    return map;
}

// A switch +object's payload, "<class> <hex>=<n>"; none when it does not read.
std::optional<Line::Object> objectOf(const std::string& payload)
{
    Line::Object object;
    std::istringstream words(payload);
    std::string place, more;
    words >> object.name >> place;
    const std::size_t equal = place.find('=');
    if (equal == std::string::npos || words >> more || !hex(std::string_view(place).substr(0, equal), object.offset))
        return std::nullopt;
    return readNumber(std::string_view(place).substr(equal + 1), object.value) ? std::optional(std::move(object)) : std::nullopt;
}

// What `words` still holds after the words read: a line's Lua, with its spaces and line ends.
std::string restOf(std::istringstream& words)
{
    std::string rest;
    std::getline(words >> std::ws, rest, '\0');
    return rest;
}

// An overlayhide line's object=<class>+<hex>, taken off `payload`, which keeps the Lua: true without one, false when it
// does not read or leaves no Lua.
bool takeHidingObject(std::string& payload, std::optional<ObjectNumber>& object)
{
    constexpr std::string_view kOption = "object=";
    if (!payload.starts_with(kOption))
        return true;
    std::istringstream words(payload.substr(kOption.size()));
    std::string place;
    words >> place;
    std::string lua = restOf(words);
    auto read = objectNumberOf(place);
    if (!read || lua.empty())
        return false;
    object = std::move(read);
    payload = std::move(lua);
    return true;
}

// A switch +flag's class and functions, taken off `payload` ("<class> <ask>/<set> <Lua>"), which keeps the Lua; none when
// it does not read.
std::optional<Line::Flag> takeFlag(std::string& payload)
{
    constexpr std::uint32_t kEntry = 8; // bytes: a virtual table's
    Line::Flag flag;
    std::istringstream words(payload);
    std::string places;
    words >> flag.name >> places;
    std::string rest = restOf(words);
    const std::size_t slash = places.find('/');
    if (slash == std::string::npos || rest.empty() || !hex(std::string_view(places).substr(0, slash), flag.ask) ||
        !hex(std::string_view(places).substr(slash + 1), flag.set) || flag.ask % kEntry || flag.set % kEntry || flag.ask == flag.set)
        return std::nullopt;
    payload = std::move(rest);
    return flag;
}

// The base line a view names that is not among `bases`, as the error says it; "" when all are there. Its two functions are
// lines of the code's (+code).
std::string missingBase(const Line::View& view, const std::vector<memory::Base>& bases)
{
    for (const std::string& name : {view.built, view.headShown})
        if (const auto base = std::ranges::find(bases, name, &memory::Base::name); base == bases.end() || !base->code)
            return name + " with +code";
    return view.eyes && !std::ranges::contains(bases, view.eyes->base, &memory::Base::name) ? view.eyes->base : "";
}

// What lines say together that they cannot: "" when nothing.
std::string crossLineError(const Manifest& manifest)
{
    if (manifest.engine != "cryengine")
        return "not a CryEngine manifest (engine " + manifest.engine + ")";
    if (!manifest.holdDrawing.empty() && (manifest.holdDrawing != "playing" || manifest.playing.empty()))
        return "holddrawing playing: the only value, and it needs the playing line";
    if (manifest.exe.empty())
        return "no exe line";
    if (std::string wrong = memory::startPatchesError(manifest.startPatches); !wrong.empty())
        return wrong;
    if (!manifest.marks.empty() && manifest.camera.empty())
        return "mark lines need a camera line";
    for (const Mark& mark : manifest.marks)
        for (const std::string& pin : mark.pins)
            if (!manifest.mapPins || !manifest.mapPins->states || manifest.position.empty() ||
                !std::ranges::contains(manifest.mapPins->kinds, pin, &syntax::PinKind::label))
                return "mark ... pins " + pin + ": needs the map states and position lines, and a map pin line of that label";
    for (const Line& hold : manifest.holds)
        if (hold.view)
            if (const std::string missing = missingBase(*hold.view, manifest.startPatches.bases); !missing.empty())
                return "hold " + hold.label + ": no base line named " + missing;
    if (std::ranges::count_if(manifest.holds, [](const Line& hold) { return hold.view.has_value(); }) > 1)
        return "one hold line with view= at most";
    if (manifest.catalog.empty() && std::ranges::any_of(manifest.holds, [](const Line& hold) { return hold.loot.has_value(); }))
        return "a hold line with loot= needs the inventory's lines: the catalog tells the items' types, values and weights";
    if (!manifest.crosshairs.empty() && manifest.marks.empty())
        return "crosshair lines need mark lines: the Overlay page draws them";
    // A camera line answers the view: one with no return (its last part read as another line's) gives none.
    if (!manifest.camera.empty() && manifest.camera.find("return") == std::string::npos)
        return "the camera line returns no view (a line put between it and its next lines?)";
    if (manifest.freeCameraKeys.empty() != manifest.freeCameraSaved.empty() ||
        (!manifest.freeCameraKeys.empty() && manifest.freeCameraKeys.find(".pak:") == std::string::npos))
        return "a freecamera line's keys=<pak>:<file> and saved=<file> come together";
    if (!manifest.freeCamera.empty() && (manifest.camera.empty() || manifest.freeCamera.find(" / ") == std::string::npos))
        return "a freecamera line needs a camera line, and its two Lua parts split by \" / \"";
    if (!manifest.fly.empty() && (manifest.position.empty() || manifest.teleport.empty() || manifest.camera.empty() ||
                                  manifest.fly.find(" / ") == std::string::npos))
        return "a fly line needs the position, teleport and camera lines, and its two Lua parts split by \" / \"";
    if (manifest.fov.empty() != manifest.setFov.empty())
        return "fov and setfov lines come together";
    if (!manifest.levels.empty() && manifest.levelPage.empty())
        return "level lines need a levels line";
    if (manifest.position.empty() != manifest.teleport.empty())
        return "position and teleport lines come together";
    if (manifest.position.empty() && std::ranges::any_of(manifest.worldCalls, &Line::place))
        return "a button +place needs the position and teleport lines";
    const int inventory = !manifest.carried.empty() + !manifest.catalog.empty() + !manifest.give.empty() + !manifest.remove.empty();
    if (inventory != 0 && inventory != 4)
        return "the inventory needs carried, catalog, give and remove lines";
    return {};
}

namespace {

// A timerhold line; none: `why`.
std::optional<TimerHold> timerHoldOf(const std::string& rest, std::string& why)
{
    const auto refuse = [&](std::string_view said) {
        why = said;
        return std::nullopt;
    };
    constexpr const char* usage = "timerhold <label> <module>+<offset> list=<o> item=<o> owner=<o>,<o> kind=<o>,<o>=<n> "
                                  "elapsed=<o> duration=<o> whose <Lua>";
    TimerHold hold;
    std::string after;
    hold.whole = rest.starts_with('"');
    if (!syntax::firstWord(rest, hold.label, after))
        return refuse(usage);
    const std::size_t whose = after.find(" whose ");
    if (whose == std::string::npos)
        return refuse(usage);
    hold.whose = after.substr(whose + 7);
    std::istringstream words(after.substr(0, whose));
    std::string place;
    words >> place;
    const std::size_t plus = place.find('+');
    if (plus == std::string::npos || plus == 0 || !hex(std::string_view(place).substr(plus + 1), hold.offset))
        return refuse(usage);
    hold.module = place.substr(0, plus);
    // "<o>,<o>": two offsets.
    const auto offsets = [&](std::string_view text, std::uint32_t& first, std::uint32_t& second) {
        const std::size_t comma = text.find(',');
        return comma != std::string_view::npos && hex(text.substr(0, comma), first) && hex(text.substr(comma + 1), second);
    };
    std::set<std::string> seen; // each named once: one twice would hide one missing
    for (std::string word; words >> word;) {
        const std::size_t equal = word.find('=');
        const std::string name = word.substr(0, equal);
        const std::string_view value = equal == std::string::npos ? std::string_view() : std::string_view(word).substr(equal + 1);
        bool fine = false;
        if (name == "list" || name == "item" || name == "elapsed" || name == "duration")
            fine = hex(value, name == "list" ? hold.list : name == "item" ? hold.item : name == "elapsed" ? hold.elapsed : hold.duration);
        else if (name == "owner")
            fine = offsets(value, hold.ownerAt, hold.ownerId);
        else if (name == "kind") { // kind=<o>,<o>=<n>: the offsets, then the value after its own '='
            const std::size_t is = value.find('=');
            const std::string_view number = is == std::string_view::npos ? std::string_view() : value.substr(is + 1);
            fine = readNumber(number, hold.kind) && offsets(value.substr(0, is), hold.kindAt, hold.kindField);
        }
        if (!fine || !seen.insert(name).second)
            return refuse(std::string(usage) + ": " + word);
    }
    if (seen.size() != 6 || hold.whose.empty())
        return refuse(usage);
    return hold;
}

} // namespace

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    Manifest manifest;
    const auto read = syntax::linesAfterHeader(text, manifest, error);
    if (!read)
        return std::nullopt;
    for (const syntax::Line& line : *read) {
        const std::string& key = line.kind;
        const std::string& rest = line.rest;
        const auto bad = [&](std::string_view usage) {
            error = syntax::at(line.number, usage);
            return std::nullopt;
        };
        std::string why;
        const auto said = [&](std::string usage) { return bad(why.empty() ? usage : usage + ": " + why); };
        std::string* const single = syntax::fieldNamed(manifest, kSingleKeys, key);
        std::vector<Line>* const rows = syntax::fieldNamed(manifest, kRowKeys, key);
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            if (key == "currency" && !syntax::currencyWord(rest))
                return bad("currency <one word of letters>");
            *single = rest;
            if (key == "overlayhide" && !takeHidingObject(manifest.overlayHide, manifest.overlayHideObject))
                return bad("overlayhide [object=<class>+<hex>] <Lua>");
        } else if (rows) {
            std::string_view words = rest;
            const bool isHold = key == "hold", pausewand = isHold && syntax::takeMenuPage(words);
            const auto row = isHold ? syntax::row(words, syntax::Pages::Player, {"near", "loot", "types", "grades", "combat", "full", "load", "limit", "view", "head", "eyes", "aim"}, {"owned", "quest"}, why)
                                    : syntax::row(words, syntax::Pages::Player, {}, {}, why);
            Line made;
            if (!row || (isHold && !(row->options.contains("view") ? pausewand && viewRead(*row, made) : lootRead(*row, pausewand, made))))
                return said(isHold ? "hold [pausewand] <label> <Lua>, or hold pausewand <label> view=<base>:<class>+<hex> head=<base>:<hex> [eyes=<base>,<hex>,...] [aim=<hex>] <Lua>, or hold <label> near=<metres> loot=<ground|bodies|plants|chests> [+owned] [+quest] "
                                     "[types=<group>,...] [grades=<name>,...] [combat=<Lua>] [full=<Lua>] <Lua with {range}> / <Lua with {items}>"
                                   : key + " <label> <Lua>");
            rows->push_back({row->label, row->quoted, made.loot ? made.lua : row->payload, false, pausewand});
            rows->back().loot = std::move(made.loot);
            rows->back().view = std::move(made.view);
        } else if (key == "button") {
            // +console: one of the game's console commands rather than Lua, on the World page; +place: its Lua gives where
            // the character goes.
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {"pick"}, {"console", "place"}, why);
            if (!row)
                return said("button [world] [+console | +place] [pick=time|weather|season] <label> <Lua or console command>");
            if (const std::string pick = row->option("pick"); !pick.empty() && !syntax::knownPick(pick))
                return bad(syntax::kPickUsage);
            const bool world = row->page == syntax::Page::World, console = row->flags.contains("console");
            if (console && !world)
                return bad("button +console: on the World page only (button world <label> +console ...)");
            const bool place = row->flags.contains("place");
            if (place && (!world || console || !row->option("pick").empty()))
                return bad("button +place: a World page button of its own, in Lua (button world <label> +place <Lua>)");
            auto& list = console ? manifest.commands : world ? manifest.worldCalls : manifest.calls;
            list.push_back({row->label, row->quoted, row->payload, false});
            list.back().pick = row->option("pick");
            list.back().place = place;
        } else if (key == "switch") {
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, {}, {"console", "object", "flag"}, why);
            if (!row)
                return said("switch [world] <label> [+console | +object | +flag] <Lua, <class> <hex>=<n>, <class> <ask>/<set> <Lua>, or on and off console commands split by \" / \">");
            if (row->flags.size() > 1)
                return bad("switch: one of +console, +object <class> <hex>=<n> and +flag");
            Line toggle{row->label, row->quoted, row->payload, row->page == syntax::Page::Player};
            if (row->flags.contains("console")) { // two of the game's console commands, on and off, rather than Lua
                auto parts = syntax::onOff(toggle.lua);
                if (!parts || parts->first.empty() || parts->second.empty())
                    return bad("switch <label> +console <on command> / <off command>");
                toggle.console = true;
                std::tie(toggle.lua, toggle.off) = std::move(*parts);
            }
            if (row->flags.contains("object")) { // "<class> <hex>=<n>"
                toggle.object = objectOf(toggle.lua);
                if (!toggle.object)
                    return bad("switch <label> +object <class> <hex>=<n>");
            }
            if (row->flags.contains("flag")) {
                toggle.flag = takeFlag(toggle.lua);
                if (!toggle.flag)
                    return bad("switch <label> +flag <class> <ask>/<set> <Lua>, two hexadecimal places in its virtual table");
            }
            manifest.switches.push_back(std::move(toggle));
        } else if (key == "mark") {
            const auto row = syntax::row(rest, syntax::Pages::Player, {"icon"}, {"neutral", "friend"}, why);
            const auto side = row ? syntax::markSide(*row, why) : std::nullopt;
            if (!side || row->option("icon").empty())
                return said("mark <label> icon=<icon> [+neutral|+friend] <Lua>, or pins <map pin label>,...");
            constexpr std::string_view kPins = "pins ";
            Mark mark{*side, row->label, row->quoted, row->option("icon"), row->payload, {}};
            if (row->payload.starts_with(kPins)) {
                mark.lua.clear();
                std::istringstream labels(row->payload.substr(kPins.size()));
                for (std::string label; std::getline(labels, label, ',');)
                    mark.pins.push_back(label);
            }
            manifest.marks.push_back(std::move(mark));
        } else if (key == "paramswitch") {
            // paramswitch <label> <key>=<value>...: its words are all name=value, so not read as a row's options.
            ParamSwitch param;
            std::string values;
            param.whole = rest.starts_with('"');
            if (!syntax::firstWord(rest, param.label, values))
                return bad("paramswitch <label> <key>=<value>...");
            std::istringstream words(values);
            for (std::string word; words >> word;) {
                const std::size_t equal = word.find('=');
                float value = 0;
                if (equal == std::string::npos || equal == 0 || !readNumber(std::string_view(word).substr(equal + 1), value))
                    return bad("paramswitch <label> <key>=<value>...: " + word);
                param.values.emplace_back(word.substr(0, equal), value);
            }
            if (param.values.empty())
                return bad("paramswitch <label> <key>=<value>...");
            manifest.paramSwitches.push_back(std::move(param));
        } else if (key == "crosshair") {
            Crosshair crosshair;
            crosshair.whole = rest.starts_with('"');
            if (!syntax::firstWord(rest, crosshair.label, crosshair.lua) || crosshair.lua.empty())
                return bad("crosshair <label> <Lua>");
            manifest.crosshairs.push_back(std::move(crosshair));
        } else if (key == "timerhold") {
            auto hold = timerHoldOf(rest, why);
            if (!hold)
                return bad(why);
            manifest.timerHolds.push_back(std::move(*hold));
        } else if (key == "choice") {
            // choice <label> factors=<factors> <key>|/<key>...: the engine's RPG parameters multiplied; +lua, a Lua run.
            constexpr const char* usage = "choice [pausewand] <label> factors=<1,2,...> <key>|/<key>...  or  ... +lua <Lua with {factor}>";
            std::string optionError;
            std::string_view words = rest;
            const bool pausewand = syntax::takeMenuPage(words);
            const auto row = syntax::row(words, syntax::Pages::Player, optionError);
            if (!row || !syntax::onlyKnown(*row, {"factors"}, {"lua"}, optionError))
                return bad(usage);
            ParamMultiplier multiplier{.label = row->label, .pausewand = pausewand};
            if (const auto factors = syntax::factorsDownToZero(row->option("factors")))
                multiplier.factors = *factors;
            if (row->flags.contains("lua")) {
                multiplier.lua = row->payload;
                if (multiplier.factors.empty() || !multiplier.lua.contains("{factor}"))
                    return bad(usage);
                manifest.paramMultipliers.push_back(std::move(multiplier));
                continue;
            }
            std::istringstream keys(row->payload);
            for (std::string word; keys >> word;) {
                const bool divided = word.starts_with('/');
                if (divided)
                    word.erase(0, 1);
                if (word.empty())
                    return bad(usage);
                multiplier.keys.emplace_back(word, divided);
            }
            if (multiplier.factors.empty() || multiplier.keys.empty())
                return bad(usage);
            // ×0 sets a parameter to nothing ("never wears"); a divided one would be infinite.
            const bool divides = std::ranges::any_of(multiplier.keys, [](const auto& key) { return key.second; });
            if (divides && std::ranges::contains(multiplier.factors, 0.0f))
                return bad(std::string(usage) + ": a factor of 0 with a /<key>");
            manifest.paramMultipliers.push_back(std::move(multiplier));
        } else if (key == "summon") {
            // summon <group> <title> [picture=<dds>] <class> <soul>
            constexpr const char* usage = "summon <group> <title> [picture=<dds>] <class> <soul GUID>";
            Summon summon;
            std::string after, more;
            if (!syntax::firstWord(rest, summon.group, after))
                return bad(usage);
            const auto row = syntax::row(after, syntax::Pages::Player, {"picture"}, {}, why);
            if (!row)
                return said(usage);
            summon.title = row->label;
            summon.picture = row->option("picture");
            std::istringstream words(row->payload);
            if (!(words >> summon.entityClass >> summon.soul) || summon.soul.size() != kGuidLength || words >> more)
                return bad(usage);
            manifest.summons.push_back(std::move(summon));
        } else if (key == "levels") {
            std::istringstream words(rest);
            if (!(words >> manifest.levelMost) || manifest.levelMost <= 0 || !std::getline(words >> std::ws, manifest.levelPage))
                return bad("levels <most> <page title>");
        } else if (key == "worldmap") {
            auto map = worldMapOf(rest);
            if (!map)
                return bad("worldmap <label> level=<name> tiles=<pak>:<file with {n}> grid=<columns>x<rows> [first=<n>] tile=<pixels> "
                           "affine=<a>,<b>,<c>,<d>,<e>,<f> [places=<pak>:<file>[,<file>...]] [labels=<pak>:<file>] [texts=<pak>:<file>[,<file>...]]");
            if (!syntax::tileFits(map->tile, manifest.worldMaps))
                return bad(syntax::kTileUsage);
            manifest.worldMaps.push_back(std::move(*map));
        } else if (std::string first, after; key == "map" && syntax::firstWord(rest, first, after) && first == "things") {
            const auto row = syntax::row(after, syntax::Pages::Player, {"icon"}, {"done"}, why);
            if (!row || !xm::knownIcon(row->option("icon")) || manifest.worldMaps.empty())
                return said("map things <label> icon=<icon> [+done] <Lua>, after the worldmap lines");
            manifest.mapThings.push_back({row->label, row->option("icon"), row->payload, row->flags.contains("done")});
        } else if (key == "map") {
            std::string wrong;
            const auto setting = syntax::setting(rest, wrong);
            const std::string aspect = setting && !setting->words.empty() ? setting->words[0] : "";
            if (aspect == "pins") {
                MapPins pins;
                const std::string types = setting->options.contains("types") ? setting->options.at("types") : "";
                const std::size_t colon = types.find(':');
                if (setting->words.size() != 1 || !setting->flags.empty() || setting->options.size() != 2 || !setting->options.contains("names") ||
                    colon == std::string::npos || colon == 0 || colon + 1 == types.size() || manifest.worldMaps.empty() || manifest.mapPins)
                    return bad("map pins types=<pak>:<file> names=<key prefix>, once, after the worldmap lines");
                pins.typesPak = types.substr(0, colon), pins.typesFile = types.substr(colon + 1), pins.names = setting->options.at("names");
                manifest.mapPins = std::move(pins);
            } else if (aspect == "states") {
                // Option `name`'s hex offsets, as many as `outs`.
                const auto offsets = [&](const char* name, std::initializer_list<std::uint32_t*> outs) {
                    const std::vector<std::string> texts = syntax::listed(*setting, name);
                    std::size_t i = 0;
                    return texts.size() == outs.size() && std::ranges::all_of(outs, [&](std::uint32_t* out) { return hex(texts[i++], *out); });
                };
                MapPins::States states;
                const std::string place = setting->words.size() == 2 ? setting->words[1] : "";
                const std::size_t plus = place.rfind('+');
                if (plus == std::string::npos || plus == 0 || !hex(std::string_view(place).substr(plus + 1), states.offset) || !setting->flags.empty() ||
                    setting->options.size() != 4 || !offsets("list", {&states.manager, &states.list}) || !offsets("item", {&states.item}) ||
                    !offsets("place", {&states.shape, &states.place}) || !offsets("state", {&states.state}) || !manifest.mapPins || manifest.mapPins->states)
                    return bad("map states <module>+<offset> list=<o>,<o> item=<o> place=<o>,<o> state=<o>, hexadecimal, once, after the map pins line");
                states.module = place.substr(0, plus);
                manifest.mapPins->states = std::move(states);
            } else if (aspect == "pin") {
                const auto kind = syntax::pinKind(*setting);
                if (!kind || !manifest.mapPins)
                    return bad(syntax::kPinKindUsage);
                if (kind->ends) // whether one is done is not read in this kit
                    return bad("map pin +done: not in this engine's manifests");
                manifest.mapPins->kinds.push_back(*kind);
            } else {
                return bad("map <pins|states|pin|things> ..." + (wrong.empty() ? std::string() : " (" + wrong + ")"));
            }
        } else if (key == "pictures") {
            std::istringstream words(rest);
            Icons icons;
            if (!(words >> icons.pak >> icons.prefix >> icons.suffix))
                return bad("pictures <pak> <prefix> <suffix>");
            manifest.icons = icons;
        } else if (memory::startPatchKey(key)) {
            if (std::string usage = memory::addStartPatch(key, rest, manifest.startPatches, why); !usage.empty())
                return said(std::move(usage));
        } else if (!manifest.engine.empty() && manifest.engine != "cryengine") {
            break; // another engine's manifest: said below, rather than its first line this parser does not know
        } else {
            return bad("unknown key " + key);
        }
    }
    // A freecamera line's options first: where the game keeps its key bindings.
    for (const auto& [option, field] : {std::pair{std::string_view("keys="), &Manifest::freeCameraKeys}, {"saved=", &Manifest::freeCameraSaved}})
        if (manifest.freeCamera.starts_with(option)) {
            const std::size_t end = manifest.freeCamera.find(' ');
            manifest.*field = manifest.freeCamera.substr(option.size(), end - option.size());
            manifest.freeCamera = end == std::string::npos ? "" : manifest.freeCamera.substr(end + 1);
        }
    if (error = crossLineError(manifest); !error.empty())
        return std::nullopt;
    return manifest;
}

std::optional<std::pair<int, std::string>> parseLevel(std::string_view text)
{
    const std::string_view number = text.substr(0, text.find('\t'));
    int level = 0;
    if (!readNumber(number, level))
        return std::nullopt;
    return std::pair{level, number.size() < text.size() ? std::string(text.substr(number.size() + 1)) : std::string()};
}

// The fields of a row, split by tabs; empty past its last one.
template <std::size_t N>
static std::array<std::string, N> tabbed(std::string_view row)
{
    std::array<std::string, N> fields;
    for (std::string& field : fields) {
        const std::size_t tab = row.find('\t');
        field = row.substr(0, tab);
        if (tab == std::string_view::npos)
            break;
        row.remove_prefix(tab + 1);
    }
    return fields;
}

std::array<std::string, kMarkFields> markFields(std::string_view row)
{
    return tabbed<kMarkFields>(row);
}

std::uint64_t lastHex(std::string_view text)
{
    constexpr const char* kDigits = "0123456789abcdefABCDEF";
    const std::size_t end = text.find_last_of(kDigits);
    if (end == std::string_view::npos)
        return 0;
    const std::size_t before = text.find_last_not_of(kDigits, end);
    const std::size_t start = before == std::string_view::npos ? 0 : before + 1;
    std::uint64_t value = 0;
    std::from_chars(text.data() + start, text.data() + end + 1, value, 16);
    return value;
}

std::optional<std::size_t> placeAmong(std::span<const float> members, const std::array<double, 3>& place)
{
    constexpr double kMoved = 1; // metres: it goes on between the game's answer and this read
    for (std::size_t at = 0; at + 2 * kMatrixRow < members.size(); ++at)
        if (std::abs(members[at] - place[0]) <= kMoved && std::abs(members[at + kMatrixRow] - place[1]) <= kMoved &&
            std::abs(members[at + 2 * kMatrixRow] - place[2]) <= kMoved)
            return at;
    return std::nullopt;
}

std::vector<LootRow> lootRows(std::string_view text)
{
    std::vector<LootRow> rows;
    std::istringstream lines{std::string(text)};
    for (std::string line; std::getline(lines, line);) {
        const auto [id, key, flags, quality, carried, count] = tabbed<6>(line);
        if (id.empty() || id.find_first_of("\"\\") != std::string::npos) // given back between quotes
            continue;
        LootRow row{.id = id, .key = key, .theft = flags.contains('s'), .quest = flags.contains('q')};
        if (int grade = 0; readNumber(quality, grade) && grade > 0)
            row.quality = grade;
        readNumber(carried, row.carried);
        if (int several = 0; readNumber(count, several) && several > 0)
            row.count = several;
        rows.push_back(std::move(row));
    }
    return rows;
}

std::optional<Place> parsePlace(std::string_view text)
{
    std::istringstream words{std::string(text)};
    Place place;
    std::string rest;
    if (!(words >> place.x >> place.y >> place.z >> place.map) || (words >> rest))
        return std::nullopt;
    return place;
}

std::optional<View> parseView(std::string_view text)
{
    std::istringstream words{std::string(text)};
    View view{};
    std::string rest;
    for (double* value : {&view.place[0], &view.place[1], &view.place[2], &view.ahead[0], &view.ahead[1], &view.ahead[2],
                          &view.up[0], &view.up[1], &view.up[2], &view.fov})
        if (!(words >> *value))
            return std::nullopt;
    if (words >> rest || view.fov <= 0)
        return std::nullopt;
    return view;
}

namespace {

// Each <control input="..."> of a keyboard superaction in `xml`, by its name; `ownOnly`: only those whose superaction says
// controller="keyboard" itself (the player's file), else the controls saying it (the defaults file).
std::map<std::string, std::vector<std::string>> keyboardControls(std::string_view xml, bool ownOnly)
{
    std::map<std::string, std::vector<std::string>> found;
    for (std::size_t at = xml.find("<superaction "); at != std::string_view::npos; at = xml.find("<superaction ", at + 1)) {
        const std::size_t open = xml.find('>', at), close = xml.find("</superaction>", at);
        if (open == std::string_view::npos || close == std::string_view::npos)
            break;
        const std::string_view head = xml.substr(at, open - at), body = xml.substr(open, close - open);
        if (ownOnly && xmlAttribute(head, "controller") != "keyboard")
            continue;
        std::vector<std::string>& keys = found[xmlAttribute(head, "name")];
        for (std::size_t c = body.find("<control "); c != std::string_view::npos; c = body.find("<control ", c + 1)) {
            const std::string_view control = body.substr(c, body.find('>', c) - c);
            if (const std::string input = xmlAttribute(control, "input"); !input.empty() && (ownOnly || xmlAttribute(control, "controller") == "keyboard"))
                keys.push_back(input);
        }
    }
    return found;
}

} // namespace

std::map<std::string, std::vector<std::string>> keybinds(std::string_view defaults, std::string_view own)
{
    auto bound = keyboardControls(defaults, false);
    for (auto& [name, keys] : keyboardControls(own, true))
        bound[name] = std::move(keys);
    return bound;
}

std::string profileKeybinds(std::string_view profile)
{
    constexpr std::string_view kAttribute = "name=\"keybinds_settings\" value=\"";
    const std::size_t at = profile.find(kAttribute);
    if (at == std::string_view::npos)
        return {};
    const std::size_t from = at + kAttribute.size(), to = profile.find('"', from);
    const std::string_view value = profile.substr(from, to == std::string_view::npos ? std::string_view::npos : to - from);
    constexpr std::pair<std::string_view, char> kEntities[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''},
                                                               {"&#10;", '\n'}, {"&#9;", '\t'}, {"&amp;", '&'}};
    std::string plain;
    for (std::size_t i = 0; i < value.size();) {
        const auto entity = std::ranges::find_if(kEntities, [&](const auto& e) { return value.substr(i).starts_with(e.first); });
        plain += entity == std::end(kEntities) ? value[i] : entity->second;
        i += entity == std::end(kEntities) ? 1 : entity->first.size();
    }
    return plain;
}

unsigned keyScanCode(std::string_view name)
{
    // The keys' scan codes by their QWERTY place (DirectInput's DIK_ order, which CryEngine's names follow).
    constexpr std::string_view kLetters = "qwertyuiop", kMiddle = "asdfghjkl", kBottom = "zxcvbnm";
    constexpr unsigned kFirstTop = 0x10, kFirstMiddle = 0x1E, kFirstBottom = 0x2C, kFirstDigit = 0x02;
    if (name.size() == 1) {
        const char c = name[0];
        if (const auto at = kLetters.find(c); at != std::string_view::npos)
            return kFirstTop + static_cast<unsigned>(at);
        if (const auto at = kMiddle.find(c); at != std::string_view::npos)
            return kFirstMiddle + static_cast<unsigned>(at);
        if (const auto at = kBottom.find(c); at != std::string_view::npos)
            return kFirstBottom + static_cast<unsigned>(at);
        if (c >= '1' && c <= '9')
            return kFirstDigit + static_cast<unsigned>(c - '1');
        if (c == '0')
            return kFirstDigit + 9;
    }
    constexpr std::pair<std::string_view, unsigned> kNamed[] = {
        {"space", 0x39}, {"lshift", 0x2A}, {"rshift", 0x36}, {"lctrl", 0x1D}, {"lalt", 0x38}, {"tab", 0x0F}, {"capslock", 0x3A},
    };
    for (const auto& [named, scan] : kNamed)
        if (name == named)
            return scan;
    return 0;
}

} // namespace xm::cry
