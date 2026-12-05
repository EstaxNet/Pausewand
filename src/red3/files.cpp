// REDengine 3's bundles, texts and item definitions. Formats, read for interoperability (2026-12-05):
//
// A bundle: "POTATO70", its size, a dummy, the length of its table (u32 each), then from 0x20 the table, one entry of
// 0x130 bytes per file: its name (0x100), a hash (16), then its offset (u64: the big bundles pass 4 GB), size, packed
// size, a timestamp and the packing (0 stored, 1 zlib, others not read here).
//
// A texts file: "RTSW", its version (u32), key1 (u16); key2 (u16) is the file's last two bytes, (key1 << 16 | key2)
// naming the language, whose magic unmasks the ids. Then three blocks, each after a packed count: per string, its id ^
// magic, offset and length (u32 each); per key, the key name's hash and the id ^ magic; then the strings, each unit XORed
// with a key that starts at (magic >> 8) and turns left by one bit per unit, times (length + 1): UTF-16 units up to
// version 162, from 164 UTF-8 bytes masked by the key's low byte.
#include "red3/files.hpp"

#define STBI_ONLY_PNG // only its zlib reader is used
#define STBI_NO_STDIO
#define STB_IMAGE_STATIC // the CryEngine kit has its own copy: both may sit in one module
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <windows.h>

#include <cstring>
#include <fstream>
#include <algorithm>
#include <cctype>

namespace xm::red3 {
namespace {

constexpr std::uint64_t kMostFile = 256ull << 20; // a file of a bundle, or a texts file, larger than this is not read

// Bytes of a file, only when they lie within it: a damaged size reads nothing rather than allocating it.
std::optional<std::string> fileBytes(const std::filesystem::path& path, std::uint64_t offset, std::uint64_t size)
{
    std::error_code error;
    const std::uint64_t length = std::filesystem::file_size(path, error);
    if (error || offset > length || size > length - offset)
        return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in.seekg(static_cast<std::streamoff>(offset)))
        return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size)))
        return std::nullopt;
    return bytes;
}

std::uint32_t u32(const std::string& bytes, std::size_t at)
{
    std::uint32_t value = 0;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}

std::uint64_t u64(const std::string& bytes, std::size_t at)
{
    std::uint64_t value = 0;
    std::memcpy(&value, bytes.data() + at, 8);
    return value;
}

constexpr std::size_t kBundleHeader = 0x20;
constexpr std::size_t kBundleEntry = 0x130;

struct BundleEntry {
    std::string name;
    std::uint64_t offset; // 64 bits: a bundle may pass 4 GB
    std::uint32_t size, packedSize, packing;
};

std::vector<BundleEntry> bundleTable(const std::filesystem::path& bundle)
{
    const auto head = fileBytes(bundle, 0, kBundleHeader);
    if (!head || head->compare(0, 8, "POTATO70") != 0)
        return {};
    const auto table = fileBytes(bundle, kBundleHeader, u32(*head, 16));
    if (!table)
        return {};
    std::vector<BundleEntry> entries;
    for (std::size_t at = 0; at + kBundleEntry <= table->size(); at += kBundleEntry) {
        const char* name = table->data() + at;
        entries.push_back({std::string(name, strnlen(name, 0x100)), u64(*table, at + 0x110), u32(*table, at + 0x118),
                           u32(*table, at + 0x11C), u32(*table, at + 0x124)});
    }
    return entries;
}

std::optional<std::string> unpacked(const std::filesystem::path& bundle, const BundleEntry& entry)
{
    if (entry.size > kMostFile)
        return std::nullopt;
    auto packed = fileBytes(bundle, entry.offset, entry.packedSize);
    if (!packed || entry.packing == 0 || entry.size == entry.packedSize)
        return packed;
    if (entry.packing != 1)
        return std::nullopt;
    std::string out(entry.size, '\0');
    const int made = stbi_zlib_decode_buffer(out.data(), static_cast<int>(out.size()), packed->data(), static_cast<int>(packed->size()));
    if (made < 0)
        return std::nullopt;
    out.resize(static_cast<std::size_t>(made));
    return out;
}

