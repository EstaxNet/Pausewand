#pragma once

// The Pausewand page's Field of view for a player module that reads and sets the game's view in degrees: a choice of
// degrees added to the game's own view; a view the game changes itself (a zoom, its own setting) becomes the one they
// are added to. Header only.

#include <cmath>
#include <functional>
#include <optional>
#include <string>

namespace xm::modules::fov {

inline constexpr const char* kNames[] = {"-10°", "-5°", "+0°", "+5°", "+10°", "+15°", "+20°", "+25°", "+30°"};
inline constexpr double kDegrees[] = {-10, -5, 0, 5, 10, 15, 20, 25, 30};
inline constexpr int kNone = 2;               // +0°
inline constexpr double kSame = 0.01;         // degrees: a view read back as written
inline constexpr double kLeast = 0, kMost = 180; // degrees: a view outside (both excluded) is not one the game has made

// Keeps the game's view at its own plus the choice's degrees, called at each pass of the module's worker. Nothing is
// written while the choice is +0° and nothing was added before; back at +0°, the game's own is given back once.
class Holder {
public:
    // `read` the game's view now (none, `error` saying why, while there is no camera); `write` sets it (false and why).
    // Returns the error of this pass, "" when none.
    std::string hold(int choice, const std::function<std::optional<double>(std::string& error)>& read,
                     const std::function<bool(double degrees, std::string& error)>& write)
    {
        const double degrees = choice >= 0 && choice < static_cast<int>(std::size(kDegrees)) ? kDegrees[choice] : 0;
        if (degrees == 0 && !written_)
            return {};
        std::string error;
        const std::optional<double> now = read(error);
        if (!now || !(*now > kLeast && *now < kMost))
            return now ? "not a view in degrees" : error; // nothing added to a camera not made yet
        if (!written_ || std::abs(*now - *written_) > kSame)
            base_ = *now; // the game's own, changed since
        const double wanted = base_ + degrees;
        const auto kept = degrees == 0 ? std::nullopt : std::optional(wanted); // back at the game's own: let go
        if (std::abs(*now - wanted) <= kSame) {
            written_ = kept;
            return {};
        }
        if (!write(wanted, error))
            return error;
        written_ = kept;
        return {};
    }

private:
    std::optional<double> written_; // what was last given to the game
    double base_ = 0;               // the game's own view
};

} // namespace xm::modules::fov
