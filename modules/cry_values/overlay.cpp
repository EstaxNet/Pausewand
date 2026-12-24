// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// The Overlay page of a CryEngine game (common/overlay), read through its Lua: the camera line, the mark lines' points
// ("x y z", then by tabs its title, flags and id), the overlayhide line.

#include "overlay.hpp"

#include "../common/overlay.hpp"

#include <format>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace cryoverlay {
namespace {

// A mark line's answer: one point per line, "x y z", then by tabs its title, its flags and its id.
void parsePoints(const std::string& text, std::size_t line, std::vector<overlay::Point>& points)
{
    std::istringstream lines(text);
    for (std::string row; std::getline(lines, row);) {
        const auto a = row.find('\t'), b = a == std::string::npos ? std::string::npos : row.find('\t', a + 1);
        overlay::Point point;
        std::istringstream place(row.substr(0, a));
        if (!(place >> point.x >> point.y >> point.z))
            continue;
        point.line = line;
        if (a != std::string::npos)
            point.title = row.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
        const auto c = b == std::string::npos ? std::string::npos : row.find('\t', b + 1);
        const std::string flags = b == std::string::npos ? "" : row.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
        if (c != std::string::npos)
            point.id = row.substr(c + 1);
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
        source.marks.push_back({mark.label, mark.icon, mark.lua.find("{minimum}") != std::string::npos});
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
        return seen;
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
        const std::string lua = xm::cry::fill(manifest.marks[line].lua, {{"range", std::format("{}", range)},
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
            static std::string lastError; // an error said when it changes, not at each read
            std::string hide;
            const bool answered = shared->lua(manifest.overlayHide, hide);
            const std::string error = answered ? "" : "overlayhide line: " + hide;
            if (error != lastError && !error.empty())
                shared->say(error);
            lastError = error;
            return answered && hide == "true";
        };
    source.say = shared->say;
    source.crosshair = shared->crosshair;
    source.crosshairOn = shared->crosshairOn;
    source.minimap = !manifest.worldMaps.empty();
    overlay::start(host, std::move(source));
}

} // namespace cryoverlay
