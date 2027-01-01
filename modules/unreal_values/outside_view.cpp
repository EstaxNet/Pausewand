// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "outside_view.hpp"

#include "objects.hpp"
#include "core/bytes.hpp"
#include "unreal/attachment.hpp"
#include "../common/module.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>

namespace outside {

using asked::Asked;
using asked::Three;
using xm::modules::g_host;

namespace {

constexpr double kLeast = 60;    // cm from the eyes: closer, the view would be in the head
constexpr double kEase = 0.15;   // seconds: a wall gone, all but 1/e of the way back taken by then
constexpr int kAround = 12;      // cm: the room the view keeps around it
constexpr int kCameraTrace = 1;  // ETraceTypeQuery: what stops a camera, in the engine's own order
constexpr int kSnap = 2;         // EAttachmentRule::SnapToTarget

std::string address(std::uintptr_t object) { return std::format("0x{:X}", object); }

// The bytes of a structure of no turn, no move and no scale (FTransform: a quaternion, a place, a scale, each on four numbers).
std::string unmoved(bool doubles)
{
    constexpr std::array<double, 12> kNumbers{0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 0};
    std::vector<std::uint8_t> bytes(kNumbers.size() * (doubles ? sizeof(double) : sizeof(float)));
    asked::writeNumbers(bytes.data(), kNumbers, doubles);
    return "hex:" + xm::bytes::toHex(bytes.data(), bytes.size());
}

} // namespace

std::shared_ptr<View> View::make(const xm::unreal::Reader& ue, std::uintptr_t pawn, std::uintptr_t body, const xm::ManifestEyes& line, bool doubles,
                                 std::string& why)
{
    auto view = std::make_shared<View>();
    view->line_ = &line, view->pawn_ = pawn, view->body_ = body, view->doubles_ = doubles;

    auto trace = asked::ready(ue, *g_host, objects::defaultNamed(ue, *g_host, "KismetSystemLibrary"), "SphereTraceSingle",
                              {address(pawn), "-", "-", std::to_string(kAround), std::to_string(kCameraTrace), "false", "-", "0", "-", "true"});
    const auto start = trace ? asked::parameterOf(ue, trace->function, "Start") : std::nullopt;
    const auto end = trace ? asked::parameterOf(ue, trace->function, "End") : std::nullopt;
    const auto hit = trace ? asked::parameterOf(ue, trace->function, "OutHit") : std::nullopt;
    const auto time = hit ? objects::fieldOf(ue, hit->structure, "Time") : std::nullopt;
    if (!start || !end || !time)
        return why = "the engine's traces are not as expected", nullptr;
    view->trace_ = std::move(*trace);
    view->startAt_ = static_cast<std::size_t>(start->offset), view->endAt_ = static_cast<std::size_t>(end->offset);
    view->timeAt_ = static_cast<std::size_t>(hit->offset + time->offset);

    const std::uintptr_t materials = line.shades.empty() ? 0 : objects::defaultNamed(ue, *g_host, "KismetMaterialLibrary");
    for (const auto& asks : line.shades) {
        const std::uintptr_t collection = ue.firstOfClass("MaterialParameterCollection", [&](std::uintptr_t each) { return ue.nameOf(each) == asks.collection; });
        const std::vector<std::string> which{address(pawn), address(collection), "name:" + asks.name};
        auto read = collection ? asked::ready(ue, *g_host, materials, "GetScalarParameterValue", which) : std::nullopt;
        auto set = collection ? asked::ready(ue, *g_host, materials, "SetScalarParameterValue", which) : std::nullopt;
        const auto value = set ? asked::parameterOf(ue, set->function, "ParameterValue") : std::nullopt;
        if (!read || !value)
            return why = std::format("no number {} in the materials' {}", asks.name, asks.collection), nullptr;
        view->shades_.push_back({.read = std::move(*read), .set = std::move(*set), .valueAt = static_cast<std::size_t>(value->offset),
                                 .ours = static_cast<float>(asks.value)});
    }
    return view;
}

// A part of ours on the body, following its moves, with nothing on it yet; none, `why` said, when the game made none.
std::shared_ptr<View::Piece> View::hang(const xm::unreal::Reader& ue, const std::string& asset, std::string& why) const
{
    const std::uintptr_t kind = objects::classNamed(ue, *g_host, "SkeletalMeshComponent");
    auto piece = std::make_shared<Piece>();
    std::string failed = "the game made no part for it";
    piece->component = asked::objectNow(ue, *g_host, pawn_, "AddComponentByClass", {address(kind), "false", unmoved(doubles_), "false"}, failed);
    if (!piece->component)
        return why = std::move(failed), nullptr;
    piece->asset = asset;
    piece->index = objects::indexOf(*g_host, piece->component);
    // Tried again at each pass: left on the character, one more would pile up each time.
    const auto dropped = [&]() -> std::shared_ptr<Piece> {
        std::string unsaid; // `why` says what failed first
        asked::callNow(ue, *g_host, piece->component, "K2_DestroyComponent", {address(piece->component)}, unsaid);
        return nullptr;
    };
    const std::string snap = std::to_string(kSnap);
    // Left visible: one hidden before it has a mesh loses what draws it, and the engine never makes that again.
    for (const auto& [name, args] : std::initializer_list<std::pair<const char*, std::vector<std::string>>>{
             {"K2_AttachToComponent", {address(body_), "-", snap, snap, snap, "false"}},
             {"SetLeaderPoseComponent", {address(body_), "true", "false"}}})
        if (!asked::callNow(ue, *g_host, piece->component, name, args, why))
            return dropped();
    const std::vector<std::uint8_t> soft = objects::softReference(ue, *g_host, asset, false);
    auto loaded = asked::ready(ue, *g_host, objects::defaultNamed(ue, *g_host, "KismetSystemLibrary"), "Conv_SoftObjectReferenceToObject",
                               {std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(soft.data()))});
    auto put = asked::ready(ue, *g_host, piece->component, "SetSkeletalMeshAsset", {});
    auto appear = asked::ready(ue, *g_host, piece->component, "SetVisibility", {"true", "false"});
    auto vanish = asked::ready(ue, *g_host, piece->component, "SetVisibility", {"false", "false"});
    if (soft.empty() || !loaded || !put || !appear || !vanish)
        return why = "the engine's parts are not as expected", dropped();
    piece->loaded = std::move(*loaded), piece->put = std::move(*put), piece->seen = {std::move(*appear), std::move(*vanish), true};
    return piece;
}

