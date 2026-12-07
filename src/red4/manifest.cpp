#include "red4/manifest.hpp"

#include "core/manifest.hpp" // versionNumbers, newerMenuNeeded
#include "core/manifest_syntax.hpp"

#include <array>
#include <sstream>
#include <utility>

namespace xm::red4 {
namespace {

constexpr std::pair<std::string_view, std::string Manifest::*> kSingleKeys[] = {
    {"game", &Manifest::game},       {"exe", &Manifest::exe},
    {"engine", &Manifest::engine},   {"version", &Manifest::supportVersion},
    {"theme", &Manifest::theme},     {"translations", &Manifest::translations},
    {"build", &Manifest::build},     {"addresses", &Manifest::addresses},
    {"gold", &Manifest::gold},
};

// Every call of a row read, so that a manifest's mistake is said when it is read rather than when the row is used.
bool callsRead(const std::string& text, std::string& error)
{
    const std::vector<std::string> all = calls(text);
    if (all.empty()) {
        error = "no call";
        return false;
    }
    for (const std::string& one : all)
        if (!parseCall(one, error))
            return false;
    return true;
}

std::string trimmed(std::string_view text)
{
    const std::size_t first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return {};
    return std::string(text.substr(first, text.find_last_not_of(" \t") - first + 1));
}

bool identifier(std::string_view text)
{
    if (text.empty())
        return false;
    for (const char c : text)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_'))
            return false;
    return !std::isdigit(static_cast<unsigned char>(text.front()));
}

} // namespace

std::optional<Manifest> parseManifest(std::string_view text, std::string& error)
{
    const auto read = syntax::lines(text, error);
    if (!read)
        return std::nullopt;
    Manifest manifest;
    for (const syntax::Line& line : *read) {
        const std::string& key = line.kind;
        const std::string& rest = line.rest;
        const auto bad = [&](std::string_view usage) {
            error = syntax::at(line.number, usage);
            return std::nullopt;
        };
        std::string why; // what the grammar refused in a row, said after the line's usage
        const auto said = [&](std::string usage) { return bad(why.empty() ? usage : usage + ": " + why); };
        std::string* single = nullptr;
        for (const auto& [name, field] : kSingleKeys)
            if (key == name)
                single = &(manifest.*field);
        if (single) {
            if (rest.empty())
                return bad(key + " needs a value");
            if (key == "gold" && !callsRead(rest, why))
                return said("gold <call>");
            *single = rest;
        } else if (key == "button") {
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, why);
            if (!row || !syntax::onlyKnown(*row, {}, {}, why) || !callsRead(row->payload, why))
                return said("button [world] <label> <call>");
            (row->page == syntax::Page::World ? manifest.worldCalls : manifest.calls).push_back({row->label, row->payload, {}});
        } else if (key == "switch") {
            constexpr std::string_view kOnOff = " / ";
            const auto row = syntax::row(rest, syntax::Pages::PlayerOrWorld, why);
            const std::size_t split = row ? row->payload.find(kOnOff) : std::string::npos;
            if (!row || !syntax::onlyKnown(*row, {}, {}, why) || split == std::string::npos ||
                !callsRead(row->payload.substr(0, split), why) || !callsRead(row->payload.substr(split + kOnOff.size()), why))
                return said("switch [world] <label> <on calls> / <off calls>");
            (row->page == syntax::Page::World ? manifest.worldToggles : manifest.toggles)
                .push_back({row->label, row->payload.substr(0, split), {}, row->payload.substr(split + kOnOff.size())});
        } else if (key == "amount") {
            const auto row = syntax::row(rest, syntax::Pages::Player, why);
            if (!row || !syntax::onlyKnown(*row, {"default"}, {}, why) || row->option("default").empty() ||
                !callsRead(row->payload, why))
                return said("amount <label> default=<amount> <call>");
            manifest.amounts.push_back({row->label, row->payload, row->option("default")});
        } else if (key == "describe") {
            std::string row, explanation;
            if (!syntax::firstWord(rest, row, explanation) || explanation.empty())
                return bad("describe <row text> <its line>");
            manifest.descriptions[row] = explanation;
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
    if (manifest.game.empty() || manifest.exe.empty() || manifest.engine != "redengine4" || manifest.addresses.empty()) {
        error = "a REDengine 4 manifest needs game, exe, engine redengine4 and addresses";
        return std::nullopt;
    }
    return manifest;
}

std::optional<Call> parseCall(std::string_view text, std::string& error)
{
    const std::string call = trimmed(text);
    const std::size_t open = call.find('(');
    if (open == std::string::npos || !call.ends_with(")")) {
        error = "a call is [<receiver>.]<Function>(<arguments>): " + call;
        return std::nullopt;
    }
    Call out;
    const std::string target = trimmed(std::string_view(call).substr(0, open));
    const std::size_t dot = target.rfind('.');
    out.function = dot == std::string::npos ? target : target.substr(dot + 1);
    out.receiver = dot == std::string::npos ? "" : target.substr(0, dot);
    if (!identifier(out.function) || (dot != std::string::npos && !identifier(out.receiver))) {
        error = "a call's receiver and function are names: " + call;
        return std::nullopt;
    }
    const std::string_view inside = std::string_view(call).substr(open + 1, call.size() - open - 2);
    if (trimmed(inside).empty())
        return out;
    std::string argument;
    bool quoted = false, wasQuoted = false;
    const auto finish = [&]() {
        std::string value = wasQuoted ? argument : trimmed(argument);
        if (!wasQuoted && value.empty())
            return false;
        out.arguments.push_back(std::move(value));
        argument.clear();
        wasQuoted = false;
        return true;
    };
    for (const char c : inside) {
        if (c == '"') {
            if (!quoted && !trimmed(argument).empty())
                break; // a quote inside a word: refused below
            if (!quoted)
                argument.clear();
            quoted = !quoted;
            wasQuoted = true;
        } else if (c == ',' && !quoted) {
            if (!finish()) {
                error = "an empty argument: " + call;
                return std::nullopt;
            }
        } else if (quoted || !wasQuoted || c == ' ' || c == '\t') {
            if (quoted || !wasQuoted)
                argument += c;
        } else {
            error = "text after a quoted argument: " + call;
            return std::nullopt;
        }
    }
    if (quoted) {
        error = "a quote not closed: " + call;
        return std::nullopt;
    }
    if (!finish()) {
        error = "an empty argument: " + call;
        return std::nullopt;
    }
    return out;
}

std::vector<std::string> calls(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream lines(text); // a continuation line is a call of its own
    for (std::string line; std::getline(lines, line);) {
        bool quoted = false;
        std::string current;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '"')
                quoted = !quoted;
            if (!quoted && line[i] == ';') {
                if (std::string one = trimmed(current); !one.empty())
                    out.push_back(std::move(one));
                current.clear();
                continue;
            }
            current += line[i];
        }
        if (std::string one = trimmed(current); !one.empty())
            out.push_back(std::move(one));
    }
    return out;
}

std::string fill(std::string text, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values)
        for (std::size_t at; (at = text.find("{" + name + "}")) != std::string::npos;)
            text.replace(at, name.size() + 2, value);
    return text;
}

std::uint64_t nameHash(std::string_view name)
{
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char c : name)
        h = (h ^ c) * 0x100000001B3ull;
    return h;
}

std::uint64_t tweakDbId(std::string_view name)
{
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char c : name)
        crc = table[(crc ^ c) & 0xFF] ^ (crc >> 8);
    return static_cast<std::uint64_t>(static_cast<std::uint32_t>(~crc)) | (static_cast<std::uint64_t>(name.size() & 0xFF) << 32);
}

} // namespace xm::red4
