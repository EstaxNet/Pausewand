// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A body's bones as the game has posed them for the next picture, bent again (unbent.hpp) between the animation and the
// drawing: what the game itself reads of them afterwards, its camera's bone first, is left as it was.

#include "asked.hpp"
#include "unbent.hpp"
#include "unreal/manifest.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace drawn {

class Pose {
public:
    // That body's, as long as it wears the same mesh. The holder's thread; none, `why` said, when it lacks some of it.
    static std::shared_ptr<Pose> make(const xm::unreal::Reader& ue, std::uintptr_t body, const xm::ManifestEyes::Bends& asks, bool doubles,
                                      std::string& why);

    // For that look (degrees), once for each pose the game makes; what hangs on the body follows. The game's thread only.
    void bend(double pitch, double yaw);

private:
    struct Finding;

    std::size_t number() const { return doubles_ ? sizeof(double) : sizeof(float); }
    std::size_t stride() const { return 12 * number(); } // FTransform: a turn, a place and a scale, each on four numbers
    unbent::Bone boneAt(const std::uint8_t* at) const;
    bool alike(const unbent::Bone& a, const unbent::Bone& b) const;
    std::string findPoses(Finding& finding); // "", or why not
    void followed();

    const xm::ManifestEyes::Bends* asks_ = nullptr;
    std::uintptr_t body_ = 0;
    bool doubles_ = true;
    unbent::Skeleton skeleton_;
    std::size_t count_ = 0;                  // bones
    // The component's arrays: two drawn in turn, and a neighbour of theirs, since the one found may be either of them.
    std::array<std::uintptr_t, 3> poses_{};
    std::array<std::vector<std::uint8_t>, 3> ours_; // the back's last bone as we left it in each: a pose already bent
    asked::Asked top_, turn_, snap_;
    std::uintptr_t childrenAt_ = 0;
    std::uintptr_t socket_ = 0, place_ = 0;  // in each of them
};

} // namespace drawn