// Its mesh found again and put on it at once: nothing else holds a mesh loaded, and the game frees what nothing holds.
void View::Piece::putOn()
{
    const std::uintptr_t mesh = loaded.call() ? loaded.answer<std::uintptr_t>() : 0;
    if (!mesh)
        return;
    std::memcpy(put.params.data(), &mesh, sizeof mesh);
    on = put.call();
}

// Looked for only when not there yet, or gone with the screen it was on: a walk of the game's objects.
void View::findSized(const xm::unreal::Reader& ue)
{
    std::vector<std::shared_ptr<Sized>> now;
    {
        const std::lock_guard lock(lock_);
        now = sized_;
    }
    now.resize(line_->shrunk.size());
    for (std::size_t i = 0; i < now.size(); ++i) {
        const auto& asks = line_->shrunk[i];
        if (now[i] && objects::alive(ue, *g_host, now[i]->widget, now[i]->index))
            continue;
        now[i] = nullptr;
        // Not the one its screens are made from, in a tree of the screen's class: what is set there goes to each one made since.
        const std::uintptr_t widget = ue.firstOfClass(asks.widget, [&](std::uintptr_t each) {
            return !objects::isDefault(ue, each) && !ue.isClass(ue.outerOf(ue.outerOf(each)));
        });
        // shortcut: given back at 1, until a game that scales the widget itself.
        const auto at = [&](double scale) {
            std::array<std::uint8_t, 2 * sizeof(double)> bytes{};
            asked::writeNumbers(bytes.data(), std::array{scale, scale}, doubles_);
            return asked::ready(ue, *g_host, widget, "SetRenderScale", {std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(bytes.data()))});
        };
        auto small = widget ? at(asks.scale) : std::nullopt, whole = widget ? at(1) : std::nullopt;
        if (!small || !whole)
            continue;
        now[i] = std::make_shared<Sized>();
        now[i]->widget = widget, now[i]->index = objects::indexOf(*g_host, widget);
        now[i]->small = {std::move(*small), std::move(*whole), std::nullopt};
    }
    const std::lock_guard lock(lock_);
    sized_ = std::move(now);
}

// The bones of the mesh worn, looked for again when it is another one.
void View::findPose(const xm::unreal::Reader& ue, std::uintptr_t mesh, std::string& why)
{
    if (mesh == posed_)
        return;
    auto pose = mesh ? drawn::Pose::make(ue, body_, line_->bends, doubles_, why) : nullptr;
    posed_ = pose ? mesh : 0;
    const std::lock_guard lock(lock_);
    pose_ = std::move(pose);
}

void View::dress(const xm::unreal::Reader& ue, std::string& why)
{
    findSized(ue);
    const bool bends = line_->bends.most > 0;
    if (line_->worn.empty() && !bends)
        return;
    std::string failed;
    const std::uintptr_t mesh = asked::objectNow(ue, *g_host, body_, "GetSkeletalMeshAsset", {}, failed);
    if (!failed.empty()) {
        why = failed;
        return;
    }
    if (bends)
        findPose(ue, mesh, why);
    wear(ue, mesh ? ue.nameOf(mesh) : "", why);
}

