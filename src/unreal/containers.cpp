// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/containers.hpp"

#include "cry/pak.hpp"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <string>

namespace xm::unreal::containers {
namespace {

constexpr std::uint64_t kMostBytes = 512ull << 20; // a file or an index larger than that is misread

// Reads numbers and strings one after the other; `good` turns false past the end, and everything read then is 0.
class Cursor {
public:
    explicit Cursor(std::span<const std::uint8_t> bytes, std::size_t at = 0) : good(at <= bytes.size()), bytes_(bytes), at_(at) {}
    template <class T>
    T take()
    {
        T value{};
        if (!good || sizeof(T) > bytes_.size() - at_) {
            good = false;
            return value;
        }
        std::memcpy(&value, bytes_.data() + at_, sizeof(T));
        at_ += sizeof(T);
        return value;
    }
    std::span<const std::uint8_t> bytes(std::uint64_t count)
    {
        if (!good || count > bytes_.size() - at_) {
            good = false;
            return {};
        }
        at_ += static_cast<std::size_t>(count);
        return bytes_.subspan(at_ - static_cast<std::size_t>(count), static_cast<std::size_t>(count));
    }
    // An FString: its count with the ending zero, negative for UTF-16 (read as ASCII: paths are).
    std::string text()
    {
        const std::int64_t count = take<std::int32_t>();
        const std::size_t width = count < 0 ? 2 : 1;
        const auto raw = bytes(static_cast<std::uint64_t>(count < 0 ? -count : count) * width);
        std::string out;
        for (std::size_t i = 0; i + width < raw.size(); i += width)
            out += static_cast<char>(raw[i]);
        return out;
    }
    bool good;

private:
    std::span<const std::uint8_t> bytes_;
    std::size_t at_;
};

std::optional<Bytes> readAt(std::ifstream& in, std::uint64_t at, std::uint64_t size)
{
    if (size > kMostBytes)
        return std::nullopt;
    Bytes bytes(static_cast<std::size_t>(size));
    in.clear();
    in.seekg(static_cast<std::streamoff>(at));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    return static_cast<std::uint64_t>(in.gcount()) == size ? std::optional(std::move(bytes)) : std::nullopt;
}

// One block of `size` bytes once unpacked, added to `out`: as it is, zlib or Oodle.
bool unpackInto(Bytes& out, std::span<const std::uint8_t> block, std::size_t size, std::string_view method, const Oodle& oodle)
{
    if (method.empty()) {
        if (block.size() < size)
            return false;
        out.insert(out.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(size));
        return true;
    }
    if (method == "Zlib") {
        const auto plain = cry::unzlib(block, size);
        if (plain)
            out.insert(out.end(), plain->begin(), plain->end());
        return plain.has_value();
    }
    const std::size_t at = out.size();
    out.resize(at + size);
    return method == "Oodle" && oodle && oodle(block, std::span(out).subspan(at));
}

// A patch's rank, as the engine's: "..._<n>_P" n + 1, "..._P" 1; 0 for another file.
int patchRank(const std::filesystem::path& file)
{
    std::wstring name = file.stem().wstring();
    if (!name.ends_with(L"_P"))
        return 0;
    name.resize(name.size() - 2);
    const std::wstring number = name.substr(name.rfind(L'_') + 1); // the whole name without a "_": no number then
    constexpr std::size_t kMostDigits = 9;                        // what an int holds
    const bool numbered = !number.empty() && number.size() <= kMostDigits && std::ranges::all_of(number, [](wchar_t c) { return c >= L'0' && c <= L'9'; });
    return numbered ? std::stoi(number) + 1 : 1;
}

// The folder's files of that extension, the newest patch's first: their files replace the others'.
std::vector<std::filesystem::path> filesOf(const std::filesystem::path& folder, const wchar_t* extension)
{
    std::vector<std::filesystem::path> files;
    std::error_code failed;
    for (const auto& entry : std::filesystem::directory_iterator(folder, failed))
        if (entry.path().extension() == extension)
            files.push_back(entry.path());
    std::ranges::sort(files);
    std::ranges::stable_sort(files, std::greater{}, patchRank);
    return files;
}

// ---- .pak, version 11: a footer naming the index; in it the full directory index (folder, file, place of its entry)
// and the entries, each packed in a few words.

constexpr std::array<std::uint8_t, 4> kPakMagic = {0xE1, 0x12, 0x6F, 0x5A};
constexpr std::int32_t kPakVersion = 11;
constexpr std::uint64_t kPakFooter = 400; // at least the whole footer, from the end
constexpr std::size_t kMethodName = 32, kMethods = 5;
constexpr std::size_t kSha1 = 20;

struct PakIndex {
    Bytes directory; // the full directory index
    Bytes entries;
    std::string mount;
    std::array<std::string, kMethods> methods;
};

std::optional<PakIndex> indexOf(std::ifstream& in, std::uint64_t size)
{
    const std::uint64_t footerSize = std::min(size, kPakFooter);
    const auto footer = readAt(in, size - footerSize, footerSize);
    if (!footer)
        return std::nullopt;
    const auto found = std::ranges::search(*footer, kPakMagic);
    if (found.empty() || found.begin() == footer->begin() || *(found.begin() - 1) != 0) // before it: whether the index is encrypted
        return std::nullopt;
    Cursor end(*footer, static_cast<std::size_t>(found.end() - footer->begin()));
    const auto version = end.take<std::int32_t>();
    const auto indexAt = end.take<std::uint64_t>(), indexSize = end.take<std::uint64_t>();
    end.bytes(kSha1);
    PakIndex pak;
    for (std::string& method : pak.methods)
        for (const std::uint8_t letter : end.bytes(kMethodName))
            if (letter)
                method += static_cast<char>(letter);
    if (version != kPakVersion)
        return std::nullopt;
    const auto index = readAt(in, indexAt, indexSize);
    if (!index)
        return std::nullopt;
    Cursor words(*index);
    pak.mount = words.text();
    words.take<std::int32_t>(); // its count of files
    words.take<std::uint64_t>(); // the path hashes' seed
    if (words.take<std::int32_t>()) // the hashes' index: not needed
        words.bytes(8 + 8 + kSha1);
    if (!words.take<std::int32_t>())
        return std::nullopt; // no full directory index: the names are not kept
    const auto directoryAt = words.take<std::uint64_t>(), directorySize = words.take<std::uint64_t>();
    words.bytes(kSha1);
    const auto entries = words.bytes(words.take<std::uint32_t>());
    auto directory = words.good ? readAt(in, directoryAt, directorySize) : std::nullopt;
    if (!directory)
        return std::nullopt;
    pak.entries.assign(entries.begin(), entries.end());
    pak.directory = std::move(*directory);
    return pak;
}

// Where the entry of `path` is in the entries; none when the pak does not have it.
std::optional<std::size_t> entryOf(const PakIndex& pak, std::string_view path)
{
    constexpr std::string_view kRoot = "../../../";
    const std::string mount = pak.mount.starts_with(kRoot) ? pak.mount.substr(kRoot.size()) : pak.mount;
    Cursor words(pak.directory);
    for (auto folders = words.take<std::int32_t>(); folders > 0 && words.good; --folders) {
        const std::string name = words.text(), inside = mount + (name == "/" ? std::string() : name);
        const bool here = path.starts_with(inside) && path.find('/', inside.size()) == std::string_view::npos;
        for (auto files = words.take<std::int32_t>(); files > 0 && words.good; --files) {
            const std::string file = words.text();
            const auto at = words.take<std::int32_t>();
            if (here && words.good && path.substr(inside.size()) == file)
                return at >= 0 ? std::optional(static_cast<std::size_t>(at)) : std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<Bytes> readEntry(std::ifstream& in, const PakIndex& pak, std::size_t at, const Oodle& oodle)
{
    Cursor words(pak.entries, at);
    // Bits: 31, 30, 29 the offset, size and packed size fit 32 bits; 28-23 the method; 22 encrypted; 21-6 the blocks'
    // count; 5-0 their size >> 11 (all set: the next word says it).
    const auto bits = words.take<std::uint32_t>();
    constexpr std::uint32_t kAllSet = 0x3F;
    const std::uint32_t method = (bits >> 23) & 0x3F, blocks = (bits >> 6) & 0xFFFF;
    const std::uint64_t blockSize = (bits & kAllSet) == kAllSet ? words.take<std::uint32_t>() : std::uint64_t{bits & kAllSet} << 11;
    const auto number = [&](int bit) { return bits >> bit & 1 ? words.take<std::uint32_t>() : words.take<std::uint64_t>(); };
    const std::uint64_t offset = number(31), size = number(30), packed = method ? number(29) : size;
    if (!words.good || bits >> 22 & 1 || method > pak.methods.size() || size > kMostBytes)
        return std::nullopt;
    std::vector<std::uint64_t> sizes(blocks, packed);
    if (blocks > 1)
        for (std::uint64_t& block : sizes)
            block = words.take<std::uint32_t>();
    if (!words.good)
        return std::nullopt;
    // The data follows a copy of the entry: 53 bytes, and its blocks' places when packed.
    constexpr std::uint64_t kEntryCopy = 53;
    std::uint64_t from = offset + kEntryCopy + (method ? 4 + 16ull * blocks : 0);
    if (!method)
        return readAt(in, from, size);
    Bytes out;
    out.reserve(static_cast<std::size_t>(size));
    for (const std::uint64_t length : sizes) {
        const auto block = readAt(in, from, length);
        const std::uint64_t plain = blocks == 1 ? size : std::min(blockSize, size - out.size());
        if (!block || !unpackInto(out, *block, static_cast<std::size_t>(plain), pak.methods[method - 1], oodle))
            return std::nullopt;
        from += length;
    }
    return out.size() == size ? std::optional(std::move(out)) : std::nullopt;
}

// ---- IoStore: the .utoc lists the chunks (id, place in the unpacked whole) and the blocks (place in the .ucas).

constexpr std::string_view kTocMagic = "-==--==--==--==-";
constexpr std::size_t kTocHeader = 144, kTocCounts = 20, kTocFlags = 80;
constexpr std::size_t kTocSeeds = 84, kTocUnseeded = 96; // Unreal 5: the counts of its table of hashes; 0 before
constexpr std::uint8_t kEncrypted = 1 << 1;
constexpr std::size_t kPlace = 10, kBlock = 12; // bytes of a chunk's place (offset, size), of a block's entry
constexpr std::size_t kLong = 5;                // bytes of their long numbers
constexpr std::uint64_t kAlign = 16;            // a block starts on it in the .ucas

std::uint64_t whole(std::span<const std::uint8_t> bytes, bool highFirst)
{
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value = value << 8 | bytes[highFirst ? i : bytes.size() - 1 - i];
    return value;
}

std::optional<Bytes> chunkIn(const std::filesystem::path& toc, const ChunkId& id, const Oodle& oodle)
{
    std::ifstream in(toc, std::ios::binary);
    const auto header = readAt(in, 0, kTocHeader);
    if (!header || std::memcmp(header->data(), kTocMagic.data(), kTocMagic.size()) != 0 || (*header)[kTocFlags] & kEncrypted)
        return std::nullopt;
    Cursor words(*header, kTocCounts);
    const std::uint64_t headerSize = words.take<std::uint32_t>(), chunks = words.take<std::uint32_t>(), blocks = words.take<std::uint32_t>();
    words.take<std::uint32_t>(); // a block entry's size
    const std::uint64_t methods = words.take<std::uint32_t>(), methodLength = words.take<std::uint32_t>(), blockSize = words.take<std::uint32_t>();
    // Unreal 5's table of hashes, between the chunks' places and the blocks: a number each, not needed.
    const std::uint64_t hashes = sizeof(std::uint32_t) * (std::uint64_t{Cursor(*header, kTocSeeds).take<std::uint32_t>()} +
                                                          Cursor(*header, kTocUnseeded).take<std::uint32_t>());
    const auto table = readAt(in, headerSize, chunks * (kChunkId + kPlace) + hashes + blocks * kBlock + methods * methodLength);
    if (!table || !blockSize)
        return std::nullopt;
    Cursor parts(*table);
    const auto ids = parts.bytes(chunks * kChunkId), places = parts.bytes(chunks * kPlace);
    parts.bytes(hashes);
    const auto blockList = parts.bytes(blocks * kBlock), names = parts.bytes(methods * methodLength);
    for (std::size_t i = 0; i < chunks; ++i) {
        if (!std::ranges::equal(ids.subspan(i * kChunkId, kChunkId), id))
            continue;
        const auto place = places.subspan(i * kPlace, kPlace);
        const std::uint64_t offset = whole(place.first(kLong), true), size = whole(place.subspan(kLong), true);
        const std::uint64_t first = offset / blockSize, last = (offset + std::max<std::uint64_t>(size, 1) - 1) / blockSize;
        if (size > kMostBytes || last >= blocks)
            return std::nullopt;
        // shortcut: one .ucas only; a container cut into parts (over its partition size) would need the next ones.
        std::ifstream data(std::filesystem::path(toc).replace_extension(L".ucas"), std::ios::binary);
        Bytes out;
        for (std::uint64_t b = first; b <= last; ++b) {
            const auto entry = blockList.subspan(static_cast<std::size_t>(b) * kBlock, kBlock); // offset 5, packed 3, size 3, method 1
            const std::uint64_t packed = whole(entry.subspan(5, 3), false), plain = whole(entry.subspan(8, 3), false);
            std::string method;
            if (const std::size_t number = entry[11]; number && number <= methods)
                for (const std::uint8_t letter : names.subspan((number - 1) * static_cast<std::size_t>(methodLength), static_cast<std::size_t>(methodLength)))
                    if (letter)
                        method += static_cast<char>(letter);
            const auto block = readAt(data, whole(entry.first(kLong), false), (packed + kAlign - 1) / kAlign * kAlign);
            if (!block || !unpackInto(out, std::span(*block).first(static_cast<std::size_t>(packed)), static_cast<std::size_t>(plain), method, oodle))
                return std::nullopt;
        }
        const std::uint64_t from = offset - first * blockSize;
        if (from + size > out.size())
            return std::nullopt;
        return Bytes(out.begin() + static_cast<std::ptrdiff_t>(from), out.begin() + static_cast<std::ptrdiff_t>(from + size));
    }
    return std::nullopt;
}

// ---- Oodle in the executable.

using Decompress = std::intptr_t(const void* packed, std::intptr_t packedSize, void* out, std::intptr_t size, int fuzzSafe, int checkCrc,
                                 int verbosity, void* dictionary, std::intptr_t dictionarySize, void* callback, void* callbackData,
                                 void* memory, std::intptr_t memorySize, int threads);

// The game's function called under a guard: a block it refuses may fault. No C++ object here.
std::intptr_t guarded(Decompress* decompress, const void* packed, std::size_t packedSize, void* out, std::size_t size)
{
    constexpr int kFuzzSafe = 1, kUnthreaded = 3;
    __try {
        return decompress(packed, static_cast<std::intptr_t>(packedSize), out, static_cast<std::intptr_t>(size), kFuzzSafe, 0, 0, nullptr, 0,
                          nullptr, nullptr, nullptr, 0, kUnthreaded);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// A section of the running executable, copied: the pages it cannot read stay zero.
Bytes sectionBytes(std::uintptr_t base, const IMAGE_SECTION_HEADER& section)
{
    constexpr std::size_t kPiece = 1 << 20;
    Bytes bytes(section.Misc.VirtualSize);
    for (std::size_t at = 0; at < bytes.size(); at += kPiece)
        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(base + section.VirtualAddress + at), bytes.data() + at,
                          std::min(kPiece, bytes.size() - at), nullptr);
    return bytes;
}

// The whole function's entry: a part of it the compiler moved away has its own, chained to it.
const RUNTIME_FUNCTION* wholeFunction(std::uintptr_t image, const RUNTIME_FUNCTION* function)
{
    for (;;) {
        // UNWIND_INFO: the flags over the 3 bits of its version, its count of codes at +2, the codes (2 bytes each, an
        // even number of them) from +4, then the entry it is chained to.
        const auto* unwind = reinterpret_cast<const std::uint8_t*>(image + function->UnwindData);
        if (!(unwind[0] >> 3 & UNW_FLAG_CHAININFO))
            return function;
        function = reinterpret_cast<const RUNTIME_FUNCTION*>(unwind + 4 + 2 * ((unwind[2] + 1u) & ~1u));
    }
}

Decompress* findDecompress()
{
    constexpr std::string_view kSaid = "OODLE ERROR : OodleLZ_Decompress: asked for len 0"; // only that function says it
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const std::span sections(IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections);
    const auto runs = [](const IMAGE_SECTION_HEADER& section) { return (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0; };
    std::uintptr_t text = 0;
    for (const IMAGE_SECTION_HEADER& section : sections) {
        if (text || runs(section))
            continue;
        const Bytes bytes = sectionBytes(base, section);
        const auto found = std::ranges::search(bytes, kSaid, [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); });
        if (!found.empty())
            text = base + section.VirtualAddress + static_cast<std::uintptr_t>(found.begin() - bytes.begin());
    }
    for (const IMAGE_SECTION_HEADER& section : sections) {
        if (!text || !runs(section))
            continue;
        const Bytes bytes = sectionBytes(base, section);
        constexpr std::size_t kLea = 7; // lea reg, [rip + distance]: 48 or 4C, 8D, the register with mode 05, the distance
        for (std::size_t i = 0; i + kLea <= bytes.size(); ++i) {
            if (bytes[i + 1] != 0x8D || (bytes[i] != 0x48 && bytes[i] != 0x4C) || (bytes[i + 2] & 0xC7) != 0x05)
                continue;
            std::int32_t distance = 0;
            std::memcpy(&distance, bytes.data() + i + 3, sizeof(distance));
            const std::uintptr_t at = base + section.VirtualAddress + i;
            if (at + kLea + static_cast<std::intptr_t>(distance) != text)
                continue;
            DWORD64 image = 0;
            if (const auto* function = RtlLookupFunctionEntry(at, &image, nullptr))
                return reinterpret_cast<Decompress*>(image + wholeFunction(image, function)->BeginAddress);
        }
    }
    return nullptr;
}

} // namespace

std::optional<ChunkId> chunkId(std::string_view hex)
{
    ChunkId id{};
    if (hex.size() != 2 * kChunkId)
        return std::nullopt;
    for (std::size_t i = 0; i < kChunkId; ++i) {
        const char* const digits = hex.data() + 2 * i;
        const auto [end, failure] = std::from_chars(digits, digits + 2, id[i], 16);
        if (failure != std::errc{} || end != digits + 2)
            return std::nullopt;
    }
    return id;
}

std::filesystem::path folder()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto paks = std::filesystem::path(exe).parent_path().parent_path().parent_path() / "Content" / "Paks"; // <project>/Binaries/Win64
    std::error_code failed;
    return std::filesystem::is_directory(paks, failed) ? paks : std::filesystem::path();
}

std::optional<Bytes> file(const std::filesystem::path& folder, std::string_view path, const Oodle& oodle)
{
    for (const std::filesystem::path& pak : filesOf(folder, L".pak")) {
        std::error_code failed;
        const std::uint64_t size = std::filesystem::file_size(pak, failed);
        std::ifstream in(pak, std::ios::binary);
        const auto index = failed ? std::nullopt : indexOf(in, size);
        if (const auto entry = index ? entryOf(*index, path) : std::nullopt)
            return readEntry(in, *index, *entry, oodle);
    }
    return std::nullopt;
}

std::optional<Bytes> chunk(const std::filesystem::path& folder, const ChunkId& id, const Oodle& oodle)
{
    for (const std::filesystem::path& toc : filesOf(folder, L".utoc"))
        if (auto bytes = chunkIn(toc, id, oodle))
            return bytes;
    return std::nullopt;
}

Oodle gameOodle()
{
    static Decompress* const decompress = findDecompress();
    if (!decompress)
        return {};
    return [](std::span<const std::uint8_t> packed, std::span<std::uint8_t> out) {
        return guarded(decompress, packed.data(), packed.size(), out.data(), out.size()) == static_cast<std::intptr_t>(out.size());
    };
}

} // namespace xm::unreal::containers
