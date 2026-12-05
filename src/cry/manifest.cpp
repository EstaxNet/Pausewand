#include "cry/manifest.hpp"

#include "core/manifest.hpp" // versionNumbers

#include <charconv>
#include <format>
#include <sstream>
#include <utility>

namespace xm::cry {
namespace {

// The keys whose line is one value: the rest of the line, kept as it is.
constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"game", &Manifest::game},       {"exe", &Manifest::exe},         {"engine", &Manifest::engine},
    {"script", &Manifest::script},   {"version", &Manifest::supportVersion}, {"theme", &Manifest::theme},
    {"translations", &Manifest::translations}, {"build", &Manifest::build}, {"define", &Manifest::define},
    {"ready", &Manifest::ready},     {"playing", &Manifest::playing}, {"gold", &Manifest::gold},       {"carried", &Manifest::carried},
    {"catalog", &Manifest::catalog}, {"give", &Manifest::give},       {"remove", &Manifest::remove},
    {"speed", &Manifest::speed},     {"position", &Manifest::position}, {"teleport", &Manifest::teleport},
    {"fov", &Manifest::fov},         {"setfov", &Manifest::setFov},   {"camera", &Manifest::camera},
    {"overlayhide", &Manifest::overlayHide},
};

// The keys whose line is a label then Lua, each added to its list (playerswitch: a switch shown on the Player page).
constexpr std::pair<std::string_view, std::vector<Line> Manifest::*> kLabelledKeys[] = {
    {"hold", &Manifest::holds},       {"call", &Manifest::calls},          {"show", &Manifest::shows},
    {"switch", &Manifest::switches},  {"playerswitch", &Manifest::switches}, {"worldcall", &Manifest::worldCalls},
    {"command", &Manifest::commands}, {"level", &Manifest::levels},
};

