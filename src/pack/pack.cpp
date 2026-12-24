// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "pack/pack.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <cstring>
#include <format>

namespace xm::pack {
namespace {

constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kNonce = 12, kTag = 16, kSignature = 64;
constexpr std::size_t kHeader = 4 + 4 + kNonce + kTag + 4;

struct Algorithm {
    BCRYPT_ALG_HANDLE handle = nullptr;
    explicit Algorithm(LPCWSTR id)
    {
        if (BCryptOpenAlgorithmProvider(&handle, id, nullptr, 0) != 0)
            handle = nullptr;
    }
    ~Algorithm()
    {
        if (handle)
            BCryptCloseAlgorithmProvider(handle, 0);
    }
    Algorithm(const Algorithm&) = delete;
    Algorithm& operator=(const Algorithm&) = delete;
};

struct Key {
    BCRYPT_KEY_HANDLE handle = nullptr;
    Key() = default;
    ~Key()
    {
        if (handle)
            BCryptDestroyKey(handle);
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
};

void put32(Bytes& out, std::uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

std::uint32_t get32(const std::uint8_t* at)
{
    return static_cast<std::uint32_t>(at[0]) | static_cast<std::uint32_t>(at[1]) << 8 | static_cast<std::uint32_t>(at[2]) << 16 |
           static_cast<std::uint32_t>(at[3]) << 24;
}

bool random(std::uint8_t* out, std::size_t size)
{
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

std::optional<std::array<std::uint8_t, 32>> sha256(std::span<const std::uint8_t> data)
{
    Algorithm sha(BCRYPT_SHA256_ALGORITHM);
    std::array<std::uint8_t, 32> hash{};
    if (!sha.handle || BCryptHash(sha.handle, nullptr, 0, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), hash.data(),
                                  static_cast<ULONG>(hash.size())) != 0)
        return std::nullopt;
    return hash;
}

// AES-256-GCM, one way or the other. False on failure (a wrong tag when decrypting).
bool gcm(bool encrypt, std::span<const std::uint8_t, 32> secret, std::uint8_t* nonce, std::uint8_t* tag, const std::uint8_t* in,
         std::uint8_t* out, std::size_t size)
{
    Algorithm aes(BCRYPT_AES_ALGORITHM);
    Key key;
    if (!aes.handle ||
        BCryptSetProperty(aes.handle, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                          sizeof(BCRYPT_CHAIN_MODE_GCM), 0) != 0 ||
        BCryptGenerateSymmetricKey(aes.handle, &key.handle, nullptr, 0, const_cast<PUCHAR>(secret.data()), 32, 0) != 0)
        return false;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = kNonce;
    info.pbTag = tag;
    info.cbTag = kTag;
    ULONG done = 0;
    const auto status = encrypt ? BCryptEncrypt(key.handle, const_cast<PUCHAR>(in), static_cast<ULONG>(size), &info, nullptr, 0, out,
                                                static_cast<ULONG>(size), &done, 0)
                                : BCryptDecrypt(key.handle, const_cast<PUCHAR>(in), static_cast<ULONG>(size), &info, nullptr, 0, out,
                                                static_cast<ULONG>(size), &done, 0);
    return status == 0 && done == size;
}

bool importKey(Algorithm& ecdsa, Key& key, LPCWSTR type, std::span<const std::uint8_t> blob)
{
    return ecdsa.handle && BCryptImportKeyPair(ecdsa.handle, nullptr, type, &key.handle, const_cast<PUCHAR>(blob.data()),
                                               static_cast<ULONG>(blob.size()), 0) == 0;
}

} // namespace

std::optional<std::array<std::uint8_t, 32>> versionSecret(std::span<const std::uint8_t, 32> secret, std::string_view menuVersion)
{
    if (menuVersion.empty())
        return std::nullopt;
    constexpr std::string_view kLabel = "Pausewand packs ";
    Bytes material(secret.begin(), secret.end());
    material.insert(material.end(), kLabel.begin(), kLabel.end());
    material.insert(material.end(), menuVersion.begin(), menuVersion.end());
    auto key = sha256(material);
    SecureZeroMemory(material.data(), material.size()); // the secret's copy (a plain fill before the free may be dropped)
    return key;
}

bool randomBytes(std::uint8_t* out, std::size_t size)
{
    return random(out, size);
}

std::optional<KeyPair> newKeys(std::string& error)
{
    KeyPair keys;
    Algorithm ecdsa(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    if (!random(keys.secret.data(), keys.secret.size()) || !ecdsa.handle ||
        BCryptGenerateKeyPair(ecdsa.handle, &key.handle, 256, 0) != 0 || BCryptFinalizeKeyPair(key.handle, 0) != 0) {
        error = "Windows refused to make keys";
        return std::nullopt;
    }
    for (const auto& [type, out] : {std::pair{BCRYPT_ECCPRIVATE_BLOB, &keys.privateKey}, std::pair{BCRYPT_ECCPUBLIC_BLOB, &keys.publicKey}}) {
        ULONG size = 0;
        BCryptExportKey(key.handle, nullptr, type, nullptr, 0, &size, 0);
        out->resize(size);
        if (BCryptExportKey(key.handle, nullptr, type, out->data(), size, &size, 0) != 0) {
            error = "Windows refused to export the keys";
            return std::nullopt;
        }
    }
    return keys;
}

Bytes seal(const Files& files, std::span<const std::uint8_t, 32> secret, std::span<const std::uint8_t> privateKey, std::string& error)
{
    Bytes plain;
    for (const auto& [name, data] : files) {
        put32(plain, static_cast<std::uint32_t>(name.size()));
        plain.insert(plain.end(), name.begin(), name.end());
        put32(plain, static_cast<std::uint32_t>(data.size()));
        plain.insert(plain.end(), data.begin(), data.end());
    }
    Bytes pack{'X', 'M', 'P', 'K'};
    put32(pack, kVersion);
    pack.resize(kHeader - 4);
    std::uint8_t* nonce = pack.data() + 8;
    if (!random(nonce, kNonce)) {
        error = "no random nonce";
        return {};
    }
    put32(pack, static_cast<std::uint32_t>(plain.size()));
    pack.resize(kHeader + plain.size());
    if (!gcm(true, secret, pack.data() + 8, pack.data() + 8 + kNonce, plain.data(), pack.data() + kHeader, plain.size())) {
        error = "encryption failed";
        return {};
    }

    Algorithm ecdsa(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    const auto hash = sha256(pack);
    std::array<std::uint8_t, kSignature> signature{};
    ULONG size = 0;
    if (!hash || !importKey(ecdsa, key, BCRYPT_ECCPRIVATE_BLOB, privateKey) ||
        BCryptSignHash(key.handle, nullptr, const_cast<PUCHAR>(hash->data()), 32, signature.data(), kSignature, &size, 0) != 0 ||
        size != kSignature) {
        error = "signing failed (not a P-256 private key?)";
        return {};
    }
    pack.insert(pack.end(), signature.begin(), signature.end());
    return pack;
}

std::optional<Files> open(std::span<const std::uint8_t> pack, std::span<const std::uint8_t, 32> secret,
                          std::span<const std::uint8_t> publicKey, std::string& error)
{
    if (pack.size() < kHeader + kSignature || std::memcmp(pack.data(), "XMPK", 4) != 0) {
        error = "not a pack";
        return std::nullopt;
    }
    if (get32(pack.data() + 4) != kVersion) {
        error = std::format("pack version {}, this module reads {}", get32(pack.data() + 4), kVersion);
        return std::nullopt;
    }
    const std::size_t size = get32(pack.data() + kHeader - 4);
    if (size != pack.size() - kHeader - kSignature) {
        error = "truncated pack";
        return std::nullopt;
    }
    // The signature first: nothing is decrypted from a modified pack.
    Algorithm ecdsa(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    const auto signed_ = pack.first(kHeader + size);
    const auto hash = sha256(signed_);
    if (!hash || !importKey(ecdsa, key, BCRYPT_ECCPUBLIC_BLOB, publicKey) ||
        BCryptVerifySignature(key.handle, nullptr, const_cast<PUCHAR>(hash->data()), 32, const_cast<PUCHAR>(pack.data() + kHeader + size),
                              kSignature, 0) != 0) {
        error = "signature does not match: modified, or sealed with other keys";
        return std::nullopt;
    }
    std::array<std::uint8_t, kNonce> nonce{};
    std::array<std::uint8_t, kTag> tag{};
    std::memcpy(nonce.data(), pack.data() + 8, kNonce);
    std::memcpy(tag.data(), pack.data() + 8 + kNonce, kTag);
    Bytes plain(size);
    // The plain content is wiped on every way out: freed memory keeps what it held.
    const struct Wipe {
        Bytes& bytes;
        ~Wipe() { SecureZeroMemory(bytes.data(), bytes.size()); }
    } wipePlain{plain};
    if (!gcm(false, secret, nonce.data(), tag.data(), pack.data() + kHeader, plain.data(), size)) {
        error = std::string(kCannotDecrypt) + ": sealed with another key";
        return std::nullopt;
    }
    Files files;
    for (std::size_t at = 0; at < plain.size();) {
        std::string parts[2];
        for (std::string& part : parts) {
            if (plain.size() - at < 4 || plain.size() - at - 4 < get32(plain.data() + at)) {
                error = "malformed content";
                files.emplace_back(std::move(parts[0]), std::move(parts[1])); // the part read so far, wiped too
                wipe(files);
                return std::nullopt;
            }
            const std::size_t length = get32(plain.data() + at);
            part.assign(reinterpret_cast<const char*>(plain.data() + at + 4), length);
            at += 4 + length;
        }
        files.emplace_back(std::move(parts[0]), std::move(parts[1]));
    }
    return files;
}

void wipe(Files& files)
{
    for (auto& [name, data] : files) {
        SecureZeroMemory(name.data(), name.size());
        SecureZeroMemory(data.data(), data.size());
    }
}

const std::string* find(const Files& files, std::string_view name)
{
    for (const auto& [entry, data] : files)
        if (entry == name)
            return &data;
    return nullptr;
}

} // namespace xm::pack