// A count as the texts file packs it: 6 bits first, then 7 per byte; from the third byte, one under 128 ends it.
std::uint32_t packedCount(const std::string& data, std::size_t& at)
{
    std::uint32_t result = 0;
    int shift = 0;
    // Five bytes at most (6 + 4 x 7 bits pass 32): a damaged count ends there. The texts' own count takes four.
    for (int i = 1; i <= 5 && at < data.size(); ++i) {
        const auto b = static_cast<std::uint8_t>(data[at++]);
        std::uint8_t mask = 255;
        int bits = 6;
        if (b > 127) {
            mask = 127;
            bits = 7;
        } else if (b > 63 && i == 1) {
            mask = 63;
        }
        if (shift < 32)
            result |= static_cast<std::uint32_t>(b & mask) << shift;
        shift += bits;
        if (b < 64 || (i >= 3 && b < 128))
            break;
    }
    return result;
}

// Each language's key, and the magic that unmasks it.
constexpr std::pair<std::uint32_t, std::uint32_t> kMagics[] = {
    {0x83496237, 0x73946816}, {0x43975139, 0x79321793}, {0x75886138, 0x42791159}, {0x45931894, 0x12375973},
    {0x23863176, 0x75921975}, {0x24987354, 0x21793217}, {0x18796651, 0x42387566}, {0x18632176, 0x16875467},
    {0x63481486, 0x42386347}, {0x42378932, 0x67823218}, {0x54834893, 0x59825646},
    {0x00000000, 0x00000000}, // the later languages (kr, br, ar, tr...): not masked
};

std::string utf16ToUtf8(const std::u16string& text)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()), static_cast<int>(text.size()), out.data(), size, nullptr,
                        nullptr);
    return out;
}

// One string of a texts file, in UTF-8: each unit XORed with a key that starts at (magic >> 8) and turns left by one bit
// per unit, times (length + 1); a UTF-8 file's bytes by the key's low byte.
std::string unmasked(const std::string& data, std::size_t base, std::uint32_t length, std::uint32_t magic, bool utf8)
{
    auto stringKey = static_cast<std::uint16_t>((magic >> 8) & 0xFFFF);
    std::string bytes;
    std::u16string units;
    for (std::uint32_t i = 0; i < length; ++i) {
        const auto charKey = static_cast<std::uint16_t>((length + 1) * stringKey);
        if (utf8) {
            bytes += static_cast<char>(static_cast<std::uint8_t>(data[base + i]) ^ (charKey & 0xFF));
        } else {
            std::uint16_t unit = 0;
            std::memcpy(&unit, data.data() + base + i * 2, 2);
            units += static_cast<char16_t>(unit ^ charKey);
        }
        stringKey = static_cast<std::uint16_t>((stringKey << 1) | (stringKey >> 15));
    }
    return utf8 ? bytes : utf16ToUtf8(units);
}

} // namespace

std::vector<std::pair<std::string, std::string>> bundleFiles(const std::filesystem::path& bundle, std::string_view part, std::string_view suffix)
{
    std::vector<std::pair<std::string, std::string>> files;
    for (const BundleEntry& entry : bundleTable(bundle)) // its table read once
        if (entry.name.find(part) != std::string::npos && entry.name.ends_with(suffix))
            if (auto content = unpacked(bundle, entry))
                files.emplace_back(entry.name, std::move(*content));
    return files;
}

std::uint32_t keyHash(std::string_view key)
{
    std::uint32_t hash = 0;
    for (const char c : key) // the keys are ASCII: lowercase UTF-16 units are their lowercase bytes
        hash = hash * 31 + static_cast<std::uint8_t>(std::tolower(static_cast<unsigned char>(c)));
    return hash;
}

std::unordered_map<std::uint32_t, std::string> readTexts(const std::filesystem::path& file)
{
    std::unordered_map<std::uint32_t, std::string> texts;
    std::error_code error;
    const std::uint64_t length = std::filesystem::file_size(file, error);
    if (error || length > kMostFile)
        return texts;
    const auto read = fileBytes(file, 0, length);
    if (!read)
        return texts;
    const std::string& data = *read;
    if (data.size() < 12 || data.compare(0, 4, "RTSW") != 0)
        return texts;
    std::uint16_t key1 = 0, key2 = 0;
    std::memcpy(&key1, data.data() + 8, 2);
    std::memcpy(&key2, data.data() + data.size() - 2, 2);
    const std::uint32_t version = u32(data, 4), key = static_cast<std::uint32_t>(key1) << 16 | key2;
    const auto found = std::find_if(std::begin(kMagics), std::end(kMagics), [&](const auto& pair) { return pair.first == key; });
    if (found == std::end(kMagics))
        return texts;
    const std::uint32_t magic = found->second;
    std::size_t at = 10;
    struct String {
        std::uint32_t id, offset, length;
    };
    const std::uint32_t count = packedCount(data, at);
    if (count > (data.size() - at) / 12) // a damaged count: more strings than the file has room for
        return texts;
    std::vector<String> strings(count);
    for (String& s : strings) {
        if (at + 12 > data.size())
            return {};
        s = {u32(data, at) ^ magic, u32(data, at + 4), u32(data, at + 8)};
        at += 12;
    }
    std::unordered_map<std::uint32_t, std::uint32_t> keyOf; // string id -> its key name's hash
    for (std::uint32_t n = packedCount(data, at); n > 0 && at + 8 <= data.size(); --n, at += 8)
        keyOf[u32(data, at + 4) ^ magic] = u32(data, at);
    packedCount(data, at);
    const std::size_t start = at;
    const bool utf8 = version >= 164;
    for (const String& s : strings) {
        const auto keyed = keyOf.find(s.id);
        const std::size_t base = start + static_cast<std::size_t>(s.offset) * (utf8 ? 1 : 2);
        if (keyed == keyOf.end() || base + static_cast<std::size_t>(s.length) * (utf8 ? 1 : 2) > data.size())
            continue;
        texts[keyed->second] = unmasked(data, base, s.length, magic, utf8);
    }
    return texts;
}

