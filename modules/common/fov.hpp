// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The Pausewand page's Field of view for a player module that reads and sets the game's view in degrees: a choice of
// degrees added to the game's own view; a view the game changes itself (a zoom, its own setting) becomes the one they
// are added to. Header only.

#include "module.hpp"

#include <pausewand.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <iterator>
#include <optional>
#include <string>

namespace xm::modules::fov {

inline constexpr const char* kNames[] = {"-10°", "-5°", "+0°", "+5°", "+10°", "+15°", "+20°", "+25°", "+30°"};
inline constexpr double kDegrees[] = {-10, -5, 0, 5, 10, 15, 20, 25, 30};
inline constexpr int kNone = 2;               // +0°
// The degrees of a choice; none for one outside the list (settings of another version).
inline constexpr double degreesOf(int choice) { return choice >= 0 && choice < static_cast<int>(std::size(kDegrees)) ? kDegrees[choice] : 0; }
inline constexpr double kSame = 0.01;         // degrees: a view read back as written
inline constexpr double kLeast = 0, kMost = 180; // degrees: a view outside (both excluded) is not one the game has made

inline constexpr const char* kRowLine = "Degrees added to the game's own view; its zooms (aiming, sprinting) are kept.";

inline int g_chosen = kNone; // the menu's, which keeps the player's

// The choice made in the menu. Any thread.
inline int chosen() { return std::atomic_ref(g_chosen).load(); }

// The choice on the menu's own page (Pausewand, made before the modules start).
inline void addRow(const PwHost* host)
{
    PwPage* page = host->page(host->root, "Pausewand");
    host->choice(page, "Field of view", &g_chosen, kNames, static_cast<int>(std::size(kNames)));
    host->describe(page, describedOr("Field of view", kRowLine));
}

// Keeps the game's view at its own plus the choice's degrees, called at each pass of the module's worker. Nothing is
// written while the choice is +0° and nothing was added before; back at +0°, the game's own is given back once.
class Holder {
public:
    // `read` the game's view now (none, `error` saying why, while there is no camera); `write` sets it (false and why).
    // Returns the error of this pass, "" when none.
    std::string hold(int choice, const std::function<std::optional<double>(std::string& error)>& read,
                     const std::function<bool(double degrees, std::string& error)>& write)
    {
        const double degrees = degreesOf(choice);
        if (degrees == 0 && !written_)
            return {};
        std::string error;
        const std::optional<double> now = read(error);
        if (!now || !(*now > kLeast && *now < kMost))
            return now ? "not a view in degrees" : error; // nothing added to a camera not made yet
        const bool ours = blending(*now) || (written_ && std::abs(*now - *written_) <= kSame);
        last_ = *now;
        if (!ours)
            base_ = *now; // the game's own, changed since
        const double wanted = base_ + degrees;
        const auto kept = degrees == 0 ? std::nullopt : std::optional(wanted); // back at the game's own: let go
        // There already, or on its way there (a blend toward what was written): nothing to write.
        const bool onItsWay = ours && std::abs(*written_ - wanted) <= kSame;
        if (std::abs(*now - wanted) <= kSame || onItsWay) {
            written_ = kept;
            return {};
        }
        if (!write(wanted, error))
            return error;
        written_ = kept;
        return {};
    }

private:
    // A camera that blends toward what it is given (REDengine 4's): a view closer to the one written than the last one
    // read, on the same side, is that blend on its way, not the game's own view changed. One that stopped short is the
    // game's (a load in the blend's middle). Any step counts: an easing blend's last steps are smaller than kSame.
    bool blending(double now) const
    {
        return written_ && last_ && (now - *written_) * (*last_ - *written_) >= 0 &&
               std::abs(now - *written_) < std::abs(*last_ - *written_);
    }

    std::optional<double> written_; // what was last given to the game
    std::optional<double> last_;    // the view read at the last pass
    double base_ = 0;               // the game's own view
};

} // namespace xm::modules::fov
