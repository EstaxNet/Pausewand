#include "red3/manifest.hpp"

#include "core/manifest.hpp" // versionNumbers

#include <algorithm>
#include <charconv>
#include <format>
#include <initializer_list>
#include <sstream>
#include <utility>

namespace xm::red3 {
namespace {

constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"game", &Manifest::game},       {"exe", &Manifest::exe},     {"engine", &Manifest::engine},
    {"version", &Manifest::supportVersion}, {"theme", &Manifest::theme}, {"translations", &Manifest::translations},
    {"build", &Manifest::build},     {"gold", &Manifest::gold},       {"speed", &Manifest::speed},       {"summon", &Manifest::summon},         {"root", &Manifest::root},         {"position", &Manifest::position}, {"world", &Manifest::world}, {"teleport", &Manifest::teleport}, {"inventory", &Manifest::inventory}, {"bindings", &Manifest::bindings},         {"texts", &Manifest::texts},     {"give", &Manifest::give}, {"remove", &Manifest::remove},
};

constexpr std::pair<std::string_view, std::vector<Line> Manifest::*> kLabelledKeys[] = {
    {"call", &Manifest::calls},     {"worldcall", &Manifest::worldCalls},
    {"toggle", &Manifest::toggles}, {"worldtoggle", &Manifest::worldToggles}, {"show", &Manifest::shows},
};

// The keys a line may repeat, each value added to its list.
constexpr std::pair<std::string_view, std::vector<std::string> Manifest::*> kListKeys[] = {
    {"itembundle", &Manifest::itemBundles}, {"itemfiles", &Manifest::itemFiles}, {"hide", &Manifest::hiddenTags},
};

// The keys whose line is a key then a value, each kept in its map; the usage said when one lacks its value.
struct PairKey {
    std::string_view key;
    std::map<std::string, std::string> Manifest::*field;
    std::string_view usage;
};
constexpr PairKey kPairKeys[] = {
    {"textlanguage", &Manifest::textLanguages, "textlanguage <menu language> <file language>"},
    {"group", &Manifest::groups, "group <category> <Group>"},
};

// A whole hexadecimal number ("54a0").
bool hexNumber(const std::string& text, unsigned& number)
{
    const auto [end, problem] = std::from_chars(text.data(), text.data() + text.size(), number, 16);
    return problem == std::errc{} && end == text.data() + text.size();
}

// The next words, one whole hexadecimal number each, into `numbers`, and nothing after them.
bool hexWords(std::istringstream& words, std::initializer_list<unsigned*> numbers)
{
    std::string word;
    for (unsigned* number : numbers)
        if (!(words >> word) || !hexNumber(word, *number))
            return false;
    return !(words >> word);
}

// The first word, or a quoted text, then the rest after spaces; false when either is missing.
bool splitFirst(const std::string& text, std::string& first, std::string& rest)
{
    std::size_t end = 0;
    if (text.starts_with('"')) {
        end = text.find('"', 1);
        if (end == std::string::npos)
            return false;
        first = text.substr(1, end - 1);
        ++end;
    } else {
        end = text.find_first_of(" \t");
        first = text.substr(0, end);
    }
    const std::size_t at = end == std::string::npos ? std::string::npos : text.find_first_not_of(" \t", end);
    rest = at == std::string::npos ? "" : text.substr(at);
    return !first.empty() && !rest.empty();
}

