#pragma once

// A player module's manifest, found in Pausewand.pak: the running game's, among the sealed packs (*.pwpack) then the
// plain manifests (*.manifest) of modules/, with the theme and translations a pack holds besides. Shared by the player
// modules of every engine; each passes its own parser. Header only: a module that opens packs includes its keys
// (pack_keys.inc, XM_PACK_KEYS) before this file, so that they stay in its own code.

#include "core/manifest.hpp"
#include "pack/pack.hpp"
#include "stored.hpp"

#include <pausewand.h>
#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::modules {

// What a sealed pack holds, opened with the keys this module was built with; nullopt if it has none.
// A debugger is attached to this process: a sealed pack is not opened then (someone reading the module as it runs would
// see the key and the manifest). Not a lock: it is turned off in minutes; it keeps a casual look out.
inline bool beingDebugged()
{
    return IsDebuggerPresent() != FALSE;
}

inline std::optional<xm::pack::Files> openPack(const std::string& content, std::string& error)
{
#ifdef XM_PACK_KEYS
    if (beingDebugged()) {
        error = "a debugger is attached: sealed packs are not opened";
        return std::nullopt;
    }
    const xm::pack::Bytes bytes(content.begin(), content.end());
    std::array<std::uint8_t, 32> secret{}; // kept as shares that XOR back to it; whole only here, on the stack
    for (const auto& share : xm::packkeys::kSecretShares)
        for (std::size_t i = 0; i < secret.size(); ++i)
            secret[i] ^= share[i];
    auto key = xm::pack::versionSecret(secret, xm::menuVersion()); // packs are sealed for one menu version
    SecureZeroMemory(secret.data(), secret.size());
    if (!key) {
        error = "no key for this menu's version";
        return std::nullopt;
    }
    auto files = xm::pack::open(bytes, *key, xm::packkeys::kPublic, error);
    SecureZeroMemory(key->data(), key->size());
    if (!files && error.starts_with(xm::pack::kCannotDecrypt))
        error = std::format("sealed for another Pausewand version than this one ({}), or with other keys: its pack needs sealing again",
                            xm::menuVersion());
    return files;
#else
    (void)content;
    error = "this build of the module opens no packs";
    return std::nullopt;
#endif
}

// A file of the game's support: the one sealed with the manifest, else the file the manifest names in modules/.
inline std::optional<std::string> packFile(const PwHost* host, const std::string& sealed, const std::string& name)
{
    return !sealed.empty() ? std::optional(sealed) : stored(host, "modules/" + name);
}

// The running game's executable, whole: a path longer than the buffer comes back cut, filling it, and is asked again.
inline std::filesystem::path runningExecutable()
{
    std::wstring path(MAX_PATH, L' ');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()))) >= path.size() && path.size() < 32768)
        path.resize(path.size() * 2);
    path.resize(length);
    return path;
}

// Whether a manifest's exe line names the running executable, its file name in any case.
inline bool forGame(const std::string& exe)
{
    return _wcsicmp(runningExecutable().filename().c_str(), std::filesystem::path(exe).filename().c_str()) == 0;
}

inline bool endsWith(const std::string& name, std::string_view end)
{
    return name.size() > end.size() && _stricmp(name.c_str() + name.size() - end.size(), end.data()) == 0;
}

// The running game's manifest. `parse(text, error)` reads one (std::optional<Manifest>, with an `exe` field);
// `claims(text)` says whether a manifest is this module's engine at all: another engine's is passed over in silence.
template <class Parse>
auto findManifest(const PwHost* host, Parse parse, const std::function<bool(std::string_view)>& claims, std::string& theme,
                  std::string& translations) -> decltype(parse(std::string(), std::declval<std::string&>()))
{
    const auto say = [host](const std::string& text) { host->log(host, text.c_str()); };
    const auto names = storedNames(host, "modules/");
    const bool debugging = beingDebugged(); // sealed packs are not opened then; said once, not per pack
    if (debugging)
        say("a debugger is attached: sealed packs are not opened (plain manifests still are)");
    for (const std::string& name : names) {
        if (debugging || !endsWith(name, ".pwpack"))
            continue;
        std::string error;
        const auto content = stored(host, name);
        auto files = content ? openPack(*content, error) : std::nullopt;
        const std::string* text = files ? xm::pack::find(*files, "manifest") : nullptr;
        if (text && !claims(*text)) {
            xm::pack::wipe(*files);
            continue;
        }
        auto manifest = text ? parse(*text, error) : std::nullopt;
        const bool ours = manifest && forGame(manifest->exe);
        if (const std::string* sealed = ours ? xm::pack::find(*files, "theme") : nullptr)
            theme = *sealed;
        if (const std::string* sealed = ours ? xm::pack::find(*files, "translations") : nullptr)
            translations = *sealed;
        if (files)
            xm::pack::wipe(*files); // the manifest's text, once parsed
        if (!manifest)
            say(std::format("{}: {}", name, files && !text ? "no manifest in the pack" : error));
        else if (ours) {
            say(name + ": sealed manifest opened");
            return manifest;
        }
    }
    for (const std::string& name : names) {
        if (!endsWith(name, ".manifest"))
            continue;
        const std::string text = stored(host, name).value_or("");
        if (!claims(text))
            continue;
        std::string error;
        auto manifest = parse(text, error);
        if (!manifest)
            say(std::format("{}: {}", name, error));
        else if (forGame(manifest->exe))
            return manifest;
    }
    return std::nullopt;
}

// Every manifest is the module's own (an engine whose manifests have no other reader).
inline bool anyManifest(std::string_view)
{
    return true;
}

} // namespace xm::modules
