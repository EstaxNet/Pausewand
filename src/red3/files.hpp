// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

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

// A texture of the texture cache (content/texture.cache): where its first level lies, its size and format.
struct Texture {
    std::uint64_t offset = 0;      // of its data in the cache
    std::uint32_t packedSize = 0;  // the data's bytes
    std::uint32_t size = 0;        // unpacked
    int width = 0, height = 0;
    std::uint16_t format = 0;      // 0x408 BC3, 0x40D BC2, 0x3FD 8-bit RGBA; others not read
};

// The textures of a texture cache whose name contains `part`, each by the rest of its name after it, lowercase, with
// backslashes ("gui_new\" gives "icons\inventory\armors\armor-01.png"); empty when the cache cannot be read. The first
// of two of the same rest kept.
std::unordered_map<std::string, Texture> textureIndex(const std::filesystem::path& cache, std::string_view part);

// A texture's first level as 8-bit RGBA, rows packed; empty with `error` when it cannot be read or its format is not.
std::vector<std::uint8_t> texturePixels(const std::filesystem::path& cache, const Texture& texture, std::string& error);

// A pin of a hub's map pins resource (game\hub_pins\<world>.w2em, a CR2W file of SEntityMapPinInfo): its entity's
// name, its kind ("RoadSign", "Harbor"...), and where it lies: its fast travel waypoint when it has one, else itself.
struct MapPin {
    std::string name, type;
    double x = 0, y = 0, z = 0;
};

// The pins of such a resource's bytes; empty when they cannot be read.
std::vector<MapPin> mapPins(const std::string& cr2w);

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
    std::string price;                  // what a merchant pays, its price attribute ("" without)
    std::vector<std::string> abilities; // its base abilities, by name: its weight is one of theirs (abilityWeights)
};

// The items an item definitions file (XML) defines.
std::vector<ItemDefinition> itemDefinitions(std::string_view xml);

// The weight each ability of an item definitions file gives ("Light armor 01 _Stats" -> "1.5"), the abilities without
// one left out.
std::unordered_map<std::string, std::string> abilityWeights(std::string_view xml);

} // namespace xm::red3