// A mark line after its key: label, icon, flags, then an array's path, or classes (comma-separated) maybe with a condition.
bool parseMark(const std::string& rest, MarkLine& mark)
{
    std::string after, target, word, more;
    std::istringstream words;
    if (splitFirst(rest, mark.label, after))
        words.str(after);
    bool read = static_cast<bool>(words >> mark.icon >> mark.flags >> target) &&
                mark.flags.find_first_not_of("ht-") == std::string::npos;
    if (read && words >> word) { // a condition: stored entities only
        mark.unless = word == "unless";
        read = (word == "if" || word == "unless") && (words >> mark.condition) && !(words >> more);
    }
    if (target.find('.') != std::string::npos) { // a path: an array's things, no condition
        mark.array = target;
        return read && mark.condition.empty();
    }
    for (std::size_t from = 0; read && from <= target.size();) {
        const std::size_t comma = std::min(target.find(',', from), target.size());
        mark.classes.push_back(target.substr(from, comma - from));
        read = !mark.classes.back().empty();
        from = comma + 1;
    }
    return read;
}

} // namespace

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    Manifest manifest;
    std::istringstream in{std::string(text)};
    int number = 0;
    for (std::string line; std::getline(in, line);) {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos || line.starts_with('#'))
            continue;
        const std::size_t keyEnd = line.find_first_of(" \t");
        const std::string key = line.substr(0, keyEnd);
        const std::size_t restAt = keyEnd == std::string::npos ? std::string::npos : line.find_first_not_of(" \t", keyEnd);
        std::string rest = restAt == std::string::npos ? "" : line.substr(restAt);
        while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t'))
            rest.pop_back();
        const auto bad = [&](std::string_view usage) {
            error = std::format("line {}: {}", number, usage);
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
        std::vector<std::string>* list = nullptr;
        for (const auto& [name, field] : kListKeys)
            if (key == name)
                list = &(manifest.*field);
        const PairKey* pair = nullptr;
        for (const PairKey& candidate : kPairKeys)
            if (key == candidate.key)
                pair = &candidate;
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            *single = rest;
        } else if (labelled) {
            Line entry;
            if (!splitFirst(rest, entry.label, entry.command))
                return bad(key + " <label> <command>");
            // An on / off line with one part left out: the trimmed line keeps only its " /" or "/ " (never a command).
            const bool aSwitch = key == "toggle" || key == "worldtoggle";
            if (aSwitch && (entry.command.ends_with(" /") || entry.command.starts_with("/ ") || entry.command == "/"))
                return bad(key + " <label> <on command> / <off command>: both parts needed");
            labelled->push_back(std::move(entry));
        } else if (key == "amount") {
            Line entry;
            std::string after;
            if (!splitFirst(rest, entry.label, after) || !splitFirst(after, entry.amount, entry.command))
                return bad("amount <label> <default> <command>");
            manifest.amounts.push_back(std::move(entry));
        } else if (list) {
            if (rest.empty())
                return bad(key + " <value>");
            list->push_back(rest);
        } else if (pair) {
            std::string first, second;
            if (!splitFirst(rest, first, second))
                return bad(pair->usage);
            (manifest.*(pair->field))[first] = second;
        } else if (key == "creature") {
            constexpr const char* usage = "creature <group> <name key> <alias> [picture]";
            Creature creature;
            std::string after, aliasAndPicture;
            if (!splitFirst(rest, creature.group, after) || !splitFirst(after, creature.nameKey, aliasAndPicture))
                return bad(usage);
            if (!splitFirst(aliasAndPicture, creature.alias, creature.picture))
                creature.alias = aliasAndPicture; // no picture
            if (creature.alias.empty() || creature.alias.find_first_of("'\"") != std::string::npos ||
                creature.picture.find(' ') != std::string::npos)
                return bad(usage);
            manifest.creatures.push_back(std::move(creature));
        } else if (key == "freecamera") {
            std::string getters;
            if (!splitFirst(rest, manifest.freeCamera, getters) ||
                !splitFirst(getters, manifest.freeCameraGetter, manifest.freeCameraState) ||
                manifest.freeCameraState.find(' ') != std::string::npos)
                return bad("freecamera <method> <place getter> <state getter>");
        } else if (key == "icons") {
            if (!splitFirst(rest, manifest.iconCache, manifest.iconPart) || manifest.iconPart.find(' ') != std::string::npos)
                return bad("icons <texture cache> <part of its names>");
        } else if (key == "camera") {
            std::istringstream words(rest);
            CameraLayout& camera = manifest.camera;
            if (!(words >> camera.world >> camera.getter) || !hexWords(words, {&camera.place, &camera.angles, &camera.fov}))
                return bad("camera <world> <getter> <place> <angles> <fov>, the offsets in hexadecimal");
        } else if (key == "mark") {
            MarkLine mark;
            if (!parseMark(rest, mark))
                return bad("mark <label> <icon> <flags: h, t or -> <array, or classes [if|unless <condition>]>");
            manifest.marks.push_back(std::move(mark));
        } else if (key == "holdflag") {
            HeldFlag held;
            std::string after, value;
            if (!splitFirst(rest, held.label, after) || !splitFirst(after, held.path, value) ||
                (value != "0" && value != "1"))
                return bad("holdflag <label> <path> <0|1>");
            held.value = value == "1";
            manifest.heldFlags.push_back(std::move(held));
        } else if (key == "overlayhide") {
            if (rest.empty() || rest.find(' ') != std::string::npos)
                return bad("overlayhide <getter()> or <property path>");
            manifest.overlayHides.push_back(rest);
        } else if (key == "storage") {
            std::istringstream words(rest);
            StorageLayout& storage = manifest.storage;
            if (!hexWords(words, {&storage.member, &storage.elements, &storage.count, &storage.size}) || storage.size == 0)
                return bad("storage <member> <elements> <count> <size>, in hexadecimal");
        } else if (key == "health") {
            std::istringstream words(rest);
            HealthLayout& health = manifest.health;
            if (!(words >> health.manager >> health.stats >> health.kind) ||
                !hexWords(words, {&health.size, &health.current, &health.most, &health.kindAt}) || health.size == 0)
                return bad("health <manager> <stats> <kind> <size> <current> <most> <kind at>, the last four in "
                           "hexadecimal");
        } else if (key == "items") {
            // Four hexadecimal numbers, each whole: the array's offset, an item's size, its name's and quantity's offsets.
            ItemLayout layout;
            std::istringstream words(rest);
            if (!hexWords(words, {&layout.array, &layout.size, &layout.name, &layout.quantity}) || layout.size == 0)
                return bad("items <array offset> <item size> <name offset> <quantity offset>, in hexadecimal");
            manifest.items = layout;
        } else if (key == "describe") {
            std::string row, said;
            if (!splitFirst(rest, row, said))
                return bad("describe <row text> <its line>");
            manifest.descriptions[row] = said;
        } else if (key == "requires") {
            manifest.requiredMenu = rest;
            if (!versionNumbers(rest))
                return bad("requires <menu version>");
            if (error = newerMenuNeeded(rest); !error.empty())
                return std::nullopt;
        } else {
            return bad("unknown line " + key);
        }
    }
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "redengine3") {
        error = "a REDengine 3 manifest needs game, exe and engine redengine3";
        return std::nullopt;
    }
    const int placeLines = !manifest.position.empty() + !manifest.world.empty() + !manifest.teleport.empty();
    if (placeLines != 0 && (placeLines != 3 || manifest.root.empty())) {
        error = "saved positions need position, world and teleport together, and the root line";
        return std::nullopt;
    }
    // Lines that would show nothing without others: said here rather than a page or a value left out without a word.
    if (!manifest.heldFlags.empty() && manifest.root.empty()) {
        error = "holdflag lines need the root line: the game's object their paths start from";
        return std::nullopt;
    }
    if (!manifest.remove.empty() && manifest.inventory.empty()) {
        error = "the remove line needs the inventory line: it acts on the Inventory page";
        return std::nullopt;
    }
    if (!manifest.inventory.empty() && (manifest.root.empty() || manifest.items.size == 0 || !manifest.catalog())) {
        error = "the inventory line needs the root and items lines, and the Add items lines (its names)";
        return std::nullopt;
    }
    if (manifest.items.size == 0 &&
        std::ranges::any_of(manifest.shows, [](const Line& show) { return show.command.find('#') != std::string::npos; })) {
        error = "a show line counting an item (#) needs the items line";
        return std::nullopt;
    }
    if (manifest.summon.empty() != manifest.creatures.empty() || (!manifest.summon.empty() && manifest.texts.empty())) {
        error = "the Summon page needs summon, creature and texts lines together";
        return std::nullopt;
    }
    if (!manifest.freeCamera.empty() && (manifest.root.empty() || manifest.freeCameraGetter.empty())) {
        error = "freecamera <method> <place getter> <state getter>, with the root line: the game's object holding the camera";
        return std::nullopt;
    }
    if (!manifest.marks.empty() && (manifest.root.empty() || manifest.camera.world.empty())) {
        error = "mark lines need the root and camera lines";
        return std::nullopt;
    }
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return !mark.classes.empty(); }) && manifest.storage.size == 0) {
        error = "mark lines of classes need the storage line";
        return std::nullopt;
    }
    if (std::ranges::any_of(manifest.marks, [](const MarkLine& mark) { return mark.condition.ends_with("#*"); }) && manifest.items.size == 0) {
        error = "mark lines of an inventory's condition (#*) need the items line";
        return std::nullopt;
    }
    if (!manifest.shows.empty() && manifest.root.empty()) {
        error = "show lines need the root line: the game's object their paths start from";
        return std::nullopt;
    }
    // The texts alone serve the Summon page too.
    const bool anyCatalog = !manifest.itemBundles.empty() || !manifest.itemFiles.empty() || !manifest.give.empty();
    if (anyCatalog && !manifest.catalog()) {
        error = "the Add items page needs itembundle, itemfiles, texts and give together";
        return std::nullopt;
    }
    return manifest;
}

