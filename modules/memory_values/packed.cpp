// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "packed.hpp"
#include "../common/executable_path.hpp"
#include "../common/module.hpp"

#include "core/mod_loader.hpp"
#include "cry/pak.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <span>

namespace xm::memory::packed {
namespace {

constexpr std::size_t kRsaBlock = 256;   // an index's encrypted block: one RSA-2048 block
constexpr std::size_t kRsaPlain = 255;   // what each gives: the block's value less its leading zero byte
constexpr std::size_t kAesBlock = 16;
constexpr std::size_t kMostIndex = 64u << 20; // no index is this large
constexpr std::uint64_t kMostFile = 256u << 20; // nor a file, packed or not: a damaged size is refused before it is allocated

// An RSA public key (PKCS#1 DER: modulus, exponent) as BCrypt imports it.
struct RsaKey {
    std::vector<std::uint8_t> modulus, exponent;
};

// The DER length at `i` (one byte, or 0x8n then n bytes), advancing `i`; none past the end.
std::optional<std::size_t> derLength(std::span<const std::uint8_t> der, std::size_t& i)
{
    if (i >= der.size())
        return std::nullopt;
    const std::uint8_t first = der[i++];
    constexpr std::uint8_t kLong = 0x80;
    if (first < kLong)
        return first;
    std::size_t length = 0;
    for (std::uint8_t n = first & ~kLong; n > 0; --n) {
        if (i >= der.size())
            return std::nullopt;
        length = length << 8 | der[i++];
    }
    return length;
}

std::optional<RsaKey> rsaKeyOf(std::span<const std::uint8_t> der)
{
    constexpr std::uint8_t kSequence = 0x30, kInteger = 0x02;
    std::size_t i = 0;
    if (der.empty() || der[i++] != kSequence || !derLength(der, i))
        return std::nullopt;
    RsaKey key;
    for (std::vector<std::uint8_t>* part : {&key.modulus, &key.exponent}) {
        if (i >= der.size() || der[i++] != kInteger)
            return std::nullopt;
        const auto length = derLength(der, i);
        if (!length || *length > der.size() - i)
            return std::nullopt;
        part->assign(der.begin() + static_cast<std::ptrdiff_t>(i), der.begin() + static_cast<std::ptrdiff_t>(i + *length));
        i += *length;
        while (part->size() > 1 && part->front() == 0) // DER's sign byte
            part->erase(part->begin());
    }
    return key;
}

// The RSA public keys written in the executable (PEM, "BEGIN RSA PUBLIC KEY").
std::vector<RsaKey> executableKeys()
{
    std::ifstream in(xm::modules::executablePath(), std::ios::binary);
    const std::string exe{std::istreambuf_iterator<char>(in), {}};
    std::vector<RsaKey> keys;
    constexpr std::string_view kBegin = "-----BEGIN RSA PUBLIC KEY-----", kEnd = "-----END RSA PUBLIC KEY-----";
    constexpr std::size_t kMostPem = 2048;
    for (std::size_t at = exe.find(kBegin); at != std::string::npos; at = exe.find(kBegin, at + 1)) {
        const std::size_t end = exe.find(kEnd, at);
        if (end == std::string::npos || end - at > kMostPem)
            continue;
        const std::string body = exe.substr(at + kBegin.size(), end - at - kBegin.size());
        DWORD size = 0;
        if (!CryptStringToBinaryA(body.c_str(), static_cast<DWORD>(body.size()), CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr))
            continue;
        std::vector<std::uint8_t> der(size);
        if (CryptStringToBinaryA(body.c_str(), static_cast<DWORD>(body.size()), CRYPT_STRING_BASE64, der.data(), &size, nullptr, nullptr))
            if (auto key = rsaKeyOf(der))
                keys.push_back(std::move(*key));
    }
    return keys;
}

// An encrypted index decrypted with `key` (each block's value to the power of the public exponent): none when BCrypt
// refuses.
std::optional<std::vector<std::uint8_t>> decryptIndex(const RsaKey& key, std::span<const std::uint8_t> encrypted)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0)
        return std::nullopt;
    std::vector<std::uint8_t> blob(sizeof(BCRYPT_RSAKEY_BLOB) + key.exponent.size() + key.modulus.size());
    auto* header = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob.data());
    header->Magic = BCRYPT_RSAPUBLIC_MAGIC;
    header->BitLength = static_cast<ULONG>(key.modulus.size() * 8);
    header->cbPublicExp = static_cast<ULONG>(key.exponent.size());
    header->cbModulus = static_cast<ULONG>(key.modulus.size());
    std::memcpy(blob.data() + sizeof(BCRYPT_RSAKEY_BLOB), key.exponent.data(), key.exponent.size());
    std::memcpy(blob.data() + sizeof(BCRYPT_RSAKEY_BLOB) + key.exponent.size(), key.modulus.data(), key.modulus.size());
    BCRYPT_KEY_HANDLE handle = nullptr;
    std::optional<std::vector<std::uint8_t>> plain;
    if (key.modulus.size() == kRsaBlock &&
        BCryptImportKeyPair(algorithm, nullptr, BCRYPT_RSAPUBLIC_BLOB, &handle, blob.data(), static_cast<ULONG>(blob.size()), 0) == 0) {
        plain.emplace();
        std::uint8_t block[kRsaBlock], out[kRsaBlock];
        for (std::size_t at = 0; at + kRsaBlock <= encrypted.size(); at += kRsaBlock) {
            std::memcpy(block, encrypted.data() + at, kRsaBlock);
            ULONG done = 0;
            // The public key's operation, unpadded: the block's value to the power of the exponent, as the game's tools.
            if (BCryptEncrypt(handle, block, kRsaBlock, nullptr, nullptr, 0, out, kRsaBlock, &done, BCRYPT_PAD_NONE) != 0 ||
                done != kRsaBlock) {
                plain.reset();
                break;
            }
            plain->insert(plain->end(), out + (kRsaBlock - kRsaPlain), out + kRsaBlock);
        }
        BCryptDestroyKey(handle);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return plain;
}

