#include "red3/image.hpp"

#include <cstring>
#include <string>

namespace xm::red3 {
namespace {

const IMAGE_NT_HEADERS* headersOf(const std::uint8_t* base)
{
    return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}

} // namespace

Image game()
{
    auto base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    return {base, headersOf(base)->OptionalHeader.SizeOfImage};
}

std::vector<Span> sections(const Image& image, DWORD flags)
{
    const IMAGE_NT_HEADERS* nt = headersOf(image.base);
    auto section = IMAGE_FIRST_SECTION(nt);
    std::vector<Span> found;
    for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section)
        if ((section->Characteristics & flags) == flags && !(section->Characteristics & IMAGE_SCN_MEM_DISCARDABLE))
            found.push_back({image.base + section->VirtualAddress, section->Misc.VirtualSize});
    return found;
}

const std::uint8_t* findBytes(const Image& image, std::string_view bytes)
{
    for (const Span& span : sections(image, IMAGE_SCN_MEM_READ))
        for (std::size_t i = 0; i + bytes.size() <= span.size; ++i)
            if (span.from[i] == static_cast<std::uint8_t>(bytes[0]) && std::memcmp(span.from + i, bytes.data(), bytes.size()) == 0)
                return span.from + i;
    return nullptr;
}

// The virtual table of a class, from its MSVC type name (".?AVCR4GameEngine@@"): type descriptor, then the complete object
// locator naming it, then the table that points to that locator, just before its first slot.
void** vtableOf(const Image& image, std::string_view mangled)
{
    const std::string name = std::string(mangled) + '\0';
    const std::uint8_t* text = findBytes(image, name);
    if (!text)
        return nullptr;
    const auto descriptor = static_cast<std::uint32_t>(text - 0x10 - image.base);
    const std::vector<Span> data = sections(image, IMAGE_SCN_MEM_READ);
    for (const Span& span : data)
        for (std::size_t i = 0; i + 24 <= span.size; i += 4) {
            std::uint32_t locator[6];
            std::memcpy(locator, span.from + i, sizeof locator);
            const auto self = static_cast<std::uint32_t>(span.from + i - image.base);
            // The class's own table only (offset 0 in the object): a base's table of a multiple inheritance has other
            // slots.
            if (locator[0] != 1 || locator[1] != 0 || locator[3] != descriptor || locator[5] != self)
                continue;
            const auto address = reinterpret_cast<std::uintptr_t>(span.from + i);
            for (const Span& tables : data)
                for (std::size_t j = 0; j + 8 <= tables.size; j += 8) {
                    std::uintptr_t value;
                    std::memcpy(&value, tables.from + j, 8);
                    if (value == address)
                        return reinterpret_cast<void**>(const_cast<std::uint8_t*>(tables.from + j + 8));
                }
        }
    return nullptr;
}

} // namespace xm::red3
