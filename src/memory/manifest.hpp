#pragma once

// The manifest of a game read through its memory: values found from the executable's own code (a signature leading to
// a global's address), then followed through pointers. For an engine without names to read (no reflection, no console).
//
//     game My Game
//     exe MyGame.exe
//     engine memory
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> <label> [options] <payload>.
//
//     base <name> [disp=<n>] [next=<n>] <signature>   a global's address, found from code that reads it: the
//                                       signature's first match in the executable ("48 8B 05 ?? ?? ?? ?? 48 85 C0",
//                                       ?? any byte), the 32-bit displacement at disp bytes into it (3 by default)
//                                       added to the match's address plus next (7 by default: the instruction's end)
//     hold <label> <place> <byte:<n>|int:<n>|float:<x>>   a switch on the Player page keeping that value there while
//                                       on (one byte, or four), written again a few times a second (a load remakes
//                                       it); the game's own given back when off
//     show <label> <byte|int|float> <place>   a value shown at the top of the Player page
//     amount <label> default=<n> <place>   an amount typed on the Player page, added to the int there at each Enter
//                                       (a negative one takes away; never below 0)
//     describe <row text> <line>        an explanation under that row
//     section <title> <row text>...     those rows under a heading the player opens and closes
//
// A place: a base's name, maybe plus a hexadecimal offset ("Flags+C": the global itself, 12 bytes on), then
// hexadecimal offsets, each read through a pointer: "Data 8 6C" reads the pointer at Data, the one 8 bytes into what
// it points at, and stops 0x6C bytes into that.
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include "core/manifest_syntax.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::memory {

constexpr int kDefaultDisplacement = 3; // "48 8B 05 <disp32>": a mov from a global, its displacement after 3 bytes
constexpr int kDefaultNext = 7;         // and its end, where the displacement counts from

struct Base {
    std::string name;
    std::string signature;
    int displacement = kDefaultDisplacement;
    int next = kDefaultNext;
};

// Where a value lies: a base's address plus offset, then each hop read through a pointer and added to.
struct Place {
    std::string base;
    std::uint32_t offset = 0;
    std::vector<std::uint32_t> hops;
};

enum class Kind { Byte, Int, Float };
constexpr std::size_t sizeOf(Kind kind)
{
    return kind == Kind::Byte ? 1 : 4;
}

struct Hold {
    std::string label;
    Place place;
    Kind kind = Kind::Byte;
    std::uint32_t value = 0; // its bits (a float's too)
};

struct Show {
    std::string label;
    Kind kind = Kind::Int;
    Place place;
};

struct Amount {
    std::string label;
    std::string amount; // its default, as written
    Place place;
};

struct Manifest {
    std::string game, exe, engine, supportVersion, theme, translations, build, requiredMenu;
    std::vector<Base> bases;
    std::vector<Hold> holds;
    std::vector<Show> shows;
    std::vector<Amount> amounts;
    std::map<std::string, std::string> descriptions; // describe lines: row text -> its line
    std::vector<syntax::Section> sections;
};

// The manifest, or none with `error` ("line 4: ..."): an unknown line, a row missing its parts, a signature that does
// not read, a place naming no base line.
std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// The address a place leads to: `start` (its base's address) plus its offset, then for each hop the pointer read
// there plus the hop. None when a read fails or a pointer is null (the game has not made the object yet).
std::optional<std::uintptr_t> follow(std::uintptr_t start, const Place& place,
                                     const std::function<std::optional<std::uintptr_t>(std::uintptr_t)>& readPointer);

// A base's address from its signature's match at `match`, given the displacement read there (base.displacement in).
constexpr std::uintptr_t baseAddress(std::uintptr_t match, const Base& base, std::int32_t displacement)
{
    return match + static_cast<std::uintptr_t>(base.next) + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(displacement));
}

} // namespace xm::memory
