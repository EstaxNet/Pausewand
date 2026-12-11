// pwcheck: a game's manifest read as its kit reads it, and its translations file beside it, without the game.
//
//     pwcheck <manifest>...
//
// For each: the engine line picks the parser (unreal4/unreal5, cryengine, redengine3, redengine4, memory); the translations line's
// file is read as the menu reads it. Prints "ok" or what is wrong; exits 1 when anything is.

#include "core/i18n.hpp"
#include "core/manifest.hpp"
#include "core/manifest_syntax.hpp"
#include "cry/manifest.hpp"
#include "memory/manifest.hpp"
#include "red3/manifest.hpp"
#include "red4/manifest.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace {

std::optional<std::string> readFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::string{std::istreambuf_iterator<char>(in), {}};
}

// A manifest's line ("engine unreal5") read by the kits' grammar, the last one winning as in the kits: its value, ""
// when none.
std::string lineValue(std::string_view text, std::string_view key)
{
    std::string error, value;
    if (const auto read = xm::syntax::lines(text, error))
        for (const xm::syntax::Line& line : *read)
            if (line.kind == key)
                value = line.rest;
    return value;
}

// The manifest parsed by its engine's kit; "" when it reads, else why not.
std::string parsed(std::string_view text, const std::string& engine)
{
    std::string error;
    bool read = false;
    if (engine == "unreal5" || engine == "unreal4") // the only ones unreal_values loads
        read = xm::parseManifest(text, error).has_value();
    else if (engine == "cryengine")
        read = xm::cry::parseManifest(text, error).has_value();
    else if (engine == "redengine3")
        read = xm::red3::parseManifest(text, error).has_value();
    else if (engine == "redengine4")
        read = xm::red4::parseManifest(text, error).has_value();
    else if (engine == "memory")
        read = xm::memory::parseManifest(text, error).has_value();
    else
        return "no kit for engine \"" + engine + "\"";
    return read ? "" : error.empty() ? "refused" : error;
}

// The translations file `name` beside the manifest read as the menu reads it; "" when it reads, else why not.
std::string translationsRead(const std::filesystem::path& folder, const std::string& name)
{
    const auto lang = readFile(folder / name);
    if (!lang)
        return "no translations file " + name;
    if (lang->empty()) // the kit loads none, and the pack is sealed without it
        return "translations file " + name + " is empty";
    std::string problems;
    xm::addTranslations(*lang, &problems);
    return problems.empty() ? "" : name + ": " + problems;
}

// One manifest and its translations; false when anything is wrong (said on stdout).
bool check(const std::filesystem::path& path)
{
    const auto text = readFile(path);
    if (!text) {
        std::printf("%s: not readable\n", path.string().c_str());
        return false;
    }
    const std::string engine = lineValue(*text, "engine");
    const std::string translations = lineValue(*text, "translations");
    bool good = true;
    for (const std::string& problem : {parsed(*text, engine), translations.empty() ? "" : translationsRead(path.parent_path(), translations)})
        if (!problem.empty()) {
            std::printf("%s: %s\n", path.string().c_str(), problem.c_str());
            good = false;
        }
    if (good)
        std::printf("%s: ok (%s)\n", path.filename().string().c_str(), engine.c_str());
    return good;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::printf("pwcheck <manifest>...\n");
        return 2;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        good = check(argv[i]) && good;
    return good ? 0 : 1;
}
