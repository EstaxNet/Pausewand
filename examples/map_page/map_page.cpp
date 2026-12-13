// SPDX-License-Identifier: MIT (examples/LICENSE): copy it into a module of any license.
// Example module: a drawing page, a small map of its own (no game data). A checkered picture made from the module's own
// pixels is the land, a few places are drawn over it, the player is a dot; the arrows move, + and - zoom, the wheel
// zooms where the pointer is, a click on a place picks it. See docs/sdk.md.

#include <pausewand.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

const PwHost* g_host = nullptr;

constexpr int kLand = 256;            // the land picture's side, in pixels
constexpr float kWorld = 1000.0f;     // the world's side, in its own units (a game's metres)
constexpr float kPanStep = 0.1f;      // of the shown width, per arrow press
constexpr float kZoomStep = 1.25f;    // per + or - press, or wheel notch
constexpr float kLeastZoom = 1.0f, kMostZoom = 16.0f;

struct Place {
    const char* name;
    float x, y; // in the world
};
constexpr Place kPlaces[] = {{"Harbour", 180, 720}, {"Old mill", 520, 300}, {"Tower", 830, 610}, {"Camp", 400, 860}};
constexpr float kPlayer[] = {470, 540};

float g_centreX = kWorld / 2, g_centreY = kWorld / 2; // the world point at the canvas's centre
float g_zoom = kLeastZoom;                            // 1: the whole world fits
int g_picked = -1;                                    // the place clicked last
std::uint32_t g_pixels[kLand * kLand];

// World to canvas: the whole world fits the canvas's shorter side at zoom 1.
struct View {
    float width, height, perUnit;
    float x(float wx) const { return width / 2 + (wx - g_centreX) * perUnit; }
    float y(float wy) const { return height / 2 + (wy - g_centreY) * perUnit; }
};

View viewOf(PwCanvas* canvas)
{
    View view{};
    g_host->canvasInfo(canvas, &view.width, &view.height, nullptr);
    view.perUnit = std::min(view.width, view.height) / kWorld * g_zoom;
    return view;
}

void zoomBy(float factor)
{
    g_zoom = std::clamp(g_zoom * factor, kLeastZoom, kMostZoom);
}

void draw(PwCanvas* canvas, void*)
{
    const View view = viewOf(canvas);
    float scale = 1;
    g_host->canvasInfo(canvas, nullptr, nullptr, &scale);
    float px = 0, py = 0;
    int clicks = 0, wheel = 0;
    g_host->canvasPointer(canvas, &px, &py, &clicks, &wheel);
    if (wheel)
        zoomBy(std::pow(kZoomStep, static_cast<float>(wheel)));

    // The land: the module's own picture, made once.
    void* land = g_host->picture("map_page/land", g_pixels, kLand, kLand);
    if (!land || !g_host->drawImage(canvas, land, view.x(0), view.y(0), view.x(kWorld), view.y(kWorld), 0, 0, 1, 1, 0xFFFFFFFF))
        g_host->drawRect(canvas, view.x(0), view.y(0), view.x(kWorld), view.y(kWorld), 0xFF406040, 0, 0);

    for (int i = 0; i < static_cast<int>(sizeof(kPlaces) / sizeof(kPlaces[0])); ++i) {
        const float x = view.x(kPlaces[i].x), y = view.y(kPlaces[i].y), r = 7 * scale;
        if ((clicks & 1) && std::hypot(px - x, py - y) < r * 2)
            g_picked = i;
        g_host->drawCircle(canvas, x, y, r, i == g_picked ? 0xFF40C0FF : 0xFFFFFFFF, 0);
        g_host->drawText(canvas, x, y + r + 2 * scale, kPlaces[i].name, 0xFFFFFFFF, 16 * scale, 1);
    }
    g_host->drawCircle(canvas, view.x(kPlayer[0]), view.y(kPlayer[1]), 6 * scale, 0xFF3060FF, 0);

    char line[96];
    std::snprintf(line, sizeof(line), "Zoom x%.1f%s%s", g_zoom, g_picked >= 0 ? "   Picked: " : "", g_picked >= 0 ? kPlaces[g_picked].name : "");
    g_host->drawText(canvas, 12 * scale, 10 * scale, line, 0xFFFFFFFF, 18 * scale, 0);
}

void nav(int key, void*)
{
    const float step = kPanStep * kWorld / g_zoom;
    switch (key) {
    case PW_NAV_LEFT: g_centreX -= step; break;
    case PW_NAV_RIGHT: g_centreX += step; break;
    case PW_NAV_UP: g_centreY -= step; break;
    case PW_NAV_DOWN: g_centreY += step; break;
    case PW_NAV_MORE: zoomBy(kZoomStep); break;
    case PW_NAV_LESS: zoomBy(1 / kZoomStep); break;
    case PW_NAV_SELECT: g_centreX = kPlayer[0], g_centreY = kPlayer[1]; break; // back to the player
    default: break;
    }
    g_centreX = std::clamp(g_centreX, 0.0f, kWorld);
    g_centreY = std::clamp(g_centreY, 0.0f, kWorld);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if ((host->version >> 16) != PW_SDK_VERSION_MAJOR || !PW_HAS(host, canvasPointer))
        return false;
    g_host = host;
    for (int y = 0; y < kLand; ++y) // green and darker green squares, the colours 0xAABBGGRR as RGBA bytes
        for (int x = 0; x < kLand; ++x)
            g_pixels[y * kLand + x] = ((x / 32 + y / 32) % 2) ? 0xFF3C6E3C : 0xFF2E5530;
    host->canvasPage(host->root, "Map", draw, nav, nullptr);
    return true;
}
