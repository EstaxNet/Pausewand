// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "drawn_pose.hpp"

#include "core/own_memory.hpp"
#include "../common/module.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace drawn {

using asked::Asked;
using unbent::Bone;
using xm::modules::g_host;
namespace own_memory = xm::own_memory;

namespace {

constexpr const char* kInComponent = "2";       // ERelativeTransformSpace::RTS_Component
constexpr std::size_t kSearched = 0x1000;       // bytes of the component where its poses are looked for
constexpr std::int32_t kMostBones = 4096;
constexpr double kNear = 0.05;                  // cm, and the same of a turn: one place, told in two ways

struct Array { // TArray
    std::uintptr_t data = 0;
    std::int32_t count = 0, room = 0;
};

std::optional<Array> arrayAt(std::uintptr_t at, std::size_t count)
{
    const auto array = own_memory::readAs<Array>(at);
    return array && array->count == static_cast<std::int32_t>(count) && array->room >= array->count && own_memory::couldPoint(array->data) ? array
                                                                                                                                       : std::nullopt;
}

} // namespace

// What only the game's thread can be asked.
struct Pose::Finding {
    Pose& pose;
    Asked count, name, parent, head;
    std::vector<std::uint64_t> names, parents; // FName
};

Bone Pose::boneAt(const std::uint8_t* at) const
{
    Bone bone;
    for (std::size_t i = 0; i < bone.turn.size(); ++i)
        bone.turn[i] = asked::numberIn(at + i * number(), doubles_);
    bone.place = asked::threeIn(at + 4 * number(), doubles_);
    return bone;
}

bool Pose::alike(const Bone& a, const Bone& b) const
{
    double turns = 0;
    for (std::size_t i = 0; i < a.turn.size(); ++i)
        turns += a.turn[i] * b.turn[i];
    const unbent::Three apart = unbent::minus(a.place, b.place);
    return std::hypot(apart[0], apart[1], apart[2]) < kNear && std::abs(turns) > 1 - kNear * kNear; // -q turns as q
}

// No reflection names its poses: the arrays, next to each other, that hold what the component answers for two bones.
std::string Pose::findPoses(Finding& finding)
{
    const std::string searched = calls::callNative(body_, [](void* of) {
        Finding& found = *static_cast<Finding*>(of);
        Pose& pose = found.pose;
        if (!pose.top_.call() || !found.head.call())
            return;
        const auto holds = [&](const Array& array, std::size_t bone, const Asked& answer) {
            std::vector<std::uint8_t> bytes(pose.stride());
            return own_memory::readBytes(array.data + bone * pose.stride(), bytes.data(), bytes.size()) &&
                   pose.alike(pose.boneAt(bytes.data()), pose.boneAt(answer.params.data() + answer.out));
        };
        for (std::uintptr_t at = pose.body_; at < pose.body_ + kSearched; at += sizeof(std::uintptr_t)) {
            const auto array = arrayAt(at, pose.count_);
            if (!array || !holds(*array, pose.skeleton_.back.back(), pose.top_) || !holds(*array, pose.skeleton_.head, found.head))
                continue;
            // Found at the second of the two when the character moves: the one before counts as much as the one after.
            const auto beside = [&](std::uintptr_t next) { return arrayAt(next, pose.count_) ? next : 0; };
            pose.poses_ = {at, beside(at - sizeof(Array)), beside(at + sizeof(Array))};
            return;
        }
    }, &finding);
    return !searched.empty() ? searched : poses_[0] ? "" : "the body's pose was not found in its component";
}

