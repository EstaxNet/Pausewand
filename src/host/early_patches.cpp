// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/early_patches.hpp"
#include "host/log.hpp"

#include "core/build.hpp"
#include "core/start_patches.hpp"
#include "store/store.hpp"

#include <windows.h>

#include <chrono>
#include <thread>
#include <vector>

namespace xm {
namespace {

// What writeEarlyPatches wrote, and where: its thread's, then giveBackEarlyPatches' once that one is over.
std::uintptr_t g_code = 0;
std::vector<start_patches::Patch> g_written;

} // namespace

void writeEarlyPatches(const std::filesystem::path& playerDir, const std::string& game, std::stop_token stop)
{
    Store store;
    std::string error; // said when the store is opened for good
    const std::filesystem::path player = playerDir / L"player.pak";
    if (!store.open(player, error))
        return;
    const auto found = start_patches::read(store.read(start_patches::fileOf(game)).value_or(""));
    if (!found)
        return;
    std::vector<start_patches::Patch> left = found->patches;
    std::erase_if(left, [](const start_patches::Patch& patch) { return !patch.on; });

    constexpr auto kPass = std::chrono::milliseconds(5); // often: the first film is asked for within the first second in some games
    HMODULE code = nullptr;
    for (; !left.empty() && !stop.stop_requested(); std::this_thread::sleep_for(kPass)) {
        if (!code) {
            code = GetModuleHandleA(found->library.empty() ? nullptr : found->library.c_str());
            if (!code)
                continue;
            wchar_t path[MAX_PATH] = {};
            GetModuleFileNameW(code, path, MAX_PATH);
            if (exeBuild(path) != found->build) {
                log("start patches: found in another build of the game, not written before the module looks for them");
                return;
            }
            g_code = reinterpret_cast<std::uintptr_t>(code);
        }
        std::erase_if(left, [&](const start_patches::Patch& patch) {
            const auto put = start_patches::put(g_code, patch, true);
            if (put == detour::Patched::Written) {
                g_written.push_back(patch);
                log("start patch written before the first picture"); // not where: a sealed manifest keeps it
            }
            return put == detour::Patched::Written || put == detour::Patched::Refused;
        });
    }
}

void giveBackEarlyPatches()
{
    for (const start_patches::Patch& patch : g_written)
        if (start_patches::put(g_code, patch, false) != detour::Patched::Written)
            log("a start patch could not be given back");
    g_written.clear();
}

} // namespace xm
