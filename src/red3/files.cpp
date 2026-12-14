// REDengine 3's bundles, texts and item definitions. Formats, read for interoperability (2026-12-05):
//
// A bundle: "POTATO70", its size, a dummy, the length of its table (u32 each), then from 0x20 the table, one entry of
// 0x130 bytes per file: its name (0x100), a hash (16), then its offset (u64: the big bundles pass 4 GB), size, packed
// size, a timestamp and the packing (0 stored, 1 zlib, others not read here).
//
// The texture cache: from its end, a footer of 32 bytes: a CRC (u64), pages used, entries, the names' block size and the
// levels' table count (u32 each), "HCXT", version 7. Before it, the levels' table (u32 each), the names (zero-ended),
// then one entry of 52 bytes per texture: hash, name's offset, page (its data at page * 4096), packed and unpacked size,
// alignment (u32 each), width, height, levels, slices (u16 each), levels' index and count (u32 each), a timestamp (u64),
// format (0x408 BC3, 0x40D BC2, 0x3FD 8-bit RGBA) and cube (u16 each). A texture's data: its packed size and size (u32
// each), a byte, then zlib.
//
// A texts file: "RTSW", its version (u32), key1 (u16); key2 (u16) is the file's last two bytes, (key1 << 16 | key2)
// naming the language, whose magic unmasks the ids. Then three blocks, each after a packed count: per string, its id ^
// magic, offset and length (u32 each); per key, the key name's hash and the id ^ magic; then the strings, each unit XORed
// with a key that starts at (magic >> 8) and turns left by one bit per unit, times (length + 1): UTF-16 units up to
// version 162, from 164 UTF-8 bytes masked by the key's low byte.
#include "red3/files.hpp"

#include "cry/pak.hpp" // its decoder of pixels

#define STBI_ONLY_PNG // only its zlib reader is used
#define STBI_NO_STDIO
#define STB_IMAGE_STATIC // the CryEngine kit has its own copy: both may sit in one module
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <windows.h>

#include <array>
#include <cstring>
#include <fstream>
#include <format>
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

constexpr std::size_t kCacheFooter = 32;
constexpr std::size_t kFooterCount = 12, kFooterNames = 16, kFooterLevels = 20, kFooterMagic = 24; // in the footer
constexpr std::size_t kCacheEntry = 52;
constexpr std::size_t kEntryName = 4, kEntryPage = 8, kEntryPacked = 12, kEntrySize = 16, kEntryWidth = 24,
                      kEntryHeight = 26, kEntryFormat = 48; // in an entry
constexpr std::uint64_t kCachePage = 4096;
constexpr std::size_t kTextureHead = 9;              // a texture's data before its zlib stream
constexpr std::uint32_t kMostCacheEntries = 1'000'000;
constexpr std::uint32_t kMostCacheBlock = 64u << 20; // the names, the levels' table: larger is no cache
constexpr std::uint16_t kTextureBc3 = 0x408, kTextureBc2 = 0x40D, kTextureRgba = 0x3FD;

std::uint16_t u16(const std::string& bytes, std::size_t at)
{
    std::uint16_t value = 0;
    std::memcpy(&value, bytes.data() + at, 2);
    return value;
}