// `data`'s ranges decrypted in place with AES-128 in ECB mode.
bool decryptRanges(const archives::AesRanges& aes, std::vector<std::uint8_t>& data)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0)
        return false;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool done = BCryptSetProperty(algorithm, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_ECB)),
                                  sizeof(BCRYPT_CHAIN_MODE_ECB), 0) == 0 &&
                BCryptGenerateSymmetricKey(algorithm, &key, nullptr, 0, const_cast<PUCHAR>(aes.key), sizeof(aes.key), 0) == 0;
    for (const auto& [start, end] : aes.ranges) {
        if (!done)
            break;
        if (end > data.size() || (end - start) % kAesBlock)
            continue; // a range past the file: the padding's
        ULONG out = 0;
        done = BCryptDecrypt(key, data.data() + start, static_cast<ULONG>(end - start), nullptr, nullptr, 0, data.data() + start,
                             static_cast<ULONG>(end - start), &out, 0) == 0;
    }
    if (key)
        BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return done;
}

std::optional<std::vector<std::uint8_t>> readAll(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in), {}};
}

// `size` bytes of `data` from `offset`; none when they are not there.
std::optional<std::vector<std::uint8_t>> readAt(const std::filesystem::path& data, std::uint64_t offset, std::uint64_t size)
{
    if (size > kMostFile)
        return std::nullopt;
    std::ifstream in(data, std::ios::binary);
    std::vector<std::uint8_t> bytes(size);
    if (!in.seekg(static_cast<std::streamoff>(offset)) ||
        !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        return std::nullopt;
    return bytes;
}

// An archive's index beside the executable, by the archive's name.
std::string indexFile(const std::string& name)
{
    return name + ".bhd";
}

} // namespace

bool present(const std::filesystem::path& folder, const std::string& name)
{
    std::error_code error;
    return std::filesystem::exists(folder / indexFile(name), error);
}

Archives::Located Archives::locate(const std::string& path) const
{
    const std::uint64_t hash = archives::pathHash(path);
    for (const Archive& archive : archives_)
        if (const auto found = archive.files.find(hash); found != archive.files.end())
            return {&archive, &found->second};
    return {};
}

std::optional<std::filesystem::path> Archives::replaced(const std::string& path) const
{
    std::error_code error;
    for (const std::filesystem::path& mod : mods_)
        if (std::filesystem::path file = mod / std::filesystem::path(path).relative_path(); std::filesystem::is_regular_file(file, error))
            return file;
    return std::nullopt;
}

std::string Archives::open(const std::filesystem::path& folder, const std::vector<std::string>& names, const std::string& addOn)
{
    if (const auto loader = modLoader())
        for (const std::string& package : loader->packages)
            mods_.emplace_back(std::u8string(package.begin(), package.end()));
    const std::vector<RsaKey> keys = executableKeys();
    if (keys.empty())
        return "no RSA public key in the executable";
    const auto openOne = [&](const std::string& name) -> std::string {
        const std::string file = indexFile(name);
        const auto encrypted = readAll(folder / file);
        if (!encrypted || encrypted->size() > kMostIndex)
            return file + " not read";
        for (const RsaKey& key : keys) {
            // The first block tells the key: it gives the index's magic.
            const auto first = decryptIndex(key, std::span<const std::uint8_t>(*encrypted).first(std::min(encrypted->size(), kRsaBlock)));
            if (!first || !archives::isArchiveIndex(*first))
                continue;
            auto index = decryptIndex(key, *encrypted);
            auto files = index ? archives::archiveFiles(*index) : std::nullopt;
            if (!files)
                return file + ": its index does not read";
            archives_.push_back({folder / (name + ".bdt"), std::move(*index), std::move(*files)});
            return {};
        }
        return file + ": none of the executable's keys decrypts it";
    };
    for (const std::string& name : names)
        if (std::string failed = openOne(name); !failed.empty())
            return failed;
    if (!addOn.empty() && present(folder, addOn)) // failing, it takes nothing from the game's own
        if (const std::string failed = openOne(addOn); !failed.empty())
            xm::modules::say("add-on's archive: " + failed);
    return {};
}