// The label first, quoted or one word, then the rest: the Lua.
bool splitLabel(const std::string& rest, Line& line)
{
    std::size_t end = 0;
    if (rest.starts_with('"')) {
        end = rest.find('"', 1);
        if (end == std::string::npos)
            return false;
        line.label = rest.substr(1, end - 1);
        line.whole = true;
        ++end;
    } else {
        end = rest.find_first_of(" \t");
        line.label = rest.substr(0, end);
    }
    const std::size_t lua = end == std::string::npos ? std::string::npos : rest.find_first_not_of(" \t", end);
    line.lua = lua == std::string::npos ? "" : rest.substr(lua);
    return !line.label.empty() && !line.lua.empty();
}

} // namespace

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    // Continuation lines joined to their line first, each with the number of its first line.
    std::vector<std::pair<int, std::string>> lines;
    std::istringstream in{std::string(text)};
    int number = 0;
    for (std::string line; std::getline(in, line);) {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const bool blank = line.find_first_not_of(" \t") == std::string::npos;
        if (!blank && (line[0] == ' ' || line[0] == '\t')) {
            if (lines.empty() || lines.back().second.starts_with('#')) {
                error = std::format("line {}: a continuation line with no line before it", number);
                return std::nullopt;
            }
            lines.back().second += "\n" + line;
        } else if (!blank) {
            lines.emplace_back(number, line);
        }
    }
    Manifest manifest;
    for (auto& [at, line] : lines) {
        if (line.starts_with('#'))
            continue;
        const std::size_t keyEnd = line.find_first_of(" \t\n");
        const std::string key = line.substr(0, keyEnd);
        const std::size_t restAt = keyEnd == std::string::npos ? std::string::npos : line.find_first_not_of(" \t\n", keyEnd);
        std::string rest = restAt == std::string::npos ? "" : line.substr(restAt);
        while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t'))
            rest.pop_back();
        const auto bad = [&](std::string_view usage) {
            error = std::format("line {}: {}", at, usage);
            return std::nullopt;
        };
        std::string* single = nullptr;
        for (const auto& [name, field] : kSingleKeys)
            if (key == name)
                single = &(manifest.*field);
        std::vector<Line>* labelled = nullptr;
        for (const auto& [name, field] : kLabelledKeys)
            if (key == name)
                labelled = &(manifest.*field);
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            *single = rest;
        } else if (key == "requires") {
            manifest.requiredMenu = rest;
#ifdef PAUSEWAND_MENU_VERSION
            const auto need = versionNumbers(rest), have = versionNumbers(PAUSEWAND_MENU_VERSION);
            if (!need)
                return bad("requires <menu version>");
            if (have && *need > *have) {
                error = std::format("this game's support needs Pausewand {} or later (this one is {})", rest, PAUSEWAND_MENU_VERSION);
                return std::nullopt;
            }
#endif
        } else if (labelled) {
            Line entry;
            if (!splitLabel(rest, entry))
                return bad(key + " <label> <Lua>");
            entry.onPlayerPage = key == "playerswitch";
            labelled->push_back(std::move(entry));
        } else if (key == "mark") {
            Line entry;
            if (!splitLabel(rest, entry))
                return bad("mark <label> <icon> <Lua>");
            const std::size_t iconEnd = entry.lua.find_first_of(" \t\n");
            const std::size_t luaAt = iconEnd == std::string::npos ? std::string::npos : entry.lua.find_first_not_of(" \t\n", iconEnd);
            if (luaAt == std::string::npos)
                return bad("mark <label> <icon> <Lua>");
            manifest.marks.push_back({entry.label, entry.whole, entry.lua.substr(0, iconEnd), entry.lua.substr(luaAt)});
        } else if (key == "describe") {
            Line entry;
            if (!splitLabel(rest, entry))
                return bad("describe <row text> <its line>");
            manifest.descriptions[entry.label] = entry.lua;
        } else if (key == "paramswitch") {
            // paramswitch <label> <key>=<value>...
            Line entry;
            if (!splitLabel(rest, entry))
                return bad("paramswitch <label> <key>=<value>...");
            ParamSwitch param{entry.label, entry.whole, {}};
            std::istringstream words(entry.lua);
            for (std::string word; words >> word;) {
                const std::size_t equal = word.find('=');
                float value = 0;
                const char* digits = equal == std::string::npos ? nullptr : word.c_str() + equal + 1;
                const auto [end, failure] = digits ? std::from_chars(digits, word.c_str() + word.size(), value) : std::from_chars_result{};
                if (!digits || equal == 0 || failure != std::errc() || end != word.c_str() + word.size())
                    return bad("paramswitch <label> <key>=<value>...: " + word);
                param.values.emplace_back(word.substr(0, equal), value);
            }
            if (param.values.empty())
                return bad("paramswitch <label> <key>=<value>...");
            manifest.paramSwitches.push_back(std::move(param));
        } else if (key == "summon") {
            // summon <group> <title> <class> <soul>: the group and the title split as labels are (quoted or a word).
            Line group, title;
            if (!splitLabel(rest, group) || !splitLabel(group.lua, title))
                return bad("summon <group> <title> <class> <soul>");
            std::istringstream words(title.lua);
            Summon summon{group.label, title.label, "", "", ""};
            std::string more;
            if (!(words >> summon.entityClass >> summon.soul) || summon.soul.size() != 36)
                return bad("summon <group> <title> <class> <soul GUID> [picture]");
            words >> summon.picture;
            if (words >> more)
                return bad("summon <group> <title> <class> <soul GUID> [picture]");
            manifest.summons.push_back(std::move(summon));
        } else if (key == "levels") {
            std::istringstream words(rest);
            if (!(words >> manifest.levelMost) || manifest.levelMost <= 0 || !std::getline(words >> std::ws, manifest.levelPage))
                return bad("levels <most> <page title>");
        } else if (key == "icons") {
            std::istringstream words(rest);
            Icons icons;
            if (!(words >> icons.pak >> icons.prefix >> icons.suffix))
                return bad("icons <pak> <prefix> <suffix>");
            manifest.icons = icons;
        } else if (!manifest.engine.empty() && manifest.engine != "cryengine") {
            break; // another engine's manifest: said below, rather than its first line this parser does not know
        } else {
            return bad("unknown key " + key);
        }
    }
    if (manifest.engine != "cryengine") {
        error = "not a CryEngine manifest (engine " + manifest.engine + ")";
        return std::nullopt;
    }
    if (manifest.exe.empty()) {
        error = "no exe line";
        return std::nullopt;
    }
    if (!manifest.marks.empty() && manifest.camera.empty()) {
        error = "mark lines need a camera line";
        return std::nullopt;
    }
    if (manifest.fov.empty() != manifest.setFov.empty()) {
        error = "fov and setfov lines come together";
        return std::nullopt;
    }
    if (!manifest.levels.empty() && manifest.levelPage.empty()) {
        error = "level lines need a levels line";
        return std::nullopt;
    }
    if (manifest.position.empty() != manifest.teleport.empty()) {
        error = "position and teleport lines come together";
        return std::nullopt;
    }
    const int inventory = !manifest.carried.empty() + !manifest.catalog.empty() + !manifest.give.empty() + !manifest.remove.empty();
    if (inventory != 0 && inventory != 4) {
        error = "the inventory needs carried, catalog, give and remove lines";
        return std::nullopt;
    }
    return manifest;
}

std::optional<std::pair<int, std::string>> parseLevel(std::string_view text)
{
    const std::string_view number = text.substr(0, text.find('\t'));
    int level = 0;
    const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), level);
    if (error != std::errc() || end != number.data() + number.size())
        return std::nullopt;
    return std::pair{level, number.size() < text.size() ? std::string(text.substr(number.size() + 1)) : std::string()};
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

std::string fill(std::string lua, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values) {
        const std::string mark = "{" + name + "}";
        for (std::size_t at = lua.find(mark); at != std::string::npos; at = lua.find(mark, at + value.size()))
            lua.replace(at, mark.size(), value);
    }
    return lua;
}

} // namespace xm::cry
