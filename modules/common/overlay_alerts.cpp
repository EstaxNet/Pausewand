#include "overlay_alerts.hpp"

#include "core/i18n.hpp"

#include <pausewand.h>
#include <windows.h>

#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <thread>

namespace alerts {

namespace {

constexpr float kRadarPx = 80; // the radar's radius, times the menu's scale
constexpr float kBeepMetres = 30;
constexpr float kThreatMetres = 20; // an enemy closer sets off the threat alert
constexpr std::uint32_t kThreatColor = 0xFF4040FF;
constexpr std::uint32_t kRadarShade = 0x90101010;

} // namespace

void drawRadar(const PwHost& host, PwCanvas* canvas, const std::vector<RadarDot>& dots, double yaw, double range, float width,
               float height, float scale, int corner)
{
    const float radius = kRadarPx * scale, margin = kLeftPx * scale, marginTop = height * kLeftTop;
    const bool left = corner == 1 || corner == 3, bottom = corner == 2 || corner == 3; // 0 top-right, 1 top-left, 2 bottom-right, 3 bottom-left
    const float cx = left ? margin + radius : width - margin - radius;
    // Top keeps its usual inset (clear of the game's top HUD); the bottom hugs the edge by the same margin as the sides.
    const float cy = bottom ? height - margin - radius : marginTop + radius;
    host.drawCircle(canvas, cx, cy, radius, kRadarShade, 0.0f);
    host.drawCircle(canvas, cx, cy, radius, 0x80FFFFFF, 1.5f * scale);
    host.drawCircle(canvas, cx, cy, radius * 0.5f, 0x40FFFFFF, 1.0f * scale);
    const double cw = std::cos(yaw), sw = std::sin(yaw);
    for (const RadarDot& dot : dots) {
        const double ahead = dot.dx * cw + dot.dy * sw, aside = -dot.dx * sw + dot.dy * cw; // forward and right of the view
        float px = cx + static_cast<float>(aside / range) * radius, py = cy - static_cast<float>(ahead / range) * radius;
        if (const float d = std::hypot(px - cx, py - cy), rim = radius - 3.0f * scale; d > rim) {
            if (!dot.pinned)
                continue;
            px = cx + (px - cx) * rim / d; // farther than the range: at the edge, toward it
            py = cy + (py - cy) * rim / d;
        }
        host.drawCircle(canvas, px, py, (dot.pinned ? 4.5f : 3.5f) * scale, dot.color, 0.0f);
    }
    // The player: an arrow at the middle, pointing up.
    const float s = 7.0f * scale;
    host.drawLine(canvas, cx, cy - s, cx - s * 0.7f, cy + s * 0.7f, 0xFFFFFFFF, 2.0f * scale);
    host.drawLine(canvas, cx, cy - s, cx + s * 0.7f, cy + s * 0.7f, 0xFFFFFFFF, 2.0f * scale);
}

float underRadar(bool radarTopLeft, float height, float scale) // the summary sits at the top left, below the radar only when it is there too
{
    return radarTopLeft ? height * kLeftTop + 2.0f * kRadarPx * scale + 16.0f * scale : height * kLeftTop;
}

void drawSummary(const PwHost& host, PwCanvas* canvas, const std::vector<SummaryLine>& lines, double walkedMetres, float top,
                 float scale)
{
    float y = top;
    const float x = kLeftPx * scale;
    host.drawText(canvas, x, y, xm::tr("Session"), 0xFFFFFFFF, 17.0f * scale, 0);
    y += 24.0f * scale;
    for (const SummaryLine& line : lines)
        if (line.count > 0) {
            const std::string text = std::format("{}: {}", xm::tr(line.label.c_str()), line.count);
            host.drawText(canvas, x, y, text.c_str(), line.color, 15.0f * scale, 0);
            y += 20.0f * scale;
        }
    const std::string walked = walkedMetres >= 1000 ? std::format("{}: {:.1f} km", xm::tr("Walked"), walkedMetres / 1000.0)
                                                    : std::format("{}: {:.0f} m", xm::tr("Walked"), walkedMetres);
    host.drawText(canvas, x, y, walked.c_str(), 0xFFE0E0E0, 15.0f * scale, 0);
}

void drawThreat(const PwHost& host, PwCanvas* canvas, float metres, float width, float height, float scale)
{
    if (metres < 0 || metres > kThreatMetres)
        return;
    const std::string text = std::format("{}  {:.0f} m", xm::tr("Enemy near"), metres);
    host.drawText(canvas, width / 2.0f, height * 0.12f, text.c_str(), kThreatColor, 24.0f * scale, 1);
}

void startSounds(const PwHost* host, Sounds sounds)
{
    const auto shared = std::make_shared<Sounds>(std::move(sounds));
    // The detector: faster and higher as the closest treasure nears.
    std::thread([host, shared] {
        for (;;) {
            const float nearest = shared->treasureMetres();
            if (!shared->detectorOn() || host->menuOpen() || nearest < 0 || nearest > kBeepMetres) {
                Sleep(300);
                continue;
            }
            const float closeness = 1.0f - nearest / kBeepMetres; // 0 far, 1 there
            host->tone(600.0f + 900.0f * closeness, 70, 0.35f);
            Sleep(static_cast<DWORD>(1400.0f - 1250.0f * closeness));
        }
    }).detach();
    // The threat alert: armed again only after no enemy was near for 5 s (a fight does not keep beeping).
    std::thread([host, shared] {
        unsigned long long clearSince = 0; // when no enemy was near any more; 0 while one is
        bool armed = true;
        for (;; Sleep(250)) {
            const float enemy = shared->enemyMetres();
            if (enemy < 0 || enemy > kThreatMetres) {
                if (!clearSince)
                    clearSince = GetTickCount64();
                if (GetTickCount64() - clearSince > 5000)
                    armed = true;
                continue;
            }
            clearSince = 0;
            if (!shared->threatOn() || host->menuOpen() || !armed)
                continue;
            armed = false;
            host->tone(260.0f, 120, 0.5f);
            Sleep(180);
            host->tone(220.0f, 160, 0.5f);
        }
    }).detach();
}

} // namespace alerts