std::optional<std::vector<std::uint8_t>> Archives::read(const std::string& path) const
{
    if (const auto file = replaced(path))
        return readAll(*file);
    const auto [archive, file] = locate(path);
    if (!archive)
        return std::nullopt;
    auto data = readAt(archive->data, file->offset, file->padded);
    if (!data)
        return std::nullopt;
    if (file->aesAt) {
        const auto aes = archives::aesRanges(archive->index, file->aesAt);
        if (!aes || !decryptRanges(*aes, *data))
            return std::nullopt;
    }
    if (file->size && file->size < data->size())
        data->resize(file->size);
    return data;
}

std::optional<std::vector<std::uint8_t>> Archives::readPart(const std::string& path, std::uint64_t offset, std::uint64_t size) const
{
    if (const auto file = replaced(path)) {
        std::error_code error;
        const std::uint64_t whole = std::filesystem::file_size(*file, error);
        return error || offset > whole || size > whole - offset ? std::nullopt : readAt(*file, offset, size);
    }
    const auto [archive, file] = locate(path);
    if (!archive || offset > file->padded || size > file->padded - offset)
        return std::nullopt;
    // Read from the first AES block the part starts in, to the last it ends in: whole blocks decrypt.
    const std::uint64_t from = offset - offset % kAesBlock;
    const std::uint64_t to = std::min<std::uint64_t>(file->padded, (offset + size + kAesBlock - 1) / kAesBlock * kAesBlock);
    auto data = readAt(archive->data, file->offset + from, to - from);
    if (!data)
        return std::nullopt;
    if (file->aesAt) {
        const auto aes = archives::aesRanges(archive->index, file->aesAt);
        if (!aes)
            return std::nullopt;
        // The ranges crossing the part, moved to its start (each range's start is a block's, so is `from`).
        archives::AesRanges crossing;
        std::memcpy(crossing.key, aes->key, sizeof(crossing.key));
        for (const auto& [start, end] : aes->ranges)
            if (start < to && end > from)
                crossing.ranges.emplace_back(std::max(start, from) - from, std::min(end, to) - from);
        if (!crossing.ranges.empty() && !decryptRanges(crossing, *data))
            return std::nullopt;
    }
    return std::vector<std::uint8_t>(data->begin() + static_cast<std::ptrdiff_t>(offset - from),
                                     data->begin() + static_cast<std::ptrdiff_t>(offset - from + size));
}

std::optional<std::vector<std::uint8_t>> unpack(const std::filesystem::path& folder, std::span<const std::uint8_t> file)
{
    const auto packed = archives::compressed(file);
    constexpr std::string_view kOodleFormat = "KRAK", kZlibFormat = "DFLT";
    if (packed && packed->format == kZlibFormat)
        return cry::unzlib(packed->body, packed->size);
    if (!packed || packed->format != kOodleFormat || packed->size > kMostFile)
        return std::nullopt;
    // The game's own Oodle library, loaded once from its folder.
    using Decompress = long long (*)(const void* in, long long inSize, void* out, long long outSize, int fuzzSafe, int checkCrc,
                                     int verbosity, void* base, long long baseSize, void* callback, void* user, void* memory,
                                     long long memorySize, int phase);
    static std::once_flag loading;
    static Decompress decompress = nullptr;
    std::call_once(loading, [&] {
        // No throwing overloads: an exception here ends the pictures' detached thread, and the game with it.
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(folder, error))
            if (entry.path().filename().native().starts_with(L"oo2core") && entry.path().extension().native() == L".dll")
                if (const HMODULE oodle = LoadLibraryW(entry.path().c_str()))
                    if ((decompress = reinterpret_cast<Decompress>(GetProcAddress(oodle, "OodleLZ_Decompress"))))
                        break;
    });
    if (!decompress)
        return std::nullopt;
    std::vector<std::uint8_t> out(packed->size);
    constexpr int kFuzzSafe = 0, kNoCrcCheck = 0, kQuiet = 0, kAllThreadPhases = 3;
    const long long done = decompress(packed->body.data(), static_cast<long long>(packed->body.size()), out.data(),
                                      static_cast<long long>(out.size()), kFuzzSafe, kNoCrcCheck, kQuiet, nullptr, 0, nullptr, nullptr,
                                      nullptr, 0, kAllThreadPhases);
    if (done != static_cast<long long>(out.size()))
        return std::nullopt;
    return out;
}

std::vector<std::uint8_t> pixels(const std::filesystem::path& folder, const std::optional<std::vector<std::uint8_t>>& file, int& width,
                                 int& height, std::string& error)
{
    const auto texture = file ? unpack(folder, *file) : std::nullopt;
    const auto dds = texture ? archives::firstTexture(*texture) : std::nullopt;
    if (!dds) {
        error = "not unpacked";
        return {};
    }
    return xm::cry::decodeDds(std::string_view(reinterpret_cast<const char*>(dds->data()), dds->size()), width, height, error);
}

} // namespace xm::memory::packed
