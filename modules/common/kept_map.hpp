// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What a kit keeps for its Map tab when a place of the world is one point of its map by a rule: the places by layer and
// where the character is, read on a thread of the kit's started the first time they are asked for; and from them what
// the page, the route and the minimap ask. Header only.

#include "core/i18n.hpp"
#include "map_page.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace mappage {

class KeptMap {
public:
    // `run`: the kit's thread, never ended. `pointOf`: where (x, y) of the world is on a layer's map.
    KeptMap(void (*run)(), Point (*pointOf)(std::size_t layer, double x, double y)) : run_(run), pointOf_(pointOf) {}

    std::mutex lock; // guards `places`
    std::vector<std::vector<Place>> places; // by layer, as many as the source's from giveTo on

    // The character at (x, y) of `layer`'s world now; on none of the maps past the last one. The kit's thread.
    void standing(std::size_t layer, double x, double y)
    {
        {
            const std::lock_guard guard(lock); // the places may be read again meanwhile, on another thread of the kit's
            if (layer >= places.size()) {
                player_.reset();
                return;
            }
        }
        const Point here = pointOf_(layer, x, y), aMetreOn = pointOf_(layer, x + 1, y);
        const Standing now{layer, here, x, y, std::hypot(aMetreOn.u - here.u, aMetreOn.v - here.v)};
        {
            const std::lock_guard guard(lock);
            player_ = now;
        }
        follow(now, [this](std::size_t on, const std::vector<std::array<double, 3>>& foes) {
            std::vector<std::optional<Point>> points;
            for (const auto& foe : foes)
                points.push_back(pointOf_(on, foe[0], foe[1]));
            return points;
        });
    }
    // Gives `source`, its layers set, what is kept here (which lives as long as the game).
    void giveTo(Source& source)
    {
        places.resize(source.layers.size());
        source.snapshot = [this] { return snapshot(); };
        source.guide = [this](std::size_t layer, const Place& place) { return guide(layer, place); };
        source.ready = [](std::size_t) { return true; };
    }
    // The place of the first layer nearest to (x, y); none before the kit's thread, started if it was not, has read them.
    std::optional<Nearest> nearest(double x, double y)
    {
        const std::lock_guard guard(lock);
        startOnce();
        return places.empty() ? std::nullopt : nearestTo(places.front(), x, y, &Place::y);
    }

private:
    Snapshot snapshot()
    {
        const std::lock_guard guard(lock);
        startOnce();
        Snapshot now;
        now.player.assign(places.size(), std::nullopt);
        now.places = places;
        for (std::vector<Place>& layer : now.places)
            for (Place& place : layer)
                place.name = xm::tr(place.name.c_str()); // a kind's label: the language chosen now, the player may change it
        if (player_) {
            now.player[player_->layer] = player_->at;
            now.playerLayer = player_->layer;
            now.playerDirect = true;
        }
        return now;
    }

    // A stop's own place, while the character is in its world.
    std::optional<std::array<double, 3>> guide(std::size_t layer, const Place& place)
    {
        const std::lock_guard guard(lock);
        startOnce(); // a route kept from before guides without the map opened
        if (!player_ || player_->layer != layer)
            return std::nullopt;
        return std::array{place.x, place.y, place.z};
    }

    void startOnce() // under `lock`
    {
        if (!std::exchange(started_, true))
            std::thread(run_).detach();
    }

    void (*run_)();
    Point (*pointOf_)(std::size_t, double, double);
    bool started_ = false;
    std::optional<Standing> player_;
};

} // namespace mappage
