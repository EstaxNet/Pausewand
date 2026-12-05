#include "red3/manifest.hpp"

#include "core/manifest.hpp" // versionNumbers

#include <format>
#include <sstream>
#include <utility>

namespace xm::red3 {
namespace {

constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"game", &Manifest::game},       {"exe", &Manifest::exe},     {"engine", &Manifest::engine},
    {"version", &Manifest::supportVersion}, {"theme", &Manifest::theme}, {"translations", &Manifest::translations},
    {"build", &Manifest::build},     {"gold", &Manifest::gold},
};

constexpr std::pair<std::string_view, std::vector<Line> Manifest::*> kLabelledKeys[] = {
    {"call", &Manifest::calls},     {"worldcall", &Manifest::worldCalls},
    {"toggle", &Manifest::toggles}, {"worldtoggle", &Manifest::worldToggles},
};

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
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            *single = rest;
        } else if (labelled) {
            Line entry;
            if (!splitFirst(rest, entry.label, entry.command))
                return bad(key + " <label> <command>");
            labelled->push_back(std::move(entry));
        } else if (key == "amount") {
            Line entry;
            std::string after;
            if (!splitFirst(rest, entry.label, after) || !splitFirst(after, entry.amount, entry.command))
                return bad("amount <label> <default> <command>");
            manifest.amounts.push_back(std::move(entry));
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
    return manifest;
}

std::string fill(std::string command, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values)
        for (std::size_t at; (at = command.find("{" + name + "}")) != std::string::npos;)
            command.replace(at, name.size() + 2, value);
    return command;
}

} // namespace xm::red3
