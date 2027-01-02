// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A manifest read for the game's build that runs: on another one than its own (an update, another store's executable), the
// addresses it names in the executable are looked for by its exe= base lines, and it is read again with those found.
// Header only; called once, as the module starts.

#include "../common/executable_path.hpp"
#include "../common/manifest_search.hpp" // forGame
#include "../common/module.hpp"

#include "core/build.hpp"
#include "core/executable.hpp"
#include "core/own_memory.hpp"
#include "unreal/manifest.hpp"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <format>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xm::modules {

// Whether the game running is the build its manifest was made on, or is read for: its addresses in the executable hold for
// that one only.
inline bool onItsBuild(const Manifest& manifest)
{
    return exeBuild(executablePath()) == manifest.build;
}

// Tells whether words of a line, which name an address of the executable, name one that does not hold in the build running:
// another build's, or one not found there. `manifest` must outlive it.
inline auto astrayIn(const Manifest& manifest)
{
    return [&manifest, itsBuild = onItsBuild(manifest)](std::string_view words) { return !itsBuild || namesLost(manifest, words); };
}

// Where the line's address lies in the executable loaded at `exe`, from its base; none when nothing sure leads to it.
inline std::optional<std::uint32_t> foundIn(std::uintptr_t exe, const ExeBase& line)
{
    std::uintptr_t at = executable::findOnly(exe, line.signature);
    const auto lead = [&at](int displacement, int next) {
        const auto by = at ? own_memory::readAs<std::int32_t>(at + displacement) : std::nullopt;
        at = by ? at + next + static_cast<std::intptr_t>(*by) : 0;
    };
    if (!line.code)
        lead(line.displacement, line.next);
    if (line.then && at) {
        constexpr std::uint8_t kModes = 0xC7, kFromHere = 0x05; // the byte before a displacement counted from the instruction
        if ((own_memory::readAs<std::uint8_t>(at + *line.then - 1).value_or(0) & kModes) != kFromHere)
            return std::nullopt; // a function an update changed: what it has there would lead anywhere
        lead(*line.then, *line.then + static_cast<int>(sizeof(std::int32_t)));
    }
    const auto [first, end] = executable::extent(exe);
    return at > first && at < end ? std::optional(static_cast<std::uint32_t>(at - first)) : std::nullopt;
}

// Where the build running has the addresses of the exe= base lines: by theirs in the manifest's own build.
struct Places {
    std::map<std::uint32_t, std::uint32_t> of;
    std::vector<std::uint32_t> lost; // those standing for an address not found
};

inline Places placesOf(const std::vector<ExeBase>& lines)
{
    const std::uintptr_t exe = executable::base();
    std::vector<std::future<std::optional<std::uint32_t>>> searches; // at once: each reads the whole code of a large game
    for (const ExeBase& line : lines)
        searches.push_back(std::async(std::launch::async, [exe, &line] { return foundIn(exe, line); }));
    // What is not found gets a place past the executable's end, one each: its own address may be another's in this build.
    const auto [first, end] = executable::extent(exe);
    auto nowhere = static_cast<std::uint32_t>(end - first);
    Places places;
    for (std::size_t i = 0; i < searches.size(); ++i) {
        const auto there = searches[i].get();
        places.of[lines[i].address] = there.value_or(nowhere);
        if (!there) {
            places.lost.push_back(nowhere);
            nowhere += sizeof(void*); // aligned, as the lines' tables must be
        }
        const std::string where = there ? std::format("at +{:#x}", *there) : "its signature is not in this game's code, or there twice";
        say(std::format("base {}: {}", lines[i].name, where));
    }
    return places;
}

// parseManifest's, for the build running. What is not found there is in `lost`: its lines are to be left out.
inline std::optional<Manifest> parseForThisBuild(const std::string& text, std::string& error)
{
    std::optional<Manifest> manifest = parseManifest(text, error);
    if (!manifest || manifest->exeBases.empty() || !forGame(manifest->exe) || onItsBuild(*manifest))
        return manifest;
    const auto started = std::chrono::steady_clock::now();
    Places places = placesOf(manifest->exeBases);
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    std::string moved = movedTo(text, places.of), why;
    std::optional<Manifest> here = parseManifest(moved, why);
    SecureZeroMemory(moved.data(), moved.size()); // a sealed manifest's text
    if (!here) {
        say("read for another build: " + why);
        return manifest;
    }
    here->build = exeBuild(executablePath());
    say(std::format("the executable is another build: made on {}, running {}; {} of its {} addresses found in {} ms", manifest->build, here->build,
                    places.of.size() - places.lost.size(), places.of.size(), took.count()));
    here->buildVersion.clear(); // the other build's
    here->lost = std::move(places.lost);
    return here;
}

} // namespace xm::modules