// What wears= puts on the body of that name, and what it puts on no more taken off.
void View::wear(const xm::unreal::Reader& ue, const std::string& body, std::string& why)
{
    std::vector<std::shared_ptr<Piece>> was, now;
    {
        const std::lock_guard lock(lock_);
        was = pieces_;
    }
    for (const auto& worn : line_->worn) {
        if (!worn.bodies.empty() && !std::ranges::contains(worn.bodies, body))
            continue;
        const auto known = std::ranges::find(was, worn.asset, [](const auto& piece) { return piece->asset; });
        std::shared_ptr<Piece> piece = known != was.end() && objects::alive(ue, *g_host, (*known)->component, (*known)->index) ? *known : nullptr;
        if ((!piece || !piece->on) && !objects::loadAsset(ue, *g_host, worn.asset, false)) {
            why = worn.asset + " did not load";
            continue;
        }
        if (!piece)
            piece = hang(ue, worn.asset, why);
        if (piece)
            now.push_back(std::move(piece));
    }
    for (const auto& piece : was)
        if (!std::ranges::contains(now, piece) && objects::alive(ue, *g_host, piece->component, piece->index) &&
            !asked::callNow(ue, *g_host, piece->component, "K2_DestroyComponent", {address(piece->component)}, why))
            now.push_back(piece); // kept, so that show() still hides it; tried again at the next pass
    {
        const std::lock_guard lock(lock_);
        pieces_ = now;
    }
    // Last, once show() knows them all: with its mesh a part is drawn, before the eyes of a view that is not outside.
    // Between two pictures, not in show(): one given its mesh while a picture is drawn was never drawn itself.
    for (const auto& piece : now)
        if (!piece->on)
            if (const std::string failed = calls::callNative(piece->component, [](void* of) { static_cast<Piece*>(of)->putOn(); }, piece.get());
                !failed.empty())
                why = piece->asset + ": " + failed;
}

// The part of that way nothing stands in; none when it cannot be told.
std::optional<double> View::freeOf(const Three& from, const Three& to)
{
    std::uint8_t* const params = trace_.params.data();
    asked::writeNumbers(params + startAt_, from, doubles_);
    asked::writeNumbers(params + endAt_, to, doubles_);
    if (!trace_.call())
        return std::nullopt;
    float free = 1;
    if (params[trace_.out] != 0)
        std::memcpy(&free, params + timeAt_, sizeof free);
    return free;
}

std::optional<Three> View::placeFor(const Three& eyes, double pitch, double yaw)
{
    look_ = {pitch, yaw};
    const double p = pitch * xm::unreal::kRadiansPerDegree, y = yaw * xm::unreal::kRadiansPerDegree;
    const xm::ManifestEyes::Behind& behind = *line_->behind;
    const auto along = [](const Three& from, const Three& way, double part) {
        return Three{from[0] + way[0] * part, from[1] + way[1] * part, from[2] + way[2] * part};
    };
    // Aside first, then back from there: closer, a look up with the ground right behind, the character stays on their side.
    const Three aside{-std::sin(y) * behind.right, std::cos(y) * behind.right, behind.up};
    const Three back{-std::cos(p) * std::cos(y) * behind.back, -std::cos(p) * std::sin(y) * behind.back, -std::sin(p) * behind.back};
    const auto side = freeOf(eyes, along(eyes, aside, 1));
    const Three shoulder = along(eyes, aside, side.value_or(0));
    const auto free = side ? freeOf(shoulder, along(shoulder, back, 1)) : std::nullopt;
    if (!free)
        return std::nullopt;
    const auto now = std::chrono::steady_clock::now();
    const double part = 1 - std::exp(-std::chrono::duration<double>(now - std::exchange(placedAt_, now)).count() / kEase);
    reach_ = *free < reach_ ? *free : reach_ + (*free - reach_) * part;
    return behind.back * reach_ >= kLeast ? std::optional(along(shoulder, back, reach_)) : std::nullopt;
}

// The materials' numbers, ours or the game's own again.
void View::shade(bool outside)
{
    // The game's own numbers, kept from one character to the next: a load may leave ours there.
    static std::vector<std::optional<float>> owns(line_->shades.size());
    for (std::size_t i = 0; i < shades_.size(); ++i) {
        Shade& shade = shades_[i];
        if (!shade.read.call())
            continue;
        const float now = shade.read.answer<float>();
        if (outside && now != shade.ours)
            owns[i] = now;
        if (!owns[i] || (!outside && now != shade.ours)) // none to give back, or the game wrote its own since
            continue;
        std::memcpy(shade.set.params.data() + shade.valueAt, outside ? &shade.ours : &*owns[i], sizeof(float));
        shade.set.call();
    }
}

void View::show(bool outside)
{
    if (outside != shown_)
        shade(outside);
    shown_ = outside;
    const std::lock_guard lock(lock_);
    if (outside && pose_)
        pose_->bend(look_[0], look_[1]);
    for (const auto& sized : sized_)
        if (sized)
            sized->small.settle(outside);
    for (const auto& piece : pieces_)
        if (piece->on)
            piece->seen.settle(outside);
}

} // namespace outside
