#pragma once

// Sealed packs: a game's manifest and theme, encrypted (AES-256-GCM) and signed (ECDSA P-256 over SHA-256), so that a
// player module ships them unreadable in a text editor and refuses them once modified. The module holds the decryption
// key: this deters copying and editing, it does not stop someone who reads the module's memory. Windows CNG (bcrypt),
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

// New random keys. nullopt and `error` set if Windows refuses.
std::optional<KeyPair> newKeys(std::string& error);

// The files encrypted with `secret` and signed with `privateKey`. Empty and `error` set on failure.
Bytes seal(const Files& files, std::span<const std::uint8_t, 32> secret, std::span<const std::uint8_t> privateKey, std::string& error);

// The files of a pack, once its signature (`publicKey`) and its encryption (`secret`) both hold; nullopt and `error` set
// otherwise (not a pack, modified, sealed with other keys).
std::optional<Files> open(std::span<const std::uint8_t> pack, std::span<const std::uint8_t, 32> secret,
                          std::span<const std::uint8_t> publicKey, std::string& error);

// Overwrites the files' names and contents with zeros, once read: their memory, freed, would keep them until reused.
void wipe(Files& files);

// The content of the file `name` in `files`, or nullptr.
const std::string* find(const Files& files, std::string_view name);

} // namespace xm::pack
