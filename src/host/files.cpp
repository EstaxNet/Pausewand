// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/files.hpp"

#include "host/log.hpp"

#include <windows.h>

#include <atomic>
#include <thread>

namespace xm {
namespace {

Store g_shipped;
Store g_player;
Layers g_files(g_shipped, g_player);
std::atomic<bool> g_usable = false;

// The id of the process that opened the player's store last, shared by those of the same game: the only one that saves it.
// A game that lingers after it was closed would write its old copy over the new session's. Null: not shared, saved.
DWORD* g_owner = nullptr;

void ownStore(const std::filesystem::path& playerDir)
{
    const std::wstring name = L"Local\\Pausewand-player-" + playerDir.filename().wstring();
    if (const HANDLE shared = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DWORD), name.c_str()))
        g_owner = static_cast<DWORD*>(MapViewOfFile(shared, FILE_MAP_WRITE, 0, 0, sizeof(DWORD))); // kept until the game closes
    if (g_owner)
        std::atomic_ref(*g_owner).store(GetCurrentProcessId());
}

bool ownsStore()
{
    return !g_owner || std::atomic_ref(*g_owner).load() == GetCurrentProcessId();
}

} // namespace

bool openFiles(const std::filesystem::path& dir, const std::filesystem::path& playerDir)
{
    // An install always ships one: none means a broken install (the modules installed later would seem ignored).
    std::error_code ignored;
    std::string error;
    if (!std::filesystem::exists(dir / L"Pausewand.pak", ignored))
        log("Pausewand.pak not found next to the ASI: no module is loaded");
    else if (!g_shipped.open(dir / L"Pausewand.pak", error))
        log("Pausewand.pak: {}; it is left as it is, nothing is loaded from it", error);
    else
        log("Pausewand.pak: {} file(s)", g_shipped.list().size());

    std::filesystem::create_directories(playerDir, ignored);
    const std::filesystem::path player = playerDir / L"player.pak";
    ownStore(playerDir); // before it is read: what the other process saves from now on would be lost
    error.clear();
    const bool opened = g_player.openKept(player, error);
    if (opened && !error.empty())
        log("{}: {}", utf8(player), error);
    if (!opened) {
        log("{}: {}; it is left as it is, nothing is loaded from it nor saved to it", utf8(player), error);
        return false;
    }
    if (const std::size_t moved = g_files.migrate())
        log("{} file(s) moved from Pausewand.pak to {} (settings, saved positions): updates no longer touch them", moved,
            utf8(player));
    g_usable = true;
    log("{}: {} file(s)", utf8(player), g_player.list().size());
    return true;
}

Layers& files()
{
    return g_files;
}

bool filesUsable()
{
    return g_usable && ownsStore();
}

namespace {

constexpr std::string_view kCacheStamp = "cache/game";
std::string g_stamp; // the game's executable, as kept in cache/game

// Empties cache/, but for the stamp, written again; how many of the modules' files went.
std::size_t emptyCache()
{
    g_player.remove(kCacheStamp); // not counted below: the modules' files only
    const std::size_t removed = g_player.remove("cache/");
    g_player.write(std::string(kCacheStamp), g_stamp);
    return removed;
}

} // namespace

void keepCacheFor(const std::filesystem::path& exe)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(exe, error);
    const auto time = std::filesystem::last_write_time(exe, error);
    g_stamp = std::format("{} {}", size, time.time_since_epoch().count());
    if (g_player.read(kCacheStamp) == g_stamp)
        return;
    if (const std::size_t removed = emptyCache())
        log("cache: {} file(s) removed, the game changed", removed);
}

void clearCache()
{
    log("cache: {} file(s) removed by the player", emptyCache());
}

void startSavingFiles()
{
    if (!g_usable)
        return;
    std::thread([] {
        std::string lastError;
        for (;; Sleep(1000)) {
            if (!ownsStore()) {
                log("the game was started again: this one no longer saves {}", utf8(g_player.path()));
                return;
            }
            if (!g_player.dirty())
                continue;
            std::string error;
            if (!g_player.save(error) && error != lastError)
                log("{} not saved: {}", utf8(g_player.path()), error);
            lastError = error;
        }
    }).detach();
}

} // namespace xm
