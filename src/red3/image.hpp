// REDengine 3: the game's executable as it is loaded, read in place: its sections, texts and virtual tables.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace xm::red3 {

struct Image {
    const std::uint8_t* base = nullptr;
    std::size_t size = 0;
};

struct Span {
    const std::uint8_t* from;
    std::size_t size;
};

// The game's executable.
Image game();

// The image's sections with all of `flags` (IMAGE_SCN_MEM_READ, ..._EXECUTE): only those are read, never the gaps
// between them.
std::vector<Span> sections(const Image& image, DWORD flags);

// The first place of these bytes in the readable sections; null if none.
const std::uint8_t* findBytes(const Image& image, std::string_view bytes);

// The virtual table of a class, from its MSVC type name (".?AVCR4GameEngine@@"); null if not found.
void** vtableOf(const Image& image, std::string_view mangled);

} // namespace xm::red3