std::string lowercase(std::string_view text)
{
    std::string out(text);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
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

std::unordered_map<std::string, Texture> textureIndex(const std::filesystem::path& cache, std::string_view part)
{
    std::unordered_map<std::string, Texture> textures;
    std::error_code failed;
    const std::uint64_t length = std::filesystem::file_size(cache, failed);
    if (failed || length < kCacheFooter)
        return textures;
    const auto footer = fileBytes(cache, length - kCacheFooter, kCacheFooter);
    if (!footer || footer->compare(kFooterMagic, 4, "HCXT") != 0)
        return textures;
    const std::uint32_t count = u32(*footer, kFooterCount), namesSize = u32(*footer, kFooterNames),
                        levels = u32(*footer, kFooterLevels);
    if (count > kMostCacheEntries || namesSize > kMostCacheBlock || levels > kMostCacheBlock / 4)
        return textures;
    const std::uint64_t entriesSize = std::uint64_t{count} * kCacheEntry;
    if (entriesSize + namesSize + std::uint64_t{levels} * 4 > length - kCacheFooter)
        return textures;
    const std::uint64_t entriesAt = length - kCacheFooter - entriesSize;
    const auto names = fileBytes(cache, entriesAt - namesSize, namesSize);
    const auto entries = fileBytes(cache, entriesAt, entriesSize);
    if (!names || !entries)
        return textures;
    const std::string wanted = lowercase(part);
    for (std::size_t at = 0; at < entries->size(); at += kCacheEntry) {
        const std::uint32_t nameAt = u32(*entries, at + kEntryName);
        if (nameAt >= names->size())
            continue;
        const char* text = names->data() + nameAt;
        const std::string name = lowercase(std::string_view(text, strnlen(text, names->size() - nameAt)));
        const std::size_t found = name.find(wanted);
        if (found == std::string::npos)
            continue;
        textures.try_emplace(name.substr(found + wanted.size()),
                             Texture{u32(*entries, at + kEntryPage) * kCachePage, u32(*entries, at + kEntryPacked),
                                     u32(*entries, at + kEntrySize), u16(*entries, at + kEntryWidth),
                                     u16(*entries, at + kEntryHeight), u16(*entries, at + kEntryFormat)});
    }
    return textures;
}

// The decoder's kind for a texture format of the cache; none for the others.
std::optional<xm::cry::PixelKind> pixelKind(std::uint16_t format)
{
    switch (format) {
    case kTextureBc3: return xm::cry::PixelKind::Bc3;
    case kTextureBc2: return xm::cry::PixelKind::Bc2;
    case kTextureRgba: return xm::cry::PixelKind::Rgba;
    default: return std::nullopt;
    }
}

std::vector<std::uint8_t> texturePixels(const std::filesystem::path& cache, const Texture& texture, std::string& error)
{
    const auto kind = pixelKind(texture.format);
    if (!kind) {
        error = std::format("texture format 0x{:X} not read", texture.format);
        return {};
    }
    const bool bounded = texture.size <= kMostFile && texture.packedSize <= kMostFile;
    const auto data = bounded ? fileBytes(cache, texture.offset, texture.packedSize) : std::nullopt;
    if (!data || data->size() <= kTextureHead) {
        error = "texture data not read";
        return {};
    }
    std::string pixels(texture.size, '\0');
    const int made = stbi_zlib_decode_buffer(pixels.data(), static_cast<int>(pixels.size()), data->data() + kTextureHead,
                                             static_cast<int>(data->size() - kTextureHead));
    if (made < 0) {
        error = "texture data not unpacked";
        return {};
    }
    pixels.resize(static_cast<std::size_t>(made));
    return xm::cry::decodePixels(*kind, pixels, texture.width, texture.height, error);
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

// Item definitions files, scanned by hand: MSVC's std::regex recurses on long matches, and an item's body runs to kilobytes.
namespace {

// An attribute's value in an element's head ("name" in ` name = "x" `), "" without it.
std::string attribute(std::string_view head, std::string_view key)
{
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
}

// The text with its comments blanked (their length kept): the game's files keep old definitions in them, items it does
// not have.
std::string withoutComments(std::string_view xml)
{
    std::string text(xml);
    for (std::size_t open = text.find("<!--"); open != std::string::npos; open = text.find("<!--", open)) {
        const std::size_t close = text.find("-->", open + 4);
        const std::size_t end = close == std::string::npos ? text.size() : close + 3;
        std::fill(text.begin() + static_cast<std::ptrdiff_t>(open), text.begin() + static_cast<std::ptrdiff_t>(end), ' ');
        open = end;
    }
    return text;
}

// Whether an element named `tag` starts at `at` ("<item " or "<item>", not "<items>" nor "<item_x"): `text` holds "<"
// and the tag there.
bool elementAt(std::string_view text, std::size_t at, std::string_view tag)
{
    const std::size_t after = at + 1 + tag.size();
    return after < text.size() && (std::isspace(static_cast<unsigned char>(text[after])) || text[after] == '>');
}

// The head of the element named `tag` starting at `at`: what lies between its name and `end` (its '>').
std::string_view headOf(std::string_view text, std::size_t at, std::string_view tag, std::size_t end)
{
    const std::size_t head = at + 1 + tag.size();
    return text.substr(head, end == std::string_view::npos || end < head ? 0 : end - head);
}

// What a list element of a body holds between its tags ("<base_abilities>" ... "</base_abilities>"), split on `split`,
// each trimmed; only before `before` (an item's variants have elements of their own).
std::vector<std::string> listIn(std::string_view body, std::string_view tag, std::string_view split, std::string_view before)
{
    std::vector<std::string> values;
    const std::string open = std::format("<{}>", tag), close = std::format("</{}>", tag);
    const std::size_t at = body.find(open);
    if (at == std::string_view::npos || at > body.find(before))
        return values;
    const std::size_t end = body.find(close, at);
    const std::string_view list = body.substr(at + open.size(), end == std::string_view::npos ? 0 : end - at - open.size());
    for (std::size_t from = 0; from < list.size();) {
        const std::size_t cut = std::min(list.find(split, from), list.size());
        std::string value(list.substr(from, cut - from));
        value.erase(0, value.find_first_not_of(" \t\r\n"));
        value.erase(value.find_last_not_of(" \t\r\n") + 1);
        if (!value.empty())
            values.push_back(std::move(value));
        from = cut + split.size();
    }
    return values;
}

} // namespace

std::vector<ItemDefinition> itemDefinitions(std::string_view xml)
{
    const std::string text = withoutComments(xml);
    xml = text;
    std::vector<ItemDefinition> items;
    for (std::size_t at = xml.find("<item"); at != std::string_view::npos; at = xml.find("<item", at + 1)) {
        if (!elementAt(xml, at, "item"))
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
        const std::string_view head = headOf(xml, at, "item", headEnd), body = xml.substr(headEnd + 1, end - headEnd - 1);
        ItemDefinition definition{attribute(head, "name"), attribute(head, "category"), attribute(head, "localisation_key_name"),
                                  attribute(head, "localisation_key_description"), attribute(head, "icon_path"), {},
                                  attribute(head, "price"), {}};
        // The item's own tags and abilities ("<a>name</a>" each): before its variants.
        definition.tags = listIn(body, "tags", ",", "<variant");
        for (std::string& ability : listIn(body, "base_abilities", "</a>", "<variant"))
            if (ability.starts_with("<a>"))
                definition.abilities.push_back(ability.substr(3));
        if (!definition.name.empty())
            items.push_back(std::move(definition));
        at = end;
    }
    return items;
}

namespace {

// The weight an ability's body gives: its first <weight> element's min ("<weight type="base" min="1.5" />", not a
// longer name: weight_bonus...); "" without.
std::string weightIn(std::string_view body)
{
    for (std::size_t at = body.find("<weight"); at != std::string_view::npos; at = body.find("<weight", at + 1))
        if (elementAt(body, at, "weight"))
            return attribute(headOf(body, at, "weight", body.find('>', at)), "min");
    return {};
}

} // namespace

std::unordered_map<std::string, std::string> abilityWeights(std::string_view xml)
{
    const std::string text = withoutComments(xml);
    std::unordered_map<std::string, std::string> weights;
    for (std::size_t at = text.find("<ability"); at != std::string::npos; at = text.find("<ability", at + 1)) {
        const std::size_t headEnd = text.find('>', at);
        if (headEnd == std::string::npos)
            break;
        // "<ability" itself, not "<abilities" (their list) nor a longer name; nor one closed in its head.
        if (!elementAt(text, at, "ability") || text[headEnd - 1] == '/')
            continue;
        const std::size_t end = text.find("</ability>", headEnd);
        if (end == std::string::npos)
            break;
        if (std::string weight = weightIn(std::string_view(text).substr(headEnd + 1, end - headEnd - 1)); !weight.empty())
            weights.emplace(attribute(headOf(text, at, "ability", headEnd), "name"), std::move(weight));
        at = end;
    }
    return weights;
}

namespace {

// CR2W, the engine's resource files: a header of tables (strings, names, ..., exports), each export's data a list of
// properties (name and type indexes into the names, size counting itself, value) ended by a zero name.
constexpr std::uint32_t kCr2wMagic = 0x57325243; // "CR2W"
constexpr std::size_t kCr2wTables = 0x28;        // the tables' headers (offset, count, checksum) start here
constexpr std::size_t kCr2wTable = 12;
constexpr std::size_t kStringsTable = 0, kNamesTable = 1, kExportsTable = 4;
constexpr std::size_t kNameEntry = 8;    // string offset, hash
constexpr std::size_t kExportEntry = 24; // class, flags, parent, size, offset, template, checksum
constexpr std::size_t kExportOffset = 12;
constexpr std::size_t kPropertyHead = 8; // name u16, type u16, size u32 (counting itself)
constexpr std::size_t kMostNames = 1u << 16;

// A CR2W struct's properties from `at` (its zero byte), each by name to its type and value; nullopt when it runs out of
// the bytes. `at` moves past it.
using Properties = std::unordered_map<std::string, std::pair<std::string, std::string>>;
std::optional<Properties> structAt(const std::string& bytes, std::size_t& at, const std::vector<std::string>& names)
{
    if (at >= bytes.size() || bytes[at] != 0)
        return std::nullopt;
    ++at;
    Properties properties;
    for (;;) {
        if (at + 2 > bytes.size())
            return std::nullopt;
        const std::uint16_t name = u16(bytes, at);
        if (name == 0) {
            at += 2;
            return properties;
        }
        if (at + kPropertyHead > bytes.size())
            return std::nullopt;
        const std::uint16_t type = u16(bytes, at + 2);
        const std::uint32_t size = u32(bytes, at + 4);
        if (name >= names.size() || type >= names.size() || size < 4 || size > bytes.size() - at - 4)
            return std::nullopt;
        properties[names[name]] = {names[type], bytes.substr(at + kPropertyHead, size - 4)};
        at += 4 + size;
    }
}

// A Vector property's x, y, z (a struct of X, Y, Z, W floats).
std::optional<std::array<double, 3>> vectorOf(const std::string& value, const std::vector<std::string>& names)
{
    std::size_t at = 0;
    const auto parts = structAt(value, at, names);
    if (!parts)
        return std::nullopt;
    std::array<double, 3> xyz{};
    const char* axes[] = {"X", "Y", "Z"};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto part = parts->find(axes[i]);
        if (part == parts->end() || part->second.second.size() != sizeof(float))
            return std::nullopt;
        float f = 0;
        std::memcpy(&f, part->second.second.data(), sizeof f);
        xyz[i] = f;
    }
    return xyz;
}

} // namespace

std::vector<MapPin> mapPins(const std::string& cr2w)
{
    if (cr2w.size() < kCr2wTables + kCr2wTable * (kExportsTable + 1) || u32(cr2w, 0) != kCr2wMagic)
        return {};
    const auto table = [&](std::size_t i) { return std::pair(u32(cr2w, kCr2wTables + kCr2wTable * i), u32(cr2w, kCr2wTables + kCr2wTable * i + 4)); };
    const auto [strings, stringsSize] = table(kStringsTable);
    const auto [namesAt, nameCount] = table(kNamesTable);
    const auto [exportsAt, exportCount] = table(kExportsTable);
    if (strings > cr2w.size() || stringsSize > cr2w.size() - strings || nameCount > kMostNames ||
        namesAt > cr2w.size() || nameCount * kNameEntry > cr2w.size() - namesAt || exportCount == 0 ||
        exportsAt > cr2w.size() || kExportEntry > cr2w.size() - exportsAt)
        return {};
    std::vector<std::string> names;
    for (std::uint32_t i = 0; i < nameCount; ++i) {
        const std::uint32_t offset = u32(cr2w, namesAt + kNameEntry * i);
        if (offset >= stringsSize)
            return {};
        const std::string_view rest(cr2w.data() + strings + offset, stringsSize - offset);
        names.emplace_back(rest.substr(0, rest.find('\0')));
    }
    // The resource's export: its one property, the pins' array (a count, then each pin's struct).
    std::size_t at = u32(cr2w, exportsAt + kExportOffset);
    const auto resource = structAt(cr2w, at, names);
    const auto array = resource ? resource->find("mappinsInfo") : Properties::const_iterator{};
    if (!resource || array == resource->end() || array->second.second.size() < 4)
        return {};
    const std::string& items = array->second.second;
    const std::uint32_t count = u32(items, 0);
    std::vector<MapPin> pins;
    at = 4;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto pin = structAt(items, at, names);
        if (!pin)
            return {};
        const auto field = [&](const char* name) { const auto found = pin->find(name); return found == pin->end() ? nullptr : &found->second; };
        const auto nameOf = [&](const auto* value) { return value && value->second.size() == 2 && u16(value->second, 0) < names.size() ? names[u16(value->second, 0)] : std::string(); };
        const auto* where = field("fastTravelTeleportWayPointPosition");
        if (!where)
            where = field("entityPosition");
        const auto xyz = where ? vectorOf(where->second, names) : std::nullopt;
        if (!xyz)
            continue;
        pins.push_back({nameOf(field("entityName")), nameOf(field("entityType")), (*xyz)[0], (*xyz)[1], (*xyz)[2]});
    }
    return pins;
}

} // namespace xm::red3
