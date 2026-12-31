// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The base and patch lines of a kit that reads nothing else in the game's code (memory::StartPatches): switches of the
// menu's own page, for what the game does before any save. On a thread of their own: these kits' workers first wait for
// the game or read its files, and its first screens would be over. Where they lie is kept for the next run, which writes
// those left on before the game's first picture (core/start_patches). Header only.

#include "executable_path.hpp"
#include "found_bases.hpp"
#include "manifest_start.hpp"
#include "module.hpp"
#include "stored.hpp"

#include "core/build.hpp"
#include "core/executable.hpp"
#include "core/start_patches.hpp"

#include <pausewand.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace xm::modules {

// What a line is found by, kept with where it was: a manifest that says it otherwise has it looked for again. Its hash only:
// the player's store is open to all, a sealed manifest's signatures are not.
inline std::string foundBy(const memory::StartPatches& lines, const memory::CodePatch& patch)
{
    const std::string& signature = lines.baseOf(patch)->signature; // there: the manifest was read
    return std::format("{:016X}", std::hash<std::string>{}(std::format("{}+{:X}", signature, patch.place.offset)));
}

// Where the lines lie in the game's code, looked for now; one whose base is missing (said) keeps no byte.
inline start_patches::Found lookForPatches(const memory::StartPatches& lines, std::uintptr_t code)
{
    FoundBases bases;
    bases.of(lines.bases);
    if (!bases.look([code](const std::string& signature) { return executable::find(code, signature); }))
        bases.sayMissing();
    start_patches::Found found;
    for (const memory::CodePatch& line : lines.patches) {
        start_patches::Patch patch{.written = line.bytes, .from = foundBy(lines, line)};
        if (const auto at = bases.addressOf(line.place)) {
            patch.at = static_cast<std::uint32_t>(*at - code);
            patch.original.resize(line.bytes.size());
            if (!own_memory::readBytes(*at, patch.original.data(), patch.original.size()))
                patch.original.clear();
        }
        found.patches.push_back(std::move(patch));
    }
    return found;
}

struct StartSwitch {
    bool on = false;      // the menu's switch (read through atomic_ref)
    bool refused = false; // the thread's: the code cannot be written, not tried again until the switch changes
};

// The file holding the game's code ("" for its executable), once it is loaded.
inline HMODULE waitForLibrary(const std::string& library)
{
    constexpr auto kPass = std::chrono::milliseconds(10); // often: its first film may start right after
    HMODULE loaded = nullptr;
    while (!(loaded = GetModuleHandleA(library.empty() ? nullptr : library.c_str())))
        std::this_thread::sleep_for(kPass);
    return loaded;
}

// The code at `code` made as the switches ask, once; `found` holds how they stand then.
inline void followSwitches(const memory::StartPatches& lines, StartSwitch* states, std::uintptr_t code, start_patches::Found& found)
{
    for (std::size_t i = 0; i < found.patches.size(); ++i) {
        start_patches::Patch& patch = found.patches[i];
        const bool on = labelOn(lines.patches, states, i);
        states[i].refused = states[i].refused && on == patch.on;
        patch.on = on;
        const auto put = states[i].refused ? std::nullopt : start_patches::put(code, patch, on);
        if (put == detour::Patched::Refused)
            states[i].refused = true;
        if (put && put != detour::Patched::Busy)
            say(std::format("patch {}: {}", lines.patches[i].label,
                            states[i].refused ? "the game's code cannot be written" : on ? "written" : "given back"));
    }
}

// Those switches, kept from now on; called once, as the module starts. `lines` live as long as the game.
// `library`: the file holding the game's code ("" for its executable), waited for until it is loaded.
inline void addStartPatches(const PwHost* host, const memory::StartPatches& lines, const std::string& library = "")
{
    const std::string file = start_patches::fileOf(executablePath().stem().string());
    const std::string last = stored(host, file).value_or("");
    if (lines.patches.empty()) {
        if (!last.empty()) // an older manifest's: no switch is left to turn them off, the host must not write them again
            host->fileWrite(file.c_str(), "", 0);
        return;
    }
    static std::unique_ptr<StartSwitch[]> states;
    states = std::make_unique<StartSwitch[]>(lines.patches.size());
    start_patches::Found kept = start_patches::read(last).value_or(start_patches::Found{});
    const bool same = kept.library == library &&
                      std::ranges::equal(kept.patches, lines.patches, [&](const start_patches::Patch& patch, const memory::CodePatch& line) {
                          return patch.written == line.bytes && patch.from == foundBy(lines, line);
                      });
    if (same) // as left, and so already written: not given back before the menu puts its settings back
        for (std::size_t i = 0; i < lines.patches.size(); ++i)
            states[i].on = kept.patches[i].on;
    addLabelSwitches(host, [host](const memory::CodePatch&) { return menuPage(host); }, lines.patches, states.get());

    std::thread([&lines, file, library, same, kept = std::move(kept)]() mutable {
        const HMODULE loaded = waitForLibrary(library);
        const auto code = reinterpret_cast<std::uintptr_t>(loaded);
        const std::string build = exeBuild(modulePath(loaded));
        // Another build of the game: bytes written blindly would close it, at each start from the next on. None in part.
        if (build != g_header->build && memory::pastSignature(lines)) {
            say("start patches left out: made on another build of the game, past what their signatures tell");
            g_host->fileWrite(file.c_str(), "", 0);
            return;
        }
        start_patches::Found found = kept;
        if (!same || kept.build != build) {
            if (kept.build == build) // another manifest's, maybe written already: given back before the search
                for (const start_patches::Patch& patch : kept.patches)
                    start_patches::put(code, patch, false);
            found = lookForPatches(lines, code);
            found.library = library, found.build = build;
        }
        const bool whole = std::ranges::none_of(found.patches, [](const start_patches::Patch& patch) { return patch.original.empty(); });
        for (constexpr auto kPass = std::chrono::milliseconds(200);; std::this_thread::sleep_for(kPass)) {
            followSwitches(lines, states.get(), code, found);
            if (whole && found != kept) { // one not found is looked for again next time
                kept = found;
                const std::string text = start_patches::toText(found);
                g_host->fileWrite(file.c_str(), text.data(), text.size());
            }
        }
    }).detach();
}

} // namespace xm::modules
