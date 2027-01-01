// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold line's view= with behind=: what is drawn seen from behind the character, in a game played through their eyes. Closer
// when a wall stands there. What the game leaves out of a body only its owner sees is put on it meanwhile (wears=: a head),
// the material numbers that fit the arms to a first person view are changed (shades=), and the body is drawn less bent than
// one made to carry a camera (bends=, drawn_pose.hpp).

#include "asked.hpp"
#include "drawn_pose.hpp"
#include "unreal/manifest.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace outside {

// One character's: another one (a load) gets another.
class View {
public:
    // Made on the holder's thread; none, `why` said, when the game lacks some of it.
    static std::shared_ptr<View> make(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::uintptr_t body, const xm::ManifestEyes& line,
                                      bool doubles, std::string& why);

    // What the character wears now: what wears= puts on that body loaded and hung on it, its bones; the widgets of shrinks= found. The
    // holder's thread, now and then.
    void dress(const xm::unreal::Reader& ue, std::string& why);

    // Below, the game's thread only.

    // Where the view goes, from the eyes, for that look (degrees); none when a wall leaves no room, or when it cannot be told.
    std::optional<asked::Three> placeFor(const asked::Three& eyes, double pitch, double yaw);
    // What is worn and the materials as they go with a view from outside, or as the game has them. At each picture.
    void show(bool outside);

    std::uintptr_t pawn() const { return pawn_; }

private:
    // What the game is asked when the view goes outside, and when it comes back.
    struct TwoWays {
        asked::Asked outside, back;
        std::optional<bool> isOutside; // the game's thread only; none: as the game, or a View before this one, left it

        void settle(bool now)
        {
            if (isOutside != now && (now ? outside : back).call())
                isOutside = now;
        }
    };
    struct Piece {
        std::string asset;
        std::uintptr_t component = 0;
        std::int32_t index = -1;         // in the object table
        asked::Asked loaded, put;
        TwoWays seen;
        std::atomic<bool> on{false};     // the asset is on it

        void putOn(); // the game's thread
    };
    struct Shade {
        asked::Asked read, set;
        std::size_t valueAt = 0; // in set's parameters
        float ours = 0;
    };

    struct Sized { // a widget of shrinks=
        std::uintptr_t widget = 0;
        std::int32_t index = -1; // in the object table
        TwoWays small;
    };

    void findSized(const xm::unreal::Reader& ue);
    std::optional<double> freeOf(const asked::Three& from, const asked::Three& to);
    void findPose(const xm::unreal::Reader& ue, std::uintptr_t mesh, std::string& why);
    void wear(const xm::unreal::Reader& ue, const std::string& body, std::string& why);
    void shade(bool outside);
    std::shared_ptr<Piece> hang(const xm::unreal::Reader& ue, const std::string& asset, std::string& why) const;

    const xm::ManifestEyes* line_ = nullptr;
    std::uintptr_t pawn_ = 0, body_ = 0;
    bool doubles_ = true;
    asked::Asked trace_;
    std::size_t startAt_ = 0, endAt_ = 0, timeAt_ = 0; // in its parameters
    std::vector<Shade> shades_;
    std::optional<bool> shown_; // none: the materials as the game, or a View before this one, left them
    double reach_ = 1; // the part of the way the walls leave, growing back slowly
    std::chrono::steady_clock::time_point placedAt_;
    std::array<double, 2> look_{}; // the last asked about: up and around, degrees
    std::uintptr_t posed_ = 0;     // the mesh whose bones pose_ knows; the holder's thread only
    std::mutex lock_;  // guards the next three
    std::shared_ptr<drawn::Pose> pose_;
    std::vector<std::shared_ptr<Piece>> pieces_;
    std::vector<std::shared_ptr<Sized>> sized_; // one for each of the line's, null while the game has not made it
};

} // namespace outside
