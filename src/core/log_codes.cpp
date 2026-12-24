// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/log_codes.hpp"

#include <algorithm>
#include <array>

namespace xm {
namespace {

constexpr std::array<std::string_view, 4> kEngines{"REDengine", "CryEngine", "DirectX", "Direct3D"};
constexpr std::array<std::string_view, 6> kFiles{".pwpack", ".manifest", ".theme", ".lang", ".dll", ".exe"};
constexpr std::size_t kMixedLength = 8;       // letters and digits mixed: an identifier from there on ("1a2b3c4d")
constexpr std::size_t kErrorLength = 10;      // "0xC0000005", "0x80070005"
constexpr std::size_t kShortestAddress = 5;   // "0x190": shorter is a small value
constexpr std::size_t kInstanceDigits = 9;    // an Unreal object made in play ends so: "Foe_C_2147435026"
constexpr std::size_t kLinkedLength = 8;      // an executable's build (core/build.hpp) begins so: "1A2B3C4D-123456789"

// ASCII only, whatever the locale: a title in another script is bytes above 127, kept as they are.
bool upper(char c) { return c >= 'A' && c <= 'Z'; }
bool lower(char c) { return c >= 'a' && c <= 'z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool inWord(char c) { return upper(c) || lower(c) || digit(c) || c == '_'; }

bool technical(std::string_view word)
{
    if (std::ranges::find(kEngines, word) != kEngines.end())
        return false;
    const bool small = std::ranges::any_of(word, lower), digits = std::ranges::any_of(word, digit);
    const bool letters = small || std::ranges::any_of(word, upper);
    return (letters && word.contains('_')) || (small && std::ranges::any_of(word.substr(1), upper)) ||
           (letters && digits && word.size() >= kMixedLength);
}

// Whether `word`, a number in "0x", is an address: neither a small value nor a Windows error.
bool address(std::string_view word)
{
    if (word.size() < kShortestAddress)
        return false;
    return word.size() != kErrorLength || (word[2] != 'C' && word[2] != 'c' && word[2] != '8'); // an NTSTATUS, an HRESULT
}

// Whether `word`, with what comes after it, is an executable's build: which update of the game a player has.
bool build(std::string_view word, std::string_view after)
{
    return word.size() == kLinkedLength && std::ranges::all_of(word, [](char c) { return digit(c) || (c >= 'A' && c <= 'F'); }) &&
           after.size() > 1 && after[0] == '-' && digit(after[1]);
}

// Whether what comes after a word makes it one of kFiles: the whole extension ("Game.exe", not "Name.execute").
bool fileName(std::string_view after)
{
    return std::ranges::any_of(kFiles, [&](std::string_view file) {
        return after.starts_with(file) && (after.size() == file.size() || !inWord(after[file.size()]));
    });
}

// `word` without the number an object made in play ends with: another one at each session, so a code of the whole word
// would be read back by no one.
std::string_view withoutInstance(std::string_view word)
{
    const std::size_t line = word.find_last_not_of("0123456789");
    return line != std::string_view::npos && line > 0 && word[line] == '_' && word.size() - line - 1 >= kInstanceDigits ? word.substr(0, line)
                                                                                                                        : word;
}

} // namespace

std::string coded(std::string_view text, const std::function<std::string(std::string_view)>& code)
{
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = at;
        while (end < text.size() && inWord(text[end]))
            ++end;
        if (end == at) {
            out += text[at++];
            continue;
        }
        const std::string_view word = text.substr(at, end - at), after = text.substr(end);
        const bool hex = word.size() > 2 && word[0] == '0' && (word[1] == 'x' || word[1] == 'X');
        if (hex)
            out += address(word) ? "0x?" : word;
        else if (technical(word) && !build(word, after) && !fileName(after)) {
            const std::string_view name = withoutInstance(word);
            out += code(name);
            out += word.substr(name.size());
        } else
            out += word;
        at = end;
    }
    return out;
}

} // namespace xm
