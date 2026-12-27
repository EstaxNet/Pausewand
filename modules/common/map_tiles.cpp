// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "map_tiles.hpp"

#include <pausewand.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace maptiles {

namespace {
constexpr auto kIdle = std::chrono::milliseconds(50); // the thread's wait when no tile is wanted
constexpr std::size_t kMostWanted = 96;               // tiles waiting: the oldest let go (scrolled past)
constexpr std::size_t kMostReady = 96;                // tiles read and not shown yet: more were scrolled past
constexpr std::size_t kPictureBudget = 256u << 20;    // the pictures' pixels kept: past it, those shown longest ago go
} // namespace

struct Loader::State {
    const PwHost* host = nullptr;
    std::string name;
    int width = 0, height = 0;
    Read read;
    struct Wanted {
        std::string key;
        std::size_t layer = 0, level = 0;
        std::uint32_t x = 0, y = 0, variant = 0;
    };
    // Under lock: shared between the render thread and the loader's.
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Wanted> wanted;                                         // the newest at the back
    std::set<std::string> asked;                                       // wanted or being read: asked once
    std::unordered_map<std::string, std::vector<std::uint8_t>> ready; // read, not a picture yet (empty: none)
    bool started = false;
    // The render thread's only: each picture made, by key, to the count of tile() calls when it was last shown.
    std::unordered_map<std::string, std::uint64_t> shown;
    std::uint64_t calls = 0;
    std::uint64_t round = 0;    // the calls between the last two showings of one picture: the tiles a frame asks for (0: none shown twice yet)
    std::uint64_t nextLook = 0; // the count of calls before which none is looked for: not at each tile drawn

    void* askOrTake(const std::string& key, std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y,
                    std::uint32_t variant, bool& pending);

    // Past the budget, the pictures shown longest ago given back to the host, asked again if seen again. Without the
    // host's forgetPicture (an older runtime), all are kept.
    void keepWithinBudget()
    {
        const std::size_t most = std::max<std::size_t>(1, kPictureBudget / (static_cast<std::size_t>(width) * height * 4));
        while (shown.size() > most && calls >= nextLook && PW_HAS(host, forgetPicture)) {
            const auto oldest = std::ranges::min_element(shown, {}, &decltype(shown)::value_type::second);
            // Still on screen (a very large one shows more tiles than the budget holds): let go, it would be read again at the
            // next frame, and so on for ever. Two rounds: the view may just have grown.
            if (!round || calls - oldest->second <= 2 * round) {
                nextLook = calls + most;
                return;
            }
            host->forgetPicture(oldest->first.c_str());
            const std::lock_guard guard(lock);
            asked.erase(oldest->first);
            shown.erase(oldest);
        }
    }

    void run()
    {
        for (;;) {
            Wanted next;
            {
                std::unique_lock guard(lock);
                wake.wait_for(guard, kIdle, [this] { return !wanted.empty(); });
                if (wanted.empty())
                    continue;
                next = std::move(wanted.back()); // the newest: what is on screen now
                wanted.pop_back();
            }
            std::vector<std::uint8_t> rgba;
            try {
                rgba = read(next.layer, next.level, next.x, next.y, next.variant);
            } catch (const std::exception& error) { // a damaged file: no such tile, rather than the game ended by this thread
                host->log(host, std::format("map: a tile not read: {}", error.what()).c_str());
            }
            if (rgba.size() != static_cast<std::size_t>(width) * height * 4)
                rgba.clear(); // not of the loader's size: none
            const std::lock_guard guard(lock);
            letGoUnshown();
            ready[next.key] = std::move(rgba);
        }
    }

    // Under lock: past kMostReady, one of the tiles read that no frame took, asked again if seen again.
    void letGoUnshown()
    {
        const auto holds = [](const auto& tile) { return !tile.second.empty(); };
        if (static_cast<std::size_t>(std::ranges::count_if(ready, holds)) < kMostReady)
            return;
        const auto left = std::ranges::find_if(ready, holds);
        asked.erase(left->first);
        ready.erase(left);
    }
};

Loader::Loader(const PwHost* host, std::string name, int width, int height, Read read)
    : state_(new State{.host = host, .name = std::move(name), .width = width, .height = height, .read = std::move(read)})
{
}

void* Loader::tile(std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y, std::uint32_t variant, bool& pending)
{
    State& s = *state_;
    const std::string key = std::format("{}:{}:{}:{}:{}:{:x}", s.name, layer, level, x, y, variant);
    ++s.calls;
    void* made = s.host->picture(key.c_str(), nullptr, 0, 0);
    if (made) {
        s.round = s.calls - s.shown[key];
    } else {
        const std::lock_guard guard(s.lock);
        made = s.askOrTake(key, layer, level, x, y, variant, pending);
    }
    if (made) {
        s.shown[key] = s.calls;
        s.keepWithinBudget();
    }
    return made;
}

// Under lock: the picture of a tile just read, made now; else the tile asked of the thread (once), `pending` set.
void* Loader::State::askOrTake(const std::string& key, std::size_t layer, std::size_t level, std::uint32_t x, std::uint32_t y,
                               std::uint32_t variant, bool& pending)
{
    if (!started) {
        started = true;
        std::thread([this] { run(); }).detach();
    }
    if (const auto found = ready.find(key); found != ready.end()) {
        void* made = found->second.empty() ? nullptr : host->picture(key.c_str(), found->second.data(), width, height);
        if (made)
            ready.erase(found); // its pixels are the host's now; an empty one stays: no such tile
        return made;
    }
    pending = true;
    if (asked.insert(key).second) {
        wanted.push_back({key, layer, level, x, y, variant});
        if (wanted.size() > kMostWanted) {
            asked.erase(wanted.front().key);
            wanted.pop_front();
        }
        wake.notify_one();
    }
    return nullptr;
}

} // namespace maptiles
