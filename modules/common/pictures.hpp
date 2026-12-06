#pragma once

// The pictures of a player module's tiles (items, creatures), decoded on its worker from the game's files and handed to
// the menu (SDK pixels) the first time a tile shows them: the menu keeps each by its key, the module's copy is then
// freed. Header only.

#include "core/i18n.hpp"

#include <pausewand.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xm::modules::pictures {

inline constexpr int kLargest = 1024; // each way: what the SDK's pixels takes

class Store {
public:
    // The count about to be read: the pages say "Loading pictures done/wanted" until it is.
    void expect(std::size_t count)
    {
        std::lock_guard lock(lock_);
        wanted_ = count;
        done_ = refused_ = 0;
        firstRefusal_.clear();
    }

    // One of those expected, decoded as 8-bit RGBA at `width` x `height` (empty when it could not be: `error` says why);
    // one refused is counted for the tally, the first named in it.
    void add(const std::string& key, std::vector<std::uint8_t> rgba, int width, int height, const std::string& error)
    {
        std::lock_guard lock(lock_);
        ++done_;
        const std::string refusal = take(key, std::move(rgba), width, height, error);
        if (refusal.empty())
            return;
        if (refused_++ == 0)
            firstRefusal_ = key + ": " + refusal;
    }

    // Another, not among those expected (a summon's picture); false, with `error`, when refused.
    bool keep(const std::string& key, std::vector<std::uint8_t> rgba, int width, int height, std::string& error)
    {
        std::lock_guard lock(lock_);
        error = take(key, std::move(rgba), width, height, error);
        return error.empty();
    }

    // What the expected reads gave: "n of m read", then the first refused and why.
    std::string tally()
    {
        std::lock_guard lock(lock_);
        return std::format("{} of {} read{}", done_ - refused_, wanted_,
                           refused_ ? " (first missing: " + firstRefusal_ + ")" : "");
    }

    // The last tile's picture, by its key: handed to the menu the first time, named after that.
    void show(const PwHost* host, PwPage* page, const std::string& key)
    {
        if (key.empty() || !PW_HAS(host, pixels))
            return;
        std::lock_guard lock(lock_);
        if (handed_.contains(key)) {
            host->pixels(page, key.c_str(), nullptr, 0, 0);
        } else if (const auto found = waiting_.find(key); found != waiting_.end()) {
            host->pixels(page, key.c_str(), found->second.rgba.data(), found->second.width, found->second.height);
            handed_.insert(key);
            waiting_.erase(found);
        }
    }

    // Said on a page while pictures are still being read.
    void loading(const PwHost* host, PwPage* page)
    {
        std::lock_guard lock(lock_);
        if (done_ < wanted_)
            host->loading(page, xm::later("Loading pictures {}/{}", done_, wanted_).c_str());
    }

private:
    // Kept for the menu, or why not (under lock_).
    std::string take(const std::string& key, std::vector<std::uint8_t> rgba, int width, int height, const std::string& error)
    {
        if (rgba.empty())
            return error.empty() ? "not read" : error;
        if (width > kLargest || height > kLargest)
            return std::format("{}x{} pixels, {} at most", width, height, kLargest);
        waiting_[key] = {std::move(rgba), width, height};
        return {};
    }

    struct Decoded {
        std::vector<std::uint8_t> rgba;
        int width = 0, height = 0;
    };
    std::mutex lock_;
    // Decoded, not handed yet. shortcut: kept whole (a first game's are 64 x 64, 57 MB for all); scale them down to the
    // tile's size if a game ships larger ones.
    std::unordered_map<std::string, Decoded> waiting_;
    std::unordered_set<std::string> handed_;
    std::size_t wanted_ = 0, done_ = 0, refused_ = 0;
    std::string firstRefusal_;
};

} // namespace xm::modules::pictures
