// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Overlay page of a CryEngine game (common/overlay), read through its Lua: the camera line, the mark lines' points
// ("x y z", then by tabs its title, flags, id and bars), the overlayhide line.

#include "overlay.hpp"
#include "third_person.hpp"

#include "../common/module.hpp"
#include "../common/overlay.hpp"
#include "core/own_memory.hpp"
#include "cry/script.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace cryoverlay {
namespace {

constexpr double kOverGround = 0.4; // metres: a mark above its thing's place

using Matrix = std::array<float, 2 * xm::cry::kMatrixRow + 1>; // from the first float of a place to its last (placeAmong)

// Where the entity a mark's id names (its __this) keeps its place; 0 when the id is no entity in memory.
std::uintptr_t placeKept(const std::string& id, const overlay::Point& point)
{
    using Members = std::array<float, 0x100 / sizeof(float)>; // far enough: what every entity opens with
    const std::uintptr_t entity = xm::cry::lastHex(id);
    const auto members = xm::own_memory::couldPoint(entity) ? xm::own_memory::readAs<Members>(entity) : std::nullopt;
    const auto at = members ? xm::cry::placeAmong(*members, {point.x, point.y, point.z}) : std::nullopt;
    return at ? entity + *at * sizeof(float) : 0;
}

// A mark line's answer: one point per line, "x y z", then by tabs its title, its flags, its id and its bars.
void parsePoints(const std::string& text, std::size_t line, std::vector<overlay::Point>& points)
{
    std::istringstream lines(text);
    for (std::string row; std::getline(lines, row);) {
        const auto [where, title, flags, id, shares] = xm::cry::markFields(row);
        overlay::Point point;
        std::istringstream place(where), bars(shares);
        if (!(place >> point.x >> point.y >> point.z))
            continue;
        point.line = line;
        point.title = title;
        point.id = id;
        point.placeAt = placeKept(id, point);
        point.z += kOverGround;
        for (float* const bar : {&point.bar, &point.posture})
            if (float share = 0; bars >> share)
                *bar = std::clamp(share, 0.0f, 1.0f);
        point.stolen = flags.find('s') != std::string::npos;
        point.locked = flags.find('l') != std::string::npos;
        point.hostile = flags.find('h') != std::string::npos;
        point.treasure = flags.find('t') != std::string::npos;
        points.push_back(std::move(point));
    }
}

} // namespace

void start(const PwHost* host, const xm::cry::Manifest& manifest, Calls calls)
{
    const auto shared = std::make_shared<Calls>(std::move(calls));
    overlay::Source source;
    for (const xm::cry::Mark& mark : manifest.marks)
        source.marks.push_back(overlay::markOfLine(mark, mark.lua.contains("{minimum}")));
    source.view = [&manifest, shared](std::string& error) -> std::optional<overlay::View> {
        std::string out;
        if (!shared->lua(manifest.camera, out)) {
            error = "camera line: " + out;
            return std::nullopt;
        }
        const auto view = xm::cry::parseView(out);
        if (!view) {
            error = "camera line: not ten numbers: " + out;
            return std::nullopt;
        }
        overlay::View seen{};
        std::copy(std::begin(view->place), std::end(view->place), seen.place);
        std::copy(std::begin(view->ahead), std::end(view->ahead), seen.ahead);
        std::copy(std::begin(view->up), std::end(view->up), seen.up);
        seen.fov = view->fov;
        seen.here = thirdperson::eyes(); // distances, the radar, a goal reached: the character's, not the view's behind him
        return seen;
    };
    source.placeNow = [](std::uintptr_t placeAt) -> std::optional<overlay::Place> {
        const auto at = xm::own_memory::readAs<Matrix>(placeAt);
        if (!at)
            return std::nullopt;
        return overlay::Place{(*at)[0], (*at)[xm::cry::kMatrixRow], (*at)[2 * xm::cry::kMatrixRow] + kOverGround};
    };
    source.points = [&manifest, shared](std::size_t line, double range, int minimum, std::vector<overlay::Point>& points,
                                         std::string& error) {
        if (const auto& pins = manifest.marks[line].pins; !pins.empty()) {
            const std::size_t before = points.size();
            if (!shared->pins(pins, range, points, error))
                return false;
            for (std::size_t i = before; i < points.size(); ++i)
                points[i].line = line;
            return true;
        }
        std::string out;
        const std::string lua = xm::syntax::fill(manifest.marks[line].lua, {{"range", std::format("{}", range)},
                                                                          {"minimum", std::format("{}", minimum)}});
        if (!shared->lua(lua, out)) {
            error = out;
            return false;
        }
        parsePoints(out, line, points);
        return true;
    };
    source.ready = [shared] { return shared->ready(); };
    if (!manifest.overlayHide.empty())
        source.hides = [&manifest, shared] {
            if (const auto& object = manifest.overlayHideObject; object && xm::cry::objectHolds(object->name, object->offset) == true)
                return true;
            static std::string lastError; // an error said when it changes, not at each read
            std::string hide;
            const bool answered = shared->lua(manifest.overlayHide, hide);
            xm::modules::sayChanged(lastError, answered ? "" : "overlayhide line: " + hide);
            return answered && hide == "true";
        };
    source.crosshair = shared->crosshair;
    source.crosshairOn = shared->crosshairOn;
    source.minimap = !manifest.worldMaps.empty();
    overlay::start(host, std::move(source));
}

} // namespace cryoverlay