std::vector<ItemDefinition> itemDefinitions(std::string_view xml)
{
    // Scanned by hand: MSVC's std::regex recurses on long matches, and an item's body runs to kilobytes.
    const auto attribute = [](std::string_view head, std::string_view key) -> std::string {
        for (std::size_t at = head.find(key); at != std::string_view::npos; at = head.find(key, at + 1)) {
            const bool word = (at == 0 || !std::isalnum(static_cast<unsigned char>(head[at - 1])) && head[at - 1] != '_');
            std::size_t after = at + key.size();
            while (after < head.size() && std::isspace(static_cast<unsigned char>(head[after])))
                ++after;
            if (!word || after >= head.size() || head[after] != '=')
                continue;
            const std::size_t open = head.find('"', after);
            const std::size_t close = open == std::string_view::npos ? open : head.find('"', open + 1);
            if (close != std::string_view::npos)
                return std::string(head.substr(open + 1, close - open - 1));
        }
        return {};
    };
    // The comments blanked first (their length kept): the game's files keep old definitions in them, items it does not have.
    std::string text(xml);
    for (std::size_t open = text.find("<!--"); open != std::string::npos; open = text.find("<!--", open)) {
        const std::size_t close = text.find("-->", open + 4);
        const std::size_t end = close == std::string::npos ? text.size() : close + 3;
        std::fill(text.begin() + static_cast<std::ptrdiff_t>(open), text.begin() + static_cast<std::ptrdiff_t>(end), ' ');
        open = end;
    }
    xml = text;
    std::vector<ItemDefinition> items;
    for (std::size_t at = xml.find("<item"); at != std::string_view::npos; at = xml.find("<item", at + 1)) {
        if (at + 5 >= xml.size() || !std::isspace(static_cast<unsigned char>(xml[at + 5])))
            continue; // <items>
        const std::size_t headEnd = xml.find('>', at);
        if (headEnd == std::string_view::npos)
            break;
        if (xml[headEnd - 1] == '/') { // <item ... />: no body, no </item> of its own
            at = headEnd;
            continue;
        }
        const std::size_t end = xml.find("</item>", headEnd);
        if (end == std::string_view::npos)
            break;
        const std::string_view head = xml.substr(at + 5, headEnd - at - 5), body = xml.substr(headEnd + 1, end - headEnd - 1);
        ItemDefinition definition{attribute(head, "name"), attribute(head, "category"), attribute(head, "localisation_key_name"),
                                  attribute(head, "localisation_key_description"), attribute(head, "icon_path"), {}};
        // The item's own tags: before its variants, whose elements may hold tags of their own.
        const std::size_t open = body.find("<tags>");
        if (open != std::string_view::npos && open < body.find("<variant")) {
            const std::size_t close = body.find("</tags>", open);
            const std::string_view list = body.substr(open + 6, close == std::string_view::npos ? 0 : close - open - 6);
            for (std::size_t from = 0; from < list.size();) {
                const std::size_t comma = std::min(list.find(',', from), list.size());
                std::string tag(list.substr(from, comma - from));
                tag.erase(0, tag.find_first_not_of(" \t\r\n"));
                tag.erase(tag.find_last_not_of(" \t\r\n") + 1);
                if (!tag.empty())
                    definition.tags.push_back(std::move(tag));
                from = comma + 1;
            }
        }
        if (!definition.name.empty())
            items.push_back(std::move(definition));
        at = end;
    }
    return items;
}

} // namespace xm::red3
