// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Sealed packs: a game's manifest and theme, encrypted (AES-256-GCM) and signed (ECDSA P-256 over SHA-256), so that a
// player module ships them unreadable in a text editor and refuses them once modified. The module holds the decryption
// key: this deters copying and editing, it does not stop someone who reads the module's memory. A pack is sealed for one
// menu version (versionSecret): a newer menu opens only packs sealed again for it. Windows CNG (bcrypt),
// no other dependency. No key lives in this code: tools pass them in.
//
// Layout: "XMPK", version (u32), nonce (12), tag (16), ciphertext size (u32), ciphertext, signature (64: r then s).
// The signature covers everything before it. The plaintext is a list of files: name size (u32), name, data size (u32),
// data. Integers are little-endian.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

namespace xm::pack {

using Bytes = std::vector<std::uint8_t>;
using Files = std::vector<std::pair<std::string, std::string>>; // name ("manifest", "theme"), content

struct KeyPair {
    std::array<std::uint8_t, 32> secret{}; // the AES key, shared by sealing tools and modules
    Bytes privateKey;                      // BCRYPT_ECCPRIVATE_BLOB: sealing tools only
    Bytes publicKey;                       // BCRYPT_ECCPUBLIC_BLOB: in modules
};

// Random bytes from the system RNG (BCryptGenRandom); false if Windows refuses.
bool randomBytes(std::uint8_t* out, std::size_t size);

// New random keys. nullopt and `error` set if Windows refuses.
std::optional<KeyPair> newKeys(std::string& error);

// The key packs are sealed with for one version of the menu ("0.7.1"): `secret` hashed with that version, so that a pack
// opens with that menu only, a newer one needing its packs sealed again (a copy taken from one menu goes stale with the
// next). None for an empty version, or when Windows refuses.
std::optional<std::array<std::uint8_t, 32>> versionSecret(std::span<const std::uint8_t, 32> secret, std::string_view menuVersion);

// The files encrypted with `secret` and signed with `privateKey`. Empty and `error` set on failure.
Bytes seal(const Files& files, std::span<const std::uint8_t, 32> secret, std::span<const std::uint8_t> privateKey, std::string& error);

// How open()'s error starts when the signature holds but the encryption does not: another key, or another menu version's.
inline constexpr std::string_view kCannotDecrypt = "cannot decrypt";

// The files of a pack, once its signature (`publicKey`) and its encryption (`secret`) both hold; nullopt and `error` set
// otherwise (not a pack, modified, sealed with other keys).
std::optional<Files> open(std::span<const std::uint8_t> pack, std::span<const std::uint8_t, 32> secret,
                          std::span<const std::uint8_t> publicKey, std::string& error);

// Overwrites the files' names and contents with zeros, once read: their memory, freed, would keep them until reused.
void wipe(Files& files);

// The content of the file `name` in `files`, or nullptr.
const std::string* find(const Files& files, std::string_view name);

} // namespace xm::pack