std::shared_ptr<Pose> Pose::make(const xm::unreal::Reader& ue, std::uintptr_t body, const xm::ManifestEyes::Bends& asks, bool doubles,
                                 std::string& why)
{
    auto pose = std::make_shared<Pose>();
    pose->asks_ = &asks, pose->body_ = body, pose->doubles_ = doubles;
    const auto ready = [&](const char* name, const std::vector<std::string>& args) { return asked::ready(ue, *g_host, body, name, args); };
    auto count = ready("GetNumBones", {}), name = ready("GetBoneName", {"0"}), parent = ready("GetParentBone", {"name:" + asks.eyes});
    auto head = ready("GetSocketTransform", {"name:" + asks.head, kInComponent}), top = ready("GetSocketTransform", {"name:" + asks.back.back(), kInComponent});
    auto turn = ready("K2_GetComponentRotation", {}), snap = ready("K2_SetRelativeLocation", {"-", "false", "-", "true"});
    const std::uintptr_t children = objects::engineFieldAddress(ue, body, "AttachChildren"), socket = objects::engineFieldAddress(ue, body, "AttachSocketName"),
                         place = objects::engineFieldAddress(ue, body, "RelativeLocation");
    if (!count || !name || !parent || !head || !top || !turn || !snap || !children || !socket || !place)
        return why = "the body's bones are not as expected", nullptr;
    pose->top_ = std::move(*top), pose->turn_ = std::move(*turn), pose->snap_ = std::move(*snap);
    pose->childrenAt_ = children, pose->socket_ = socket - body, pose->place_ = place - body;

    Finding finding{*pose, std::move(*count), std::move(*name), std::move(*parent), std::move(*head), {}, {}};
    const std::string failed = calls::callNative(body, [](void* of) {
        Finding& found = *static_cast<Finding*>(of);
        Pose& pose = found.pose;
        const std::int32_t count = found.count.call() ? found.count.answer<std::int32_t>() : 0;
        for (std::int32_t bone = 0; bone < std::min(count, kMostBones); ++bone) {
            std::memcpy(found.name.params.data(), &bone, sizeof bone);
            if (!found.name.call())
                return;
            const auto name = found.name.answer<std::uint64_t>();
            std::memcpy(found.parent.params.data(), &name, sizeof name);
            if (!found.parent.call())
                return;
            found.names.push_back(name), found.parents.push_back(found.parent.answer<std::uint64_t>());
        }
        pose.count_ = found.names.size();
    }, &finding);
    std::vector<std::string> names;
    std::vector<int> parents;
    for (std::size_t bone = 0; bone < finding.names.size(); ++bone) {
        const auto above = std::ranges::find(finding.names, finding.parents[bone]);
        names.push_back(ue.name(static_cast<std::uint32_t>(finding.names[bone]), static_cast<std::uint32_t>(finding.names[bone] >> 32)));
        parents.push_back(above == finding.names.end() ? -1 : static_cast<int>(above - finding.names.begin()));
    }
    auto skeleton = unbent::skeletonOf(names, parents, asks.eyes, asks.back, asks.head, asks.carried);
    if (!failed.empty() || !pose->count_ || !skeleton)
        return why = failed.empty() ? "the body has not all the bones of bends=" : failed, nullptr;
    pose->skeleton_ = std::move(*skeleton);

    if (std::string lost = pose->findPoses(finding); !lost.empty())
        return why = std::move(lost), nullptr;
    return pose;
}

void Pose::bend(double pitch, double yaw)
{
    if (!top_.call() || !turn_.call())
        return;
    const Bone now = boneAt(top_.params.data() + top_.out);
    // The look's right, its other way round, in the body.
    const double side = (yaw - asked::threeIn(turn_.params.data() + turn_.out, doubles_)[1]) * xm::unreal::kRadiansPerDegree;
    const unbent::Three across{std::sin(side), -std::cos(side), 0};
    bool bent = false;
    std::vector<std::uint8_t> bytes(count_ * stride());
    std::vector<Bone> bones(count_);
    const std::size_t top = skeleton_.back.back() * stride(), kept = 7 * number(); // its turn and its place
    for (std::size_t i = 0; i < poses_.size(); ++i) {
        const auto array = poses_[i] ? arrayAt(poses_[i], count_) : std::nullopt;
        if (!array || !own_memory::readBytes(array->data, bytes.data(), bytes.size()))
            continue;
        // Bent already, a game paused; or the picture before's.
        if (std::ranges::any_of(ours_, [&](const auto& our) { return !our.empty() && std::memcmp(our.data(), bytes.data() + top, kept) == 0; }) ||
            !alike(boneAt(bytes.data() + top), now))
            continue;
        for (std::size_t bone = 0; bone < count_; ++bone)
            bones[bone] = boneAt(bytes.data() + bone * stride());
        unbent::bend(skeleton_, bones, across, pitch * xm::unreal::kRadiansPerDegree, asks_->most * xm::unreal::kRadiansPerDegree);
        for (std::size_t bone = 0; bone < count_; ++bone) {
            if (skeleton_.movedBy[bone] < 0)
                continue;
            std::uint8_t* const at = bytes.data() + bone * stride();
            asked::writeNumbers(at, bones[bone].turn, doubles_);
            asked::writeNumbers(at + 4 * number(), bones[bone].place, doubles_);
        }
        if (!own_memory::writeBytes(array->data, bytes.data(), bytes.size()))
            continue;
        ours_[i].assign(bytes.begin() + static_cast<std::ptrdiff_t>(top), bytes.begin() + static_cast<std::ptrdiff_t>(top + kept));
        bent = true;
    }
    if (bent)
        followed();
}

// Each part hung on a bone told its own place on it: the engine works out again where that is. Those on a bone left alone, the
// camera first, do not move.
void Pose::followed()
{
    for (const std::uintptr_t at : objects::arrayElements(*g_host, childrenAt_, sizeof(std::uintptr_t))) {
        const auto child = own_memory::readPointer(at);
        if (!child || !own_memory::readAs<std::uint64_t>(*child + socket_).value_or(0) ||
            !own_memory::readBytes(*child + place_, snap_.params.data(), 3 * number()))
            continue;
        snap_.object = *child;
        snap_.call();
    }
}

} // namespace drawn
