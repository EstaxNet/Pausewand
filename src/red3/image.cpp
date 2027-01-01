// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red3/image.hpp"

#include "core/executable.hpp"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>

namespace {

constexpr std::ptrdiff_t kRegistrationBytes = 0x40; // from the stub's address to the name, in a registration
constexpr int kPointerBytes = sizeof(void*);
constexpr std::ptrdiff_t kStubBytes = 0xA0;         // a native stub's parameter reading, before its call

} // namespace

namespace xm::red3 {

Image game()
{
    const auto [first, last] = executable::extent(executable::base());
    return {reinterpret_cast<const std::uint8_t*>(first), last - first};
}

std::vector<Span> sections(const Image& image, DWORD flags)
{
    std::vector<Span> found;
    for (const IMAGE_SECTION_HEADER& section : executable::sections(reinterpret_cast<std::uintptr_t>(image.base)))
        if ((section.Characteristics & flags) == flags && !(section.Characteristics & IMAGE_SCN_MEM_DISCARDABLE))
            found.push_back({image.base + section.VirtualAddress, section.Misc.VirtualSize});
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

bool inCode(const Image& image, const std::uint8_t* at)
{
    for (const Span& code : sections(image, IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ))
        if (at >= code.from && at < code.from + code.size)
            return true;
    return false;
}

bool replaceSlot(void** table, int slot, const void* ours)
{
    DWORD protection;
    if (!VirtualProtect(table + slot, sizeof(void*), PAGE_READWRITE, &protection))
        return false;
    table[slot] = const_cast<void*>(ours);
    VirtualProtect(table + slot, sizeof(void*), protection, &protection);
    return true;
}

const std::uint8_t* firstReference(const Image& image, const std::uint8_t* target)
{
    for (const Span& code : sections(image, IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ))
        for (const std::uint8_t* p = code.from + 1; p + 4 <= code.from + code.size; ++p) {
            std::int32_t rel;
            std::memcpy(&rel, p, 4);
            if (p + 4 + rel == target && (p[-1] & 0xC7) == 0x05)
                return p;
        }
    return nullptr;
}

namespace {

// A type's descriptor, from its name, which it holds after two pointers; its place in the image, 0 if none.
std::uint32_t typeDescriptor(const Image& image, std::string_view mangled)
{
    const std::uint8_t* text = findBytes(image, std::string(mangled) + '\0');
    return text ? static_cast<std::uint32_t>(text - 2 * kPointerBytes - image.base) : 0;
}

// Where a base lies in an object of a class, as the class's hierarchy tells it (MSVC's RTTI: the hierarchy's count of bases
// and their list, each with its type and its offset); nothing if it is none of its bases.
std::optional<std::uint32_t> baseOffset(const Image& image, std::uint32_t hierarchy, std::uint32_t base)
{
    const auto read = [&](std::uint32_t at) {
        std::uint32_t value = 0;
        if (at <= image.size - sizeof value)
            std::memcpy(&value, image.base + at, sizeof value);
        return value;
    };
    constexpr std::uint32_t kMostBases = 64;
    const std::uint32_t count = std::min(read(hierarchy + 8), kMostBases), list = read(hierarchy + 12);
    for (std::uint32_t i = 0; i < count; ++i)
        if (const std::uint32_t entry = read(list + 4 * i); read(entry) == base)
            return read(entry + 8);
    return std::nullopt;
}

} // namespace

// Its type descriptor, then the complete object locator naming it, then the table that points to that locator, just before
// its first slot.
void** vtableOf(const Image& image, std::string_view mangled, std::string_view base)
{
    const std::uint32_t descriptor = typeDescriptor(image, mangled), baseDescriptor = base.empty() ? 0 : typeDescriptor(image, base);
    if (!descriptor || (!base.empty() && !baseDescriptor))
        return nullptr;
    const std::vector<Span> data = sections(image, IMAGE_SCN_MEM_READ);
    for (const Span& span : data)
        for (std::size_t i = 0; i + 24 <= span.size; i += 4) {
            std::uint32_t locator[6];
            std::memcpy(locator, span.from + i, sizeof locator);
            const auto self = static_cast<std::uint32_t>(span.from + i - image.base);
            if (locator[0] != 1 || locator[3] != descriptor || locator[5] != self)
                continue;
            // One table only, the class's own (offset 0 in the object) or that base's: with several, each has its own slots.
            if (locator[1] != (baseDescriptor ? baseOffset(image, locator[4], baseDescriptor) : 0u))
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

namespace {

// The offset right after the first `opcode` in a stub's first kStubBytes that is one: not negative, a multiple of `step`
// (the size of what is there). Nothing if none.
std::optional<std::uint32_t> stubOffset(const std::uint8_t* stub, std::initializer_list<std::uint8_t> opcode, std::int32_t step)
{
    for (const std::uint8_t* p = stub; p && p + opcode.size() + 4 <= stub + kStubBytes; ++p) {
        if (!std::equal(opcode.begin(), opcode.end(), p))
            continue;
        std::int32_t operand;
        std::memcpy(&operand, p + opcode.size(), 4);
        if (operand >= 0 && operand % step == 0)
            return static_cast<std::uint32_t>(operand);
    }
    return std::nullopt;
}

} // namespace

const std::uint8_t* nativeStub(const Image& image, std::string_view name)
{
    // The name's own text: zero before and after it (not the end of a longer name).
    const std::string text = std::string(name) + '\0';
    const std::uint8_t* found = nullptr;
    for (const Span& span : sections(image, IMAGE_SCN_MEM_READ))
        for (std::size_t i = 1; !found && i + text.size() <= span.size; ++i)
            if (span.from[i - 1] == 0 && std::memcmp(span.from + i, text.data(), text.size()) == 0)
                found = span.from + i;
    const std::uint8_t* use = found ? firstReference(image, found) : nullptr;
    // Its registration: the stub's address loaded just before the name ("lea rax, [stub]"), within kRegistrationBytes;
    // the closest one, looked for backwards: registrations follow one another, the method before's may be in reach.
    for (const std::uint8_t* p = use ? use - 7 : nullptr; p && p >= use - kRegistrationBytes; --p)
        if (p[0] == 0x48 && p[1] == 0x8D && p[2] == 0x05) {
            std::int32_t rel;
            std::memcpy(&rel, p + 3, 4);
            if (inCode(image, p + 7 + rel))
                return p + 7 + rel;
        }
    return nullptr;
}

std::optional<int> nativeSlot(const Image& image, std::string_view name)
{
    // The stub: its parameters read, then the object's virtual function called ("call [rax+disp32]").
    const auto offset = stubOffset(nativeStub(image, name), {0xFF, 0x90}, kPointerBytes);
    return offset ? std::optional(static_cast<int>(*offset) / kPointerBytes) : std::nullopt;
}

std::optional<std::uint32_t> nativeMember(const Image& image, std::string_view name)
{
    // A getter's stub: the first member it reads from the object (rcx), into any register, a pointer ("mov rax,
    // [rcx+disp32]", "mov r10, [rcx+disp32]": REX.W, 8B, ModRM of mod 10 and r/m rcx) or a bool ("movzx eax, byte ptr
    // [rcx+disp32]").
    constexpr std::uint8_t kRexW = 0x48, kRexWR = 0x4C;           // 64-bit operand; and a register r8 to r15
    constexpr std::uint8_t kMovLoad = 0x8B;                       // mov reg, r/m
    constexpr std::uint8_t kTwoBytes = 0x0F, kMovzxByte = 0xB6;   // movzx reg, byte r/m
    constexpr std::uint8_t kModRmRcxDisp32 = 0x81, kModRmNoReg = 0xC7; // ModRM [rcx+disp32]; its mask without the register
    constexpr std::size_t kDisp32At = 3, kInstructionBytes = 7;
    const std::uint8_t* stub = nativeStub(image, name);
    for (const std::uint8_t* p = stub; p && p + kInstructionBytes <= stub + kStubBytes; ++p) {
        const bool load = (p[0] == kRexW || p[0] == kRexWR) && p[1] == kMovLoad && (p[2] & kModRmNoReg) == kModRmRcxDisp32;
        const bool flag = p[0] == kTwoBytes && p[1] == kMovzxByte && p[2] == kModRmRcxDisp32;
        std::int32_t offset;
        std::memcpy(&offset, p + kDisp32At, sizeof offset);
        if ((load || flag) && offset >= 0)
            return static_cast<std::uint32_t>(offset);
    }
    return std::nullopt;
}

std::optional<SystemPlace> nativeSystem(const Image& image, std::string_view name)
{
    const std::uint8_t* stub = nativeStub(image, name);
    const auto array = stubOffset(stub, {0x48, 0x8B, 0x81}, kPointerBytes); // mov rax, [rcx+disp32]
    const auto item = stubOffset(stub, {0x48, 0x8B, 0x88}, kPointerBytes);  // mov rcx, [rax+disp32]
    if (!array || !item)
        return std::nullopt;
    return SystemPlace{*array, *item};
}

std::optional<std::uint32_t> nativeNameSet(const Image& image, std::string_view name)
{
    return stubOffset(nativeStub(image, name), {0x48, 0x8B, 0x8F}, kPointerBytes);
}

std::optional<std::uint32_t> nativeNumber(const Image& image, std::string_view name)
{
    return stubOffset(nativeStub(image, name), {0x8B, 0x81}, sizeof(std::uint32_t));
}

const std::uint8_t* nativeOfName(const Image& image, std::string_view name)
{
    constexpr std::uint8_t kCall[] = {0x48, 0x8B, 0xCF, 0xE8}; // mov rcx, rdi; call rel32
    constexpr std::size_t kBytes = sizeof kCall + sizeof(std::int32_t);
    const std::uint8_t* stub = nativeStub(image, name);
    for (const std::uint8_t* p = stub; p && p + kBytes <= stub + kStubBytes; ++p) {
        if (!std::equal(std::begin(kCall), std::end(kCall), p))
            continue;
        std::int32_t rel;
        std::memcpy(&rel, p + sizeof kCall, sizeof rel);
        const std::uint8_t* function = p + kBytes + rel;
        return inCode(image, function) ? function : nullptr;
    }
    return nullptr;
}

} // namespace xm::red3
