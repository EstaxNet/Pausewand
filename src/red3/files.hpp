#pragma once

// REDengine 3's own files, read where the game keeps them: its bundles (the packed files of content/), its texts
// (<language>.w3strings) and its item definitions (the XML in its bundles). Read at run time from the game's folder, so
// that nothing of the game is shipped, and a game update is followed.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xm::red3 {

// The names of a bundle's files that contain `part` and end with `suffix` ("gameplay\items", ".xml"); empty when the
// bundle cannot be read.
// Each of them with its content, unpacked (stored, or zlib; one packed otherwise, or too large, is left out). The table
// is read once.
std::vector<std::pair<std::string, std::string>> bundleFiles(const std::filesystem::path& bundle, std::string_view part,
                                                             std::string_view suffix);

// A key name's hash, as the texts file indexes it: 31 * h + c over its lowercase UTF-16.
std::uint32_t keyHash(std::string_view key);

// A texts file: each key name's hash to its text, in UTF-8; empty when it cannot be read.
std::unordered_map<std::uint32_t, std::string> readTexts(const std::filesystem::path& file);

struct ItemDefinition {
    std::string name;           // what the console's additem takes
    std::string category;       // "steelsword", "potion"...
    std::string titleKey;       // localisation_key_name
    std::string descriptionKey; // localisation_key_description
    std::string icon;           // icon_path
    std::vector<std::string> tags;
};

// The items an item definitions file (XML) defines.
std::vector<ItemDefinition> itemDefinitions(std::string_view xml);

} // namespace xm::red3