std::string fill(std::string command, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values)
        for (std::size_t at; (at = command.find("{" + name + "}")) != std::string::npos;)
            command.replace(at, name.size() + 2, value);
    return command;
}

namespace {
constexpr std::string_view kOnOff = " / "; // "addfact('x') / removefact('x')"
}

// A command given {on} is never split: a " / " in it is the game's (a division).
std::string toggleCommand(const std::string& command, bool on)
{
    if (command.find("{on}") != std::string::npos)
        return fill(command, {{"on", on ? "true" : "false"}});
    if (const std::size_t split = command.rfind(kOnOff); split != std::string::npos) // the last: the on part may divide
        return on ? command.substr(0, split) : command.substr(split + kOnOff.size());
    return command;
}

std::vector<std::string> commands(const std::string& text)
{
    constexpr std::string_view kThen = "; ";
    std::vector<std::string> out;
    for (std::size_t start = 0;;) {
        const std::size_t end = text.find(kThen, start);
        if (std::string one = text.substr(start, end - start); !one.empty())
            out.push_back(std::move(one));
        if (end == std::string::npos)
            return out;
        start = end + kThen.size();
    }
}

bool setsState(const std::string& command)
{
    return command.find("{on}") != std::string::npos || command.find(kOnOff) != std::string::npos;
}

} // namespace xm::red3
