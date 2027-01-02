// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "view/menu_view.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include "core/i18n.hpp"
#include "core/manifest_syntax.hpp"
#include "core/scripts.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <format>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>

namespace xm {
namespace {

// A slider's value: whole when its step is (a level, 24), else with two decimals.
std::string sliderText(const Slider& slider)
{
    return slider.step >= 1 && slider.step == std::floor(slider.step) ? std::format("{:.0f}", *slider.value)
                                                                        : std::format("{:.2f}", *slider.value);
}

// Where each clickable thing is drawn, filled during drawMenu.
std::vector<Hotspot>* g_spots = nullptr;
// What ImGui draws for a tile's picture, from Chrome::picture, during drawMenu.
const GamePictures* g_picture = nullptr;
void* g_artwork = nullptr;              // Chrome::artwork, while drawMenu runs
ImTextureData* g_themeArtwork = nullptr; // Chrome::themeArtwork, the same
ImVec2 g_pointer{-1.0f, -1.0f};          // Chrome::pointerX and pointerY, the same

// The theme of the frame being drawn: set by drawMenu, kept for the notice and the pointer drawn after it.
const Theme* g_theme = nullptr; // set by useTheme, and by drawMenu from its chrome

const Theme& th()
{
    return g_theme ? *g_theme : defaultTheme();
}

constexpr float kFullTurn = 6.2831853f; // 2 pi radians
constexpr ImU32 kClear = IM_COL32(0, 0, 0, 0); // nothing drawn: a card's fill, for its border alone

ImU32 withAlpha(ImU32 color, int alpha)
{
    return (color & 0x00FFFFFF) | static_cast<ImU32>(std::clamp(alpha, 0, 255)) << 24;
}

// A theme picture as ImGui draws it, or nothing when it did not load.
std::optional<ImTextureRef> themePicture(ImTextureData* texture)
{
    if (!texture || texture->Width <= 0 || texture->Height <= 0)
        return std::nullopt;
    ImTextureRef ref;
    ref._TexData = texture;
    return ref;
}

// How many times as wide as high a loaded picture is.
float aspectOf(const ImTextureData& picture)
{
    return static_cast<float>(picture.Width) / static_cast<float>(picture.Height);
}

struct Pen {
    ImDrawList& draw;
    ImFont* font;
    float size;
    bool display = false; // a title: the theme's capitals, letter spacing and gradient
    bool gradient = true; // a title in the theme's gradient, when it has one; false: in the color it is given

    // Running text at the theme's text scale (a narrow face may need it larger); titles at the size given.
    Pen(ImDrawList& on, ImFont* face, float px, bool title = false, bool titleGradient = true)
        : draw(on), font(face), size(title ? px : px * th().textScale), display(title), gradient(titleGradient)
    {
    }

    std::string shown(const std::string& text) const
    {
        return visualOrder(display && th().displayUpper ? upperCase(text, language()) : text);
    }
    // A title's letter spacing; none in the writings whose signs are joined or stand on each other.
    float tracking() const
    {
        const std::string_view written = language();
        return display && written != "ar" && written != "th" ? th().displayTracking * size : 0.0f;
    }
    // Each glyph of UTF-8 text, for letter spacing.
    template <class F>
    static void glyphs(const std::string& text, F each)
    {
        for (std::size_t i = 0; i < text.size();) {
            const auto c = static_cast<unsigned char>(text[i]);
            const std::size_t length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            each(text.substr(i, length));
            i += length;
        }
    }
    float width(const std::string& raw) const
    {
        const std::string text = shown(raw);
        float extra = 0.0f;
        if (tracking() > 0.0f)
            glyphs(text, [&](const std::string&) { extra += tracking(); });
        return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x + std::max(0.0f, extra - tracking());
    }
    void at(float x, float y, ImU32 color, const std::string& raw) const
    {
        const std::string text = shown(raw);
        const auto put = [&](float px, float py, ImU32 ink) {
            if (tracking() <= 0.0f) {
                draw.AddText(font, size, {px, py}, ink, text.c_str());
                return;
            }
            glyphs(text, [&](const std::string& glyph) {
                draw.AddText(font, size, {px, py}, ink, glyph.c_str());
                px += font->CalcTextSizeA(size, FLT_MAX, 0.0f, glyph.c_str()).x + tracking();
            });
        };
        // A title's halo: the text in the glow color, drawn around itself a few times (each copy at the glow's alpha).
        if (display && (th().titleGlow >> 24)) {
            constexpr int kHaloCopies = 8;
            constexpr float kHaloSpread = 0.08f; // of the text's size
            for (int i = 0; i < kHaloCopies; ++i) {
                const float angle = kFullTurn * static_cast<float>(i) / kHaloCopies;
                put(x + std::cos(angle) * size * kHaloSpread, y + std::sin(angle) * size * kHaloSpread, th().titleGlow);
            }
        }
        const int first = draw.VtxBuffer.Size;
        put(x, y, color);
        if (display && gradient && th().titleTop)
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(&draw, first, draw.VtxBuffer.Size, {x, y}, {x, y + size}, *th().titleTop,
                                                          *th().titleBottom);
    }
    // Text centered vertically in a band of height `height`.
    void left(float x, float y, float height, ImU32 color, const std::string& text) const { at(x, y + (height - size) / 2.0f, color, text); }
    void right(float x, float y, float height, ImU32 color, const std::string& text) const { left(x - width(text), y, height, color, text); }
    void center(float x0, float x1, float y, float height, ImU32 color, const std::string& text) const
    {
        left((x0 + x1 - width(text)) / 2.0f, y, height, color, text);
    }
    // Wrapped in `wrap` pixels; returns the height used.
    float paragraph(float x, float y, float wrap, ImU32 color, const std::string& text) const
    {
        if (hasArabic(text))
            return arabicParagraph(x, y, wrap, color, text);
        draw.AddText(font, size, {x, y}, color, text.c_str(), nullptr, wrap);
        return paragraphHeight(wrap, text);
    }
    float paragraphHeight(float wrap, const std::string& text) const
    {
        return hasArabic(text) ? size * static_cast<float>(arabicLines(wrap, text).size()) : font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str()).y;
    }

private:
    // The lines of a wrapped text, cut in the order it is read (each is put in the order it is drawn after).
    std::vector<std::string> arabicLines(float wrap, const std::string& text) const
    {
        std::vector<std::string> lines;
        for (const auto part : std::views::split(text, '\n')) {
            std::string line;
            for (const auto each : std::views::split(part, ' ')) {
                const std::string word{std::string_view(each)};
                if (const std::string longer = line.empty() ? word : line + " " + word; line.empty() || width(longer) <= wrap) {
                    line = longer;
                } else {
                    lines.push_back(std::move(line));
                    line = word;
                }
            }
            lines.push_back(std::move(line));
        }
        return lines;
    }
    float arabicParagraph(float x, float y, float wrap, ImU32 color, const std::string& text) const
    {
        const float top = y;
        for (const std::string& line : arabicLines(wrap, text)) {
            right(x + wrap, y, size, color, line);
            y += size;
        }
        return y - top;
    }
};

// `text` cut to `room` pixels with an ellipsis, between glyphs, when it is wider (a module's long page title).
std::string fitted(const Pen& pen, const std::string& text, float room)
{
    if (pen.width(text) <= room)
        return text;
    std::vector<std::size_t> ends; // where each glyph ends
    Pen::glyphs(text, [&](const std::string& glyph) { ends.push_back((ends.empty() ? 0 : ends.back()) + glyph.size()); });
    const auto cut = [&](std::size_t end) { return text.substr(0, end) + "\xE2\x80\xA6"; };
    const auto past = std::ranges::partition_point(ends, [&](std::size_t end) { return pen.width(cut(end)) <= room; });
    return cut(past == ends.begin() ? 0 : *std::prev(past));
}

// The end of `text` that `room` pixels hold, between glyphs: what is being typed, its caret last.
std::string endFitted(const Pen& pen, const std::string& text, float room)
{
    std::vector<std::size_t> starts; // where each glyph starts
    std::size_t at = 0;
    Pen::glyphs(text, [&](const std::string& glyph) { starts.push_back(at), at += glyph.size(); });
    const auto from = std::ranges::partition_point(starts, [&](std::size_t start) { return pen.width(text.substr(start)) > room; });
    return from == starts.end() ? std::string() : text.substr(*from);
}

struct Box {
    float x0, y0, x1, y1;
    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
};

// How many of `size`, `gap` apart, `room` holds; one at least.
std::size_t howMany(float room, float size, float gap)
{
    return static_cast<std::size_t>(std::max(1.0f, (room + gap) / (size + gap)));
}

void spot(const Box& box, Spot what, std::size_t index)
{
    if (g_spots)
        g_spots->push_back({box.x0, box.y0, box.x1, box.y1, what, index});
}

void card(ImDrawList& draw, const Box& box, float radius, ImU32 fill, ImU32 border, float thickness)
{
    draw.AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, fill, radius);
    // A border as thick as its corners' radius, or thicker, is drawn square: ImGui's stroke of so small an arc spikes across the
    // whole box (a theme with near-square corners, 2, at 150% text on a 1440-pixel screen: a 6 px border on 4 px corners).
    draw.AddRect({box.x0, box.y0}, {box.x1, box.y1}, border, radius <= thickness ? 0.0f : radius, 0, thickness);
}

// Where a list is scrolled to, as a thin bar in the gap at the right of `x`: `shown` of `count` lines from the `first`, on
// a track `height` high from `y`.
void scrollBar(ImDrawList& draw, float x, float y, float height, std::size_t first, std::size_t shown, std::size_t count, float s)
{
    const float thumb = std::max(24.0f * s, height * static_cast<float>(shown) / static_cast<float>(count));
    const float top = y + (height - thumb) * static_cast<float>(first) / static_cast<float>(count - shown);
    draw.AddRectFilled({x + 5.0f * s, top}, {x + 9.0f * s, top + thumb}, th().borderStrong, 2.0f * s);
}

// A soft halo around a box: the theme's glow, fading out in a few steps.
void glow(ImDrawList& draw, float x0, float y0, float x1, float y1, float radius, float s)
{
    const int alpha = static_cast<int>(th().glow >> 24);
    if (alpha == 0)
        return;
    for (int i = 1; i <= 5; ++i) {
        const float grow = static_cast<float>(i) * 2.5f * s;
        draw.AddRect({x0 - grow, y0 - grow}, {x1 + grow, y1 + grow}, withAlpha(th().glow, alpha * (6 - i) / 8), radius + grow, 0, 2.5f * s);
    }
}

// A box with its two top corners cut (Notch), else rounded.
void shape(ImDrawList& draw, const Box& box, float radius, ImU32 fill, ImU32 border, float thickness, float s)
{
    if (th().motif != Motif::Notch) {
        card(draw, box, radius, fill, border, thickness);
        return;
    }
    const float c = 10.0f * s;
    const ImVec2 points[] = {{box.x0 + c, box.y0}, {box.x1 - c, box.y0}, {box.x1, box.y0 + c}, {box.x1, box.y1}, {box.x0, box.y1}, {box.x0, box.y0 + c}};
    draw.AddConvexPolyFilled(points, 6, fill);
    draw.AddPolyline(points, 6, border, ImDrawFlags_Closed, thickness);
}

// The focus color now: steady, or beating with the theme's focus.pulse (its alpha between 55% and all of it).
ImU32 focusColor()
{
    if (th().focusPulse <= 0.0f)
        return th().focus;
    constexpr float kDimmest = 0.55f;
    const float beat = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * kFullTurn / th().focusPulse);
    return withAlpha(th().focus, static_cast<int>(static_cast<float>(th().focus >> 24) * (kDimmest + (1.0f - kDimmest) * beat)));
}

// A card that has focus, marked as the theme's focus.style says: `fill` its card color, `thickness` an outline's.
void focusedCard(ImDrawList& draw, const Box& box, float radius, ImU32 fill, float thickness, float s)
{
    const ImU32 color = focusColor();
    switch (th().focusStyle) {
    case FocusStyle::Outline:
        card(draw, box, radius, fill, color, thickness);
        break;
    case FocusStyle::Fill: {
        constexpr int kWash = 56; // the focus color's alpha over the card
        card(draw, box, radius, fill, color, 1.0f * s);
        draw.AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, withAlpha(color, kWash * static_cast<int>(color >> 24) / 255), radius);
        break;
    }
    case FocusStyle::Bar: { // down the left side, between the card's rounded corners
        constexpr float kBarWidth = 4.0f;
        card(draw, box, radius, fill, th().borderStrong, 1.0f);
        draw.AddRectFilled({box.x0, box.y0 + radius}, {box.x0 + kBarWidth * s, box.y1 - radius}, color);
        break;
    }
    case FocusStyle::Bracket: {
        constexpr float kArm = 14.0f, kStroke = 2.0f; // each bracket's arm and line
        card(draw, box, radius, fill, th().border, 1.0f);
        const float arm = std::min(kArm * s, box.height() / 3.0f), w = kStroke * s;
        for (const auto [cx, cy, dx, dy] : {std::array{box.x0, box.y0, 1.0f, 1.0f}, std::array{box.x1, box.y0, -1.0f, 1.0f},
                                           std::array{box.x0, box.y1, 1.0f, -1.0f}, std::array{box.x1, box.y1, -1.0f, -1.0f}}) {
            draw.AddLine({cx, cy}, {cx + dx * arm, cy}, color, w);
            draw.AddLine({cx, cy}, {cx, cy + dy * arm}, color, w);
        }
        break;
    }
    }
}

void diamond(ImDrawList& draw, float cx, float cy, float r, ImU32 color, bool filled, float thickness = 1.0f)
{
    if (filled)
        draw.AddQuadFilled({cx, cy - r}, {cx + r, cy}, {cx, cy + r}, {cx - r, cy}, color);
    else
        draw.AddQuad({cx, cy - r}, {cx + r, cy}, {cx, cy + r}, {cx - r, cy}, color, thickness);
}

// A star's outline filled, `points` around its centre: in triangles, as it is not convex.
void fillStar(ImDrawList& draw, ImVec2 centre, std::span<const ImVec2> points, ImU32 color)
{
    for (std::size_t i = 0; i < points.size(); ++i)
        draw.AddTriangleFilled(centre, points[i], points[(i + 1) % points.size()], color);
}

// The mark of a checked tile, at (x, y), its top left.
void checkMark(ImDrawList& draw, float x, float y, float s)
{
    switch (th().motif) {
    case Motif::Diamond:
        diamond(draw, x + 9.0f * s, y + 9.0f * s, 10.0f * s, th().panel, true);
        diamond(draw, x + 9.0f * s, y + 9.0f * s, 7.0f * s, th().accent, true);
        break;
    case Motif::Ring:
        draw.AddCircleFilled({x + 9.0f * s, y + 9.0f * s}, 8.0f * s, th().danger);
        draw.AddCircle({x + 9.0f * s, y + 9.0f * s}, 8.0f * s, th().accent, 0, 2.0f * s);
        break;
    case Motif::Notch: {
        const ImVec2 points[] = {{x + 4.0f * s, y}, {x + 18.0f * s, y}, {x + 14.0f * s, y + 14.0f * s}, {x, y + 14.0f * s}};
        draw.AddConvexPolyFilled(points, 4, th().accent);
        break;
    }
    case Motif::Plain: {
        const float mark = 24.0f * s;
        draw.AddRectFilled({x, y}, {x + mark, y + mark}, th().focus, 7.0f * s);
        const ImVec2 tick[] = {{x + 6.0f * s, y + 12.5f * s}, {x + 10.5f * s, y + 17.0f * s}, {x + 18.5f * s, y + 7.5f * s}};
        draw.AddPolyline(tick, 3, th().onAccent, 0, 2.6f * s);
        break;
    }
    }
}

// Line icons, drawn in a square of side `size` centered on (cx, cy).
void icon(ImDrawList& draw, const std::string& name, float cx, float cy, float size, ImU32 color)
{
    const float r = size / 2.0f;
    const float t = std::max(1.5f, size / 13.0f);
    const auto p = [&](float x, float y) { return ImVec2{cx + x * r, cy + y * r}; };
    const auto line = [&](float x0, float y0, float x1, float y1) { draw.AddLine(p(x0, y0), p(x1, y1), color, t); };
    if (name == "player") {
        draw.AddCircle(p(0, -0.35f), r * 0.38f, color, 0, t);
        draw.PathArcTo(p(0, 1.0f), r * 0.85f, 3.4f, 6.02f);
        draw.PathStroke(color, 0, t);
    } else if (name == "inventory") {
        draw.AddRect(p(-0.75f, -0.3f), p(0.75f, 0.85f), color, r * 0.15f, 0, t);
        draw.PathArcTo(p(0, -0.3f), r * 0.38f, 3.14f, 6.28f);
        draw.PathStroke(color, 0, t);
    } else if (name == "loot") { // the Auto loot page: an arrow going down into a tray
        line(0, -0.85f, 0, 0.3f);
        line(-0.4f, -0.1f, 0, 0.3f);
        line(0.4f, -0.1f, 0, 0.3f);
        const ImVec2 tray[] = {p(-0.85f, 0.25f), p(-0.85f, 0.8f), p(0.85f, 0.8f), p(0.85f, 0.25f)};
        draw.AddPolyline(tray, 4, color, 0, t);
    } else if (name == "add") {
        line(-0.75f, 0, 0.75f, 0);
        line(0, -0.75f, 0, 0.75f);
    } else if (name == "world") {
        draw.AddCircle(p(0, 0), r * 0.85f, color, 0, t);
        line(-0.85f, 0, 0.85f, 0);
        draw.AddEllipse(p(0, 0), {r * 0.38f, r * 0.85f}, color, 0.0f, 0, t);
    } else if (name == "settings") {
        draw.AddCircle(p(0, 0), r * 0.32f, color, 0, t);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 0.785f;
            line(std::cos(a) * 0.55f, std::sin(a) * 0.55f, std::cos(a) * 0.88f, std::sin(a) * 0.88f);
        }
    } else if (name == "status") {
        const ImVec2 points[] = {p(-0.9f, 0.1f), p(-0.45f, 0.1f), p(-0.2f, -0.6f), p(0.2f, 0.7f), p(0.45f, 0.1f), p(0.9f, 0.1f)};
        draw.AddPolyline(points, 6, color, 0, t);
    } else if (name == "radar") { // the Overlay page: rings, the sweep and a blip it has just passed
        draw.AddCircle(p(0, 0), r * 0.88f, color, 0, t);
        draw.AddCircle(p(0, 0), r * 0.45f, color, 0, t * 0.8f);
        line(0, 0, 0.62f, -0.62f);
        draw.AddCircleFilled(p(0, 0), t * 0.9f, color);
        draw.AddCircleFilled(p(0.42f, 0.18f), t * 1.3f, color);
    } else if (name == "map") { // a Map page: a map folded in three, its folds zigzagging
        const ImVec2 outline[] = {p(-0.9f, -0.62f), p(-0.3f, -0.85f), p(0.3f, -0.62f), p(0.9f, -0.85f),
                                  p(0.9f, 0.62f),   p(0.3f, 0.85f),   p(-0.3f, 0.62f), p(-0.9f, 0.85f)};
        draw.AddPolyline(outline, 8, color, ImDrawFlags_Closed, t);
        line(-0.3f, -0.85f, -0.3f, 0.62f);
        line(0.3f, -0.62f, 0.3f, 0.85f);
    } else if (name == "summon") { // the Summon page: a summoning circle, a five-pointed star drawn in one stroke inside
        draw.AddCircle(p(0, 0), r * 0.9f, color, 0, t);
        ImVec2 star[5];
        for (int i = 0; i < 5; ++i) { // every second point of five around the circle, from the top
            const float a = -1.5708f + static_cast<float>(i * 2 % 5) * 1.2566f;
            star[i] = p(std::cos(a) * 0.9f, std::sin(a) * 0.9f);
        }
        draw.AddPolyline(star, 5, color, ImDrawFlags_Closed, t);
    } else if (name == "search") {
        draw.AddCircle(p(-0.15f, -0.15f), r * 0.55f, color, 0, t);
        line(0.25f, 0.25f, 0.8f, 0.8f);
    } else if (name == "power") {
        draw.PathArcTo(p(0, 0.08f), r * 0.68f, -1.0f, 4.14f);
        draw.PathStroke(color, 0, t);
        line(0, -0.85f, 0, -0.05f);
    } else if (name == "sliders") {
        line(-0.8f, -0.4f, 0.8f, -0.4f);
        line(-0.8f, 0.4f, 0.8f, 0.4f);
        draw.AddCircleFilled(p(0.3f, -0.4f), r * 0.2f, color);
        draw.AddCircleFilled(p(-0.35f, 0.4f), r * 0.2f, color);
    } else if (name == "choice") {
        line(-0.35f, -0.5f, -0.8f, 0);
        line(-0.8f, 0, -0.35f, 0.5f);
        line(0.35f, -0.5f, 0.8f, 0);
        line(0.8f, 0, 0.35f, 0.5f);
    } else if (name == "action") {
        draw.AddTriangle(p(-0.45f, -0.7f), p(-0.45f, 0.7f), p(0.7f, 0), color, t);
    } else if (name == "chevron") {
        line(-0.25f, -0.6f, 0.35f, 0);
        line(0.35f, 0, -0.25f, 0.6f);
    } else if (name == "chevron-down") {
        line(-0.6f, -0.25f, 0, 0.35f);
        line(0, 0.35f, 0.6f, -0.25f);
    } else if (name == "chevron-left") {
        line(0.25f, -0.6f, -0.35f, 0);
        line(-0.35f, 0, 0.25f, 0.6f);
    } else if (name == "close") {
        line(-0.55f, -0.55f, 0.55f, 0.55f);
        line(0.55f, -0.55f, -0.55f, 0.55f);
    } else {
        draw.AddCircle(p(0, 0), r * 0.5f, color, 0, t);
    }
}

// What each kind of row is called, its icon and how it is used (in English: translated when shown).
struct Kind {
    const char* icon;
    const char* name;
    const char* use;
};

Kind kindOf(const Row& row)
{
    return std::visit(Overloaded{
        [](const Toggle&) { return Kind{"power", "Switch", "Enter switches it on or off."}; },
        [](const Slider&) { return Kind{"sliders", "Slider", "Left and right change the value."}; },
        [](const Choice&) { return Kind{"choice", "Choice", "Left and right pick an option."}; },
        [](const Factor&) { return Kind{"choice", "Choice", "Left and right pick an option."}; },
        [](const Action&) { return Kind{"action", "Action", "Enter runs it."}; },
        [](const Text&) { return Kind{"choice", "Text", "Enter types in it."}; },
        [](const Info&) { return Kind{"status", "Value", "Read from the game."}; },
        [](const Link&) { return Kind{"chevron", "Page", "Enter or right opens it."}; },
    }, row.kind);
}

// A page's own icon when it has one, else its kind's.
std::string kindIcon(const Row& row)
{
    const Link* const link = std::get_if<Link>(&row.kind);
    return link && !link->page->icon().empty() ? link->page->icon() : kindOf(row).icon;
}

std::string choiceText(const Choice& choice)
{
    const auto count = static_cast<int>(choice.options.size());
    return *choice.index >= 0 && *choice.index < count ? xm::shown(choice.options[static_cast<std::size_t>(*choice.index)]) : "-";
}

// A text row's or a value's text, "-" when it holds none.
std::string textOrDash(const std::string& text)
{
    return text.empty() ? "-" : text;
}

// How wide pill() draws `text` (already translated) with `pen`.
float pillWidth(const Pen& pen, const std::string& text)
{
    return pen.width(text) + pen.size * 1.8f;
}

// A rounded label ("ON", "PAGE"...); returns its width, the text translated (the caller moves on by what was drawn).
float pill(ImDrawList& draw, const Pen& pen, float x, float y, const std::string& raw, ImU32 fill, ImU32 border, ImU32 color)
{
    const std::string text = tr(raw.c_str());
    const float height = pen.size * 2.0f;
    const float width = pillWidth(pen, text);
    card(draw, {x, y, x + width, y + height}, height / 2.0f, fill, border, 1.0f);
    pen.center(x, x + width, y, height, color, text);
    return width;
}

constexpr float kCapHeight = 1.9f; // a key's cap, in parts of its pen's size

// A key drawn as a cap in `cap` (capBox's), its name (already translated) in the middle.
void keyCap(ImDrawList& draw, const Pen& pen, const Box& cap, const std::string& key, ImU32 fill, ImU32 border, ImU32 color)
{
    card(draw, cap, pen.size * 0.4f, fill, border, 1.0f);
    pen.center(cap.x0, cap.x1, cap.y0, pen.size * kCapHeight, color, key);
}

// A cap for that pen from `x0` to `x1`, centered vertically in a line.
Box capBox(const Pen& pen, float x0, float x1, float y, float height)
{
    const float capHeight = pen.size * kCapHeight, top = y + (height - capHeight) / 2.0f;
    return {x0, top, x1, top + capHeight};
}

// A key hint's spacing, in parts of its pen's size: inside its cap, after it, and after the hint.
constexpr float kHintPad = 0.55f, kHintGap = 1.5f;

// A key cap followed by what it does; returns the x after it.
float keyHint(ImDrawList& draw, const Pen& pen, float x, float y, float height, const std::string& rawKey, const std::string& rawWhat)
{
    const std::string key = tr(rawKey.c_str()), what = tr(rawWhat.c_str());
    const float pad = pen.size * kHintPad;
    const float capWidth = pen.width(key) + pad * 2.0f;
    keyCap(draw, pen, capBox(pen, x, x + capWidth, y, height), key, kClear, th().borderStrong, th().text);
    x += capWidth + pad;
    pen.left(x, y, height, th().muted, what);
    return x + pen.width(what) + pen.size * kHintGap;
}

constexpr float kStepperPad = 38.0f; // a stepper's side, its arrow in the middle: menu pixels

// A value between its two arrows, in a box at the right of a row's card; returns the width it takes.
float drawStepper(ImDrawList& draw, const Pen& pen, const std::string& text, float right, float y, float height, float s)
{
    const float w = pen.width(text) + kStepperPad * 2.0f * s, h = 42.0f * s, top = y + (height - h) / 2.0f;
    card(draw, {right - w, top, right, top + h}, th().radiusChip * s, kClear, th().border, 1.0f);
    icon(draw, "chevron-left", right - w + 18.0f * s, top + h / 2.0f, 12.0f * s, th().muted);
    pen.center(right - w, right, top, h, th().text, text);
    icon(draw, "chevron", right - 18.0f * s, top + h / 2.0f, 12.0f * s, th().muted);
    return w;
}

// The value at the right of a row's card; returns the width it takes.
float drawValue(ImDrawList& draw, const Pen& pen, const Row& row, float right, float y, float height, float s, bool focused, float room)
{
    return std::visit(Overloaded{
        [&](const Toggle& toggle) {
            const float w = 72.0f * s, h = 38.0f * s, knob = 15.0f * s;
            const float top = y + (height - h) / 2.0f;
            draw.AddRectFilled({right - w, top}, {right, top + h}, *toggle.value ? th().chipOn : th().well, h / 2.0f);
            draw.AddRect({right - w, top}, {right, top + h}, th().borderStrong, h / 2.0f, 0, 1.0f);
            const float knobX = *toggle.value ? right - h / 2.0f : right - w + h / 2.0f;
            draw.AddCircleFilled({knobX, top + h / 2.0f}, knob, *toggle.value ? th().chipOnText : th().muted);
            return w;
        },
        [&](const Slider& slider) {
            const std::string text = sliderText(slider);
            pen.right(right, y, height, th().text, text);
            const float textWidth = pen.width(text) + 14.0f * s;
            const float barWidth = 180.0f * s;
            const float x1 = right - textWidth, x0 = x1 - barWidth, mid = y + height / 2.0f;
            const float range = slider.max - slider.min;
            const float ratio = range > 0.0f ? std::clamp((*slider.value - slider.min) / range, 0.0f, 1.0f) : 0.0f;
            draw.AddRectFilled({x0, mid - 3.0f * s}, {x1, mid + 3.0f * s}, th().chip, 3.0f * s);
            draw.AddRectFilled({x0, mid - 3.0f * s}, {x0 + barWidth * ratio, mid + 3.0f * s}, th().text, 3.0f * s);
            draw.AddCircleFilled({x0 + barWidth * ratio, mid}, 9.0f * s, th().focus);
            return textWidth + barWidth + 9.0f * s;
        },
        [&](const Choice& choice) { return drawStepper(draw, pen, choiceText(choice), right, y, height, s); },
        [&](const Factor& factor) { return drawStepper(draw, pen, syntax::factorName(*factor.value), right, y, height, s); },
        [&](const Info& info) {
            const std::string text = fitted(pen, textOrDash(info.get()), room);
            pen.right(right, y, height, th().text, text);
            return pen.width(text);
        },
        [&](const Text& field) {
            const std::string text = fitted(pen, textOrDash(field.get()), room);
            pen.right(right, y, height, th().muted, text);
            return pen.width(text);
        },
        [&](const Action&) {
            // Done at once: the key that does it, as a key cap, lit on the focused row (a chevron opens a page).
            const std::string key = tr("Enter");
            const float capWidth = pen.width(key) + pen.size * 1.4f;
            keyCap(draw, pen, capBox(pen, right - capWidth, right, y, height), key, focused ? th().primary : th().well, focused ? th().primaryBorder : th().borderStrong,
                   focused ? th().primaryText : th().muted);
            return capWidth;
        },
        [&](const Link&) {
            icon(draw, "chevron", right - 10.0f * s, y + height / 2.0f, 18.0f * s, th().muted);
            return 20.0f * s;
        },
    }, row.kind);
}

// The Pausewand mark, in a box of `size` around (cx, cy): the pause sign, its right bar a wand with a spark at its tip.
void wandMark(ImDrawList& draw, float cx, float cy, float size, ImU32 bars, ImU32 spark)
{
    const float u = size / 10.0f; // the mark is drawn on a 20 x 20 grid centred on (cx, cy)
    const float barWidth = 2.6f * u, radius = 1.3f * u;
    draw.AddRectFilled({cx - 5.2f * u, cy - 4.0f * u}, {cx - 5.2f * u + barWidth, cy + 6.0f * u}, bars, radius);
    draw.AddRectFilled({cx + 0.6f * u, cy - 2.2f * u}, {cx + 0.6f * u + barWidth, cy + 6.0f * u}, bars, radius);
    // The spark: a four-point star above the right bar, and a small one beside it.
    const auto star = [&](float x, float y, float r) {
        const float w = r * 0.28f;
        const ImVec2 points[] = {{x, y - r}, {x + w, y - w}, {x + r, y}, {x + w, y + w}, {x, y + r}, {x - w, y + w}, {x - r, y}, {x - w, y - w}};
        fillStar(draw, {x, y}, points, spark);
    };
    star(cx + 1.9f * u, cy - 5.6f * u, 3.4f * u);
    star(cx + 6.2f * u, cy - 2.4f * u, 1.5f * u);
}

// The brand's mark at the header's left, in the theme's motif: the wand in a rounded frame, nested diamonds, a glowing
// ring, or a notched diamond. `left` is the header's left edge, (bx, mid) the mark's centre, `badge` its size.
void brandMark(ImDrawList& draw, float left, float bx, float mid, float badge, float s, ImTextureData* picture)
{
    if (const auto ref = themePicture(picture)) { // the theme's own mark (the game's icon), fitted in the badge's square
        const float aspect = aspectOf(*picture);
        const float w = aspect >= 1.0f ? badge : badge * aspect, h = aspect >= 1.0f ? badge / aspect : badge;
        draw.AddImage(*ref, {bx - w / 2.0f, mid - h / 2.0f}, {bx + w / 2.0f, mid + h / 2.0f});
        return;
    }
    switch (th().motif) {
    case Motif::Plain:
        card(draw, {left, mid - badge / 2.0f, left + badge, mid + badge / 2.0f}, 14.0f * s, kClear, th().focus, 2.0f * s);
        wandMark(draw, bx, mid, badge * 0.5f, th().text, th().accent);
        break;
    case Motif::Diamond:
        diamond(draw, bx, mid, 20.0f * s, th().accent, false, 2.0f * s);
        diamond(draw, bx, mid, 9.0f * s, th().accent, true);
        break;
    case Motif::Ring:
        glow(draw, bx - 16.0f * s, mid - 16.0f * s, bx + 16.0f * s, mid + 16.0f * s, 16.0f * s, s);
        draw.AddCircleFilled({bx, mid}, 16.0f * s, th().danger);
        draw.AddCircle({bx, mid}, 16.0f * s, th().accent, 0, 2.0f * s);
        break;
    case Motif::Notch:
        diamond(draw, bx, mid, 18.0f * s, th().titleTop ? *th().titleTop : th().focus, true);
        if (th().titleBottom)
            diamond(draw, bx, mid + 4.0f * s, 10.0f * s, *th().titleBottom, true);
        break;
    }
}

// The theme's logo in the middle of the header, at its own shape, as large as the band and the room between `left` (`gap`
// after it) and `right` allow.
void headerLogo(ImDrawList& draw, const Box& box, ImTextureData* picture, float left, float gap, float right)
{
    const auto ref = themePicture(picture);
    if (!ref)
        return;
    const float cx = (box.x0 + box.x1) / 2.0f, mid = (box.y0 + box.y1) / 2.0f;
    const float room = 2.0f * std::min(cx - left - gap, right - cx);
    const float aspect = aspectOf(*picture);
    float height = box.height() * 0.8f, width = height * aspect;
    if (width > room) {
        width = room;
        height = width / aspect;
    }
    if (width > 0.0f)
        draw.AddImage(*ref, {cx - width / 2.0f, mid - height / 2.0f}, {cx + width / 2.0f, mid + height / 2.0f});
}

void header(ImDrawList& draw, const Fonts& fonts, const Box& box, const Chrome& chrome, float s)
{
    const Pen brand{draw, fonts.display, 24.0f * s, true};
    const Pen tag{draw, fonts.regular, 11.0f * s};
    const Pen body{draw, fonts.regular, 15.0f * s};
    const Pen keyPen{draw, fonts.semibold, 13.0f * s};
    const float mid = (box.y0 + box.y1) / 2.0f;

    const float badge = 46.0f * s, bx = box.x0 + badge / 2.0f;
    brandMark(draw, box.x0, bx, mid, badge, s, chrome.themeBrand);

    float x = box.x0 + badge + 16.0f * s;
    if (th().titleTop) {
        brand.at(x, mid - 24.0f * s, th().title, "PAUSEWAND");
    } else {
        brand.at(x, mid - 24.0f * s, th().title, "PAUSE");
        brand.at(x + brand.width("PAUSE"), mid - 24.0f * s, th().accent, "WAND");
    }
    const std::string tagline = th().name.empty() ? tr("MODS FOR SOLO GAMES") : upperCase(tr(th().name.c_str()), language());
    tag.at(x, mid + 6.0f * s, th().muted, tagline);
    x += std::max(brand.width("PAUSEWAND"), tag.width(tagline)) + 28.0f * s;

    // The modules loaded; the game's name is in the status bar.
    const std::string modules = trf("Modules: {}", chrome.modules);
    const float chipHeight = 38.0f * s, chipWidth = body.width(modules) + 32.0f * s;
    card(draw, {x, mid - chipHeight / 2.0f, x + chipWidth, mid + chipHeight / 2.0f}, std::min(chipHeight / 2.0f, th().radiusChip * s * 2.0f),
         th().chip, th().border, 1.0f);
    body.left(x + 16.0f * s, mid - chipHeight / 2.0f, chipHeight, th().text, modules);
    x += chipWidth + 10.0f * s;

    // Closing: the key, as a reminder.
    const std::string closeHint = chrome.menuKey.empty() ? std::string(tr("Insert to close")) : trf("{} to close", chrome.menuKey);
    const float h = 42.0f * s;
    const float right = box.x1;
    headerLogo(draw, box, chrome.themeLogo, x, 14.0f * s, right - h - 14.0f * s - keyPen.width(closeHint) - 24.0f * s);
    const Box close{right - h, mid - h / 2.0f, right, mid + h / 2.0f};
    card(draw, close, th().radiusChip * s, kClear, th().borderStrong, 1.0f);
    spot(close, Spot::Close, 0);
    icon(draw, "close", right - h / 2.0f, mid, 16.0f * s, th().text);
    keyPen.right(right - h - 14.0f * s, mid - h / 2.0f, h, th().muted, closeHint);
}

// A section shown in the list or the rail: its place among the home page's rows, whether it is the one open, and whether
// the arrows are on it (at home only).
struct ShownSection {
    std::size_t index;
    const Row& row;
    bool open, focused;
};

// The sections that `height` holds, each `size` high and `gap` apart: more of them than that (a larger text size), and they
// scroll, the selected one kept in view (the one open, inside a page).
std::vector<ShownSection> shownSections(const Menu& menu, float height, float size, float gap)
{
    const Page& root = *menu.path().front();
    const bool atHome = menu.path().size() == 1;
    const Page* const open = atHome ? nullptr : menu.path()[1];
    const auto rows = root.rows();
    const std::size_t capacity = howMany(height, size, gap);
    std::vector<ShownSection> shown;
    for (std::size_t i = firstVisible(root.selected(), rows.size(), capacity); i < rows.size() && shown.size() < capacity; ++i) {
        const Link* link = std::get_if<Link>(&rows[i].kind);
        shown.push_back({i, rows[i], link && link->page.get() == open, atHome && i == root.selected()});
    }
    return shown;
}

// The sections: the rows of the home page. The one open is filled; at home, the selected one has the focus ring.
void sections(ImDrawList& draw, const Fonts& fonts, const Box& box, const Menu& menu, float s)
{
    card(draw, box, th().radiusCard * s, th().card, th().border, 1.0f);
    const Pen label{draw, fonts.regular, 17.0f * s};
    const float rowHeight = 46.0f * s, gap = 4.0f * s, pad = 10.0f * s;
    float y = box.y0 + pad;
    for (const auto& [i, row, isOpen, focused] : shownSections(menu, box.height() - pad * 2.0f, rowHeight, gap)) {
        const Box line{box.x0 + pad, y, box.x1 - pad, y + rowHeight};
        spot(line, Spot::Section, i);
        if (focused)
            focusedCard(draw, line, th().radiusChip * s, th().chip, 2.0f * s, s);
        else if (isOpen)
            card(draw, line, th().radiusChip * s, th().chip, th().borderStrong, 1.0f);
        const float cx = line.x0 + 26.0f * s, cy = y + rowHeight / 2.0f;
        draw.AddCircleFilled({cx, cy}, 15.0f * s, isOpen || focused ? th().borderStrong : th().chip);
        icon(draw, kindIcon(row), cx, cy, 16.0f * s, th().text);
        draw.PushClipRect({line.x0, line.y0}, {line.x1 - 30.0f * s, line.y1}, true);
        label.left(line.x0 + 52.0f * s, y, rowHeight, menu.unavailable(row.label) ? th().faint : th().text,
                   fitted(label, tr(row.label.c_str()), line.x1 - 30.0f * s - (line.x0 + 52.0f * s)));
        draw.PopClipRect();
        if (focused)
            icon(draw, "chevron", line.x1 - 18.0f * s, cy, 15.0f * s, th().text);
        y += rowHeight + gap;
    }
}

// A list page's card in `line`, for a row or a section's heading, in `fill`: the focused one lit.
void listCard(ImDrawList& draw, const Box& line, bool focused, float s, ImU32 fill = th().card)
{
    if (focused)
        focusedCard(draw, line, th().radiusCard * s, th().cardFocus, 3.0f * s, s);
    else
        card(draw, line, th().radiusCard * s, fill, th().border, 1.0f);
}

// The text being typed in a row, in a box at the right of its card, `room` wide at most (its end then); returns the width
// it takes.
float drawDraft(ImDrawList& draw, const Pen& value, const std::string& draft, float right, float y, float height, float s, float room)
{
    const float inside = 24.0f * s;
    const std::string typed = endFitted(value, draft + "|", room - inside);
    const float w = std::max(value.width(typed) + inside, 220.0f * s), h = 36.0f * s, top = y + (height - h) / 2.0f;
    card(draw, {right - w, top, right, top + h}, th().radiusChip * s, th().well, th().focus, 2.0f * s);
    value.left(right - w + 12.0f * s, top, h, th().text, typed);
    return w;
}

// One row of a list page in `line`: its card (lit when focused, a mark when pinned), its kind's icon, its value or the
// text being typed, its shortcut's key cap, its label and description, or why it is unavailable.
// `index`: the row's place on its page, for the click on its shortcut cap; none on the home page.
void rowCard(ImDrawList& draw, const Pen& label, const Pen& detail, const Pen& value, const Menu& menu, const Row& row,
             const Box& line, float cardHeight, bool focused, float s, std::optional<std::size_t> index)
{
    const float y = line.y0;
    listCard(draw, line, focused, s);
    if (row.pinned)
        draw.AddRectFilled({line.x0 + 5.0f * s, line.y0 + 14.0f * s}, {line.x0 + 8.0f * s, line.y1 - 14.0f * s}, th().accent, 2.0f * s);
    const Toggle* toggle = std::get_if<Toggle>(&row.kind);
    const bool lit = toggle && *toggle->value;
    const float ix = line.x0 + 12.0f * s, iy = y + (cardHeight - 40.0f * s) / 2.0f;
    draw.AddRectFilled({ix, iy}, {ix + 40.0f * s, iy + 40.0f * s}, lit ? th().chipOn : th().chip, th().radiusChip * s);
    icon(draw, kindIcon(row), ix + 20.0f * s, iy + 20.0f * s, 20.0f * s, lit ? th().chipOnText : th().text);

    // An unavailable switch shows no state: it does nothing whatever it says.
    constexpr float kValueShare = 0.6f; // a text's most of the card: its label and icon stay
    const float valueRoom = line.width() * kValueShare;
    float used = 0.0f;
    if (focused && menu.editing()) {
        used = drawDraft(draw, value, menu.draft(), line.x1 - 20.0f * s, y, cardHeight, s, valueRoom);
    } else if (!menu.unavailable(row.label) || std::holds_alternative<Link>(row.kind)) {
        const float right = line.x1 - 20.0f * s;
        used = drawValue(draw, value, row, right, y, cardHeight, s, focused, valueRoom);
        if (index && std::holds_alternative<Factor>(row.kind)) { // a click between its arrows types a number
            spot({right - used, line.y0, right - used + kStepperPad * s, line.y1}, Spot::StepBack, *index);
            spot({right - kStepperPad * s, line.y0, right, line.y1}, Spot::StepOn, *index);
        }
    }
    // Its shortcut, as a key cap left of the value: the key given; "Press a key..." while the player picks it; on the
    // focused row or the one under the pointer, "+ Shortcut" to give one. A click on the cap waits for the key, a right
    // click takes it away.
    const bool picking = focused && menu.binding();
    const bool hovered = g_pointer.x >= line.x0 && g_pointer.x < line.x1 && g_pointer.y >= line.y0 && g_pointer.y < line.y1;
    const bool offer = !row.shortcut && index && (focused || hovered) && menu.bindable(row);
    const std::string key = picking ? std::string(tr("Press a key...")) : !row.shortcut && offer ? std::string(tr("+ Shortcut")) : shortcutName(row.shortcut);
    if (!key.empty()) {
        const float capWidth = detail.width(key) + detail.size * 1.2f;
        const float right = line.x1 - 20.0f * s - used - (used > 0 ? 16.0f * s : 0.0f);
        const Box cap = capBox(detail, right - capWidth, right, y, cardHeight);
        const bool given = row.shortcut && !picking;
        keyCap(draw, detail, cap, key, picking ? th().warn : given ? th().well : kClear,
               picking ? th().warnText : given ? th().borderStrong : th().border, picking ? th().warnText : given ? th().text : th().muted);
        if (index)
            spot(cap, Spot::Shortcut, *index);
        used += capWidth + (used > 0 ? 16.0f * s : 0.0f);
    }
    const float textX = ix + 54.0f * s, textRoom = line.x1 - 40.0f * s - used - textX;
    draw.PushClipRect({textX, line.y0}, {line.x1 - 40.0f * s - used, line.y1}, true);
    const std::string* off = menu.unavailable(row.label);
    const std::string note = off ? tr(off->c_str()) : xm::shown(row.description);
    if (note.empty()) {
        label.left(textX, y, cardHeight, th().text, fitted(label, tr(row.label.c_str()), textRoom));
    } else {
        label.at(textX, y + cardHeight / 2.0f - label.size, off ? th().faint : th().text, fitted(label, tr(row.label.c_str()), textRoom));
        detail.at(textX, y + cardHeight / 2.0f + 3.0f * s, off ? th().warnText : th().muted, fitted(detail, note, textRoom));
    }
    draw.PopClipRect();
}

// The page's header card in `head`: its icon, its title and subtitle, and the section above the title when deeper than
// one page. `shown` is the page shown (null on the home page with nothing selected).
// `action`: at home, the section selected when it is no page (an action), shown by its icon and name, which a rail of
// icons does not show.
void pageHeader(ImDrawList& draw, const Fonts& fonts, const Box& head, float headHeight, const Menu& menu, const Page* shown,
                const Row* action, float s)
{
    card(draw, head, th().radiusCard * s, th().card, th().border, 1.0f);
    const float cx = head.x0 + 44.0f * s, cy = head.y0 + headHeight / 2.0f;
    draw.AddCircle({cx, cy}, 24.0f * s, th().focus, 0, 2.0f * s);
    icon(draw, shown && !shown->icon().empty() ? shown->icon() : action ? kindIcon(*action) : "chevron", cx, cy, 22.0f * s, th().text);
    const Pen title{draw, fonts.display, 26.0f * s, true};
    const Pen sub{draw, fonts.regular, 14.0f * s};
    const float tx = head.x0 + 84.0f * s;
    const float room = head.x1 - tx - 24.0f * s;
    if (shown) {
        const float lines = (menu.path().size() > 2 ? 1.0f : 0.0f) + (shown->subtitle().empty() ? 0.0f : 1.0f);
        float ty = cy - (title.size + lines * 19.0f * s) / 2.0f;
        if (menu.path().size() > 2) {
            sub.at(tx, ty, th().muted, fitted(sub, tr(menu.path()[1]->title().c_str()), room));
            ty += 19.0f * s;
        }
        title.at(tx, ty, th().title, fitted(title, tr(shown->title().c_str()), room));
        if (!shown->subtitle().empty())
            sub.at(tx, ty + title.size + 2.0f * s, th().muted, fitted(sub, xm::shown(shown->subtitle()).c_str(), room));
    } else if (action) {
        title.at(tx, cy - title.size / 2.0f, th().title, fitted(title, tr(action->label.c_str()), room));
    }
}

// How many of `section`'s switches are on.
int switchesOn(const Page& page, const Section& section)
{
    int on = 0;
    for (const std::size_t row : section.rows)
        if (const Toggle* toggle = std::get_if<Toggle>(&page.rows()[row].kind); toggle && *toggle->value)
            ++on;
    return on;
}

// The theme's section.marker centered on (cx, cy), in `color`.
void sectionMarker(ImDrawList& draw, float cx, float cy, ImU32 color, float s)
{
    // At 1080 lines: a marker's half size, a bar's half width and half height, a ring's line.
    constexpr float kMarkerHalf = 5.0f, kBarHalfWidth = 2.0f, kBarHalfHeight = 11.0f, kRingStroke = 2.0f;
    const float r = kMarkerHalf * s;
    switch (th().sectionMarker) {
    case SectionMarker::None:
        break;
    case SectionMarker::Bar:
        draw.AddRectFilled({cx - kBarHalfWidth * s, cy - kBarHalfHeight * s}, {cx + kBarHalfWidth * s, cy + kBarHalfHeight * s}, color);
        break;
    case SectionMarker::Diamond:
        diamond(draw, cx, cy, r * std::numbers::sqrt2_v<float>, color, true); // the square's area, turned
        break;
    case SectionMarker::Ring:
        draw.AddCircle({cx, cy}, r, color, 0, kRingStroke * s);
        break;
    case SectionMarker::Square:
        draw.AddRectFilled({cx - r, cy - r}, {cx + r, cy + r}, color);
        break;
    }
}

// A section's heading in `line`: a chevron (down when open), the theme's marker, its title in the display font, how many
// rows it holds ("· 8"), how many of its switches are on, at the right; drawn as the theme's section.style says. Never
// bare text over the backdrop (a bright one made it unreadable): the title and the count sit on section.fill (tab: the
// count on a cell of the card's color), whose contrast tools/contrast.py checks. Focused: the row's focus mark over it.
void sectionHeading(ImDrawList& draw, const Fonts& fonts, const Page& page, const Section& section, const Box& line, bool focused,
                    float s)
{
    // At 1080 lines: the chevron's column, the marker's, the margin at the right, between the title and its count, the
    // rules' weight, between the count and the rule, a tab's top below the line's, its count cell's padding and inset,
    // before the "N on" pill.
    constexpr float kChevronRoom = 44.0f, kMarkerRoom = 22.0f, kRightPad = 20.0f, kCountGap = 10.0f, kRuleWeight = 2.0f;
    constexpr float kRuleGap = 16.0f, kTabTop = 8.0f, kCellPad = 8.0f, kCellInset = 6.0f, kPillGap = 12.0f;
    constexpr float kBandSolid = 0.5f; // least share of a band's width at its full color, the rest fading out
    constexpr int kBandFadeTo = 40;    // a band's alpha at its right end, of 255 at its left
    const SectionStyle style = th().sectionStyle;
    const bool plate = style == SectionStyle::Plate, tab = style == SectionStyle::Tab || plate; // a plate: a tab line-wide
    const bool marked = th().sectionMarker != SectionMarker::None;
    const ImU32 fill = th().sectionFill.value_or(th().card), ink = th().sectionText.value_or(th().title);
    const ImU32 accent = th().sectionAccent.value_or(th().accent), countInk = th().sectionCount.value_or(th().muted);

    // What is written, measured first: a tab is as wide as it.
    const int on = switchesOn(page, section);
    const Pen pillPen{draw, fonts.bold, 12.0f * s};
    const std::string onText = on > 0 ? trf("{} on", on) : "";
    float right = line.x1 - kRightPad * s;
    if (on > 0)
        right -= pillWidth(pillPen, onText) + kPillGap * s;
    const float pillX = right + kPillGap * s; // the "N on" pill's left
    const Pen title{draw, fonts.display, 20.0f * s, true, !th().sectionText};
    const Pen count{draw, fonts.regular, 15.0f * s};
    const std::string number = std::format("\xC2\xB7 {}", section.rows.size());
    const float lead = tab && marked ? kMarkerRoom * s : 0.0f;  // a tab's marker stands before it, off its fill
    const float tx = line.x0 + lead + kChevronRoom * s + (marked && !tab ? kMarkerRoom * s : 0.0f);
    const float cellPad = tab ? kCellPad * s : 0.0f, cellInset = tab ? kCellInset * s : 0.0f; // a tab's count cell
    const float room = right - tx - count.width(number) - kCountGap * s - 2.0f * cellPad - cellInset;
    const std::string name = fitted(title, tr(section.title.c_str()), room);
    const float countX = tx + title.width(name) + kCountGap * s + cellPad, countEnd = countX + count.width(number) + cellPad;
    const float top = tab ? line.y0 + kTabTop * s : line.y0, mid = (top + line.y1) / 2.0f;

    if (focused && style != SectionStyle::Card) // the focused card's color under what the style leaves open
        draw.AddRectFilled({line.x0, line.y0}, {line.x1, line.y1}, th().cardFocus, th().radiusCard * s);
    switch (style) {
    case SectionStyle::Card:
        listCard(draw, line, focused, s, fill);
        break;
    case SectionStyle::Band: {
        // Solid at least under the title and its count: their contrast is checked on the full fill (contrast.py).
        const float solid = std::min(line.x1, std::max(line.x0 + line.width() * kBandSolid, countEnd + kCountGap * s));
        draw.AddRectFilled({line.x0, line.y0}, {solid, line.y1}, fill);
        const ImU32 faded = withAlpha(fill, static_cast<int>(fill >> 24) * kBandFadeTo / 255);
        draw.AddRectFilledMultiColor({solid, line.y0}, {line.x1, line.y1}, fill, faded, faded, fill);
        break;
    }
    case SectionStyle::Rule:
        draw.AddRectFilled({line.x0, line.y0}, {line.x1, line.y1}, fill, th().radiusCard * s);
        if (right > countEnd + kRuleGap * s)
            draw.AddRectFilled({countEnd + kRuleGap * s, mid - kRuleWeight * s / 2.0f}, {right, mid + kRuleWeight * s / 2.0f}, accent);
        break;
    case SectionStyle::Tab:
    case SectionStyle::Plate: {
        const Box label{line.x0 + lead, top, plate ? line.x1 : countEnd + cellInset, line.y1};
        if (!plate)
            draw.AddRectFilled({label.x1, line.y1 - kRuleWeight * s}, {line.x1, line.y1}, accent);
        shape(draw, label, th().radiusCard * s, fill, fill, 1.0f, s);
        const ImU32 cell = withAlpha(th().card, 255); // opaque: the count's contrast is the card color's, whatever the fill
        card(draw, {countX - cellPad, top + cellInset, countEnd, line.y1 - cellInset}, th().radiusChip * s, cell, cell, 1.0f);
        if (plate && on > 0) // the "N on" pill on the plate: on its own cell too, whatever the fill
            card(draw, {pillX - cellPad, top + cellInset, pillX + pillWidth(pillPen, onText) + cellPad, line.y1 - cellInset},
                 th().radiusChip * s, cell, cell, 1.0f);
        break;
    }
    }
    if (focused && style != SectionStyle::Card) // the row's focus mark over the heading's own look
        focusedCard(draw, line, th().radiusCard * s, kClear, 3.0f * s, s);

    const ImU32 chevron = tab ? ink : th().sectionAccent ? accent : focused ? th().text : th().muted;
    icon(draw, page.open(section.title) ? "chevron-down" : "chevron", line.x0 + lead + kChevronRoom * s / 2.0f, mid, 16.0f * s, chevron);
    if (marked)
        sectionMarker(draw, tab ? line.x0 + lead / 2.0f : tx - kMarkerRoom * s / 2.0f, mid, th().sectionMarkerColor.value_or(accent), s);
    title.left(tx, top, line.y1 - top, ink, name);
    count.left(countX, top, line.y1 - top, countInk, number);
    if (on > 0)
        pill(draw, pillPen, pillX, mid - pillPen.size, onText, th().chipOn, th().chipOnBorder, th().chipOnText);
}

// The page in the middle: its header, then one card per row. At home, a preview of the selected section.
void page(ImDrawList& draw, const Fonts& fonts, const Box& box, const Menu& menu, float s)
{
    const bool atHome = menu.path().size() == 1;
    const Page* shown = &menu.current();
    const Row* action = nullptr; // at home, the section selected when it is no page
    if (atHome) {
        const auto rows = shown->rows();
        const Row* selected = rows.empty() ? nullptr : &rows[shown->selected()];
        const Link* link = selected ? std::get_if<Link>(&selected->kind) : nullptr;
        shown = link ? link->page.get() : nullptr;
        action = link ? nullptr : selected;
    }

    const float headHeight = 72.0f * s;
    const Box head{box.x0, box.y0, box.x1, box.y0 + headHeight};
    pageHeader(draw, fonts, head, headHeight, menu, shown, action, s);

    const Box list{box.x0, head.y1 + 10.0f * s, box.x1, box.y1};
    const Pen label{draw, fonts.regular, 18.0f * s};
    const Pen detail{draw, fonts.regular, 13.0f * s};
    const Pen value{draw, fonts.regular, 16.0f * s};
    if (!shown || shown->rows().empty()) {
        const std::string note = !shown ? "" : atHome ? tr("Opens with Enter") : tr("Nothing here yet");
        detail.center(list.x0, list.x1, list.y0, 60.0f * s, th().muted, note);
        return;
    }
    // What the list shows: the rows, or the sections' headings and the rows of the open ones; a heading takes a row's room.
    const auto rows = shown->rows();
    const auto sections = shown->sections();
    const auto lines = shown->lines(sections);
    const float gap = 6.0f * s;
    float cardHeight = 58.0f * s;
    const std::size_t capacity = howMany(list.height(), cardHeight, gap);
    if (lines.size() > capacity) // a page longer than the list: its cards a little taller, down to the list's bottom
        cardHeight = (list.height() + gap) / static_cast<float>(capacity) - gap;
    const std::size_t focus = shown->focus(sections, lines);
    const std::size_t first = firstVisible(focus, lines.size(), capacity);
    float y = list.y0;
    for (std::size_t i = first; i < std::min(lines.size(), first + capacity); ++i) {
        const bool focused = !atHome && i == focus;
        const Box line{list.x0, y, list.x1, y + cardHeight};
        y += cardHeight + gap;
        if (lines[i].row == kHeading) {
            if (!atHome)
                spot(line, Spot::Heading, lines[i].section);
            sectionHeading(draw, fonts, *shown, sections[lines[i].section], line, focused, s);
            continue;
        }
        const std::size_t index = lines[i].row;
        if (!atHome)
            spot(line, Spot::Row, index);
        rowCard(draw, label, detail, value, menu, rows[index], line, cardHeight, focused, s, atHome ? std::nullopt : std::optional(index));
    }
    if (lines.size() > capacity)
        scrollBar(draw, list.x1, list.y0, list.height() - gap, first, capacity, lines.size(), s);
}

// The detail's picture across the top of `detailBox`, fading into the card: the theme's, at its own shape; else a module's
// game texture, taken as 16:9 (shortcut: loading screens are; ask the backend for its size if a game gives another
// shape). Returns where the name goes: over the picture's lower part, or the box's top without one.
float detailArt(ImDrawList& draw, const Box& detailBox, float artHeight, float pad, float s)
{
    ImTextureRef art;
    float aspect = 16.0f / 9.0f;
    if (g_themeArtwork && g_themeArtwork->Width > 0 && g_themeArtwork->Height > 0) {
        art._TexData = g_themeArtwork;
        aspect = aspectOf(*g_themeArtwork);
    } else if (const unsigned long long id = g_artwork && g_picture && *g_picture ? (*g_picture)(g_artwork, false) : 0) {
        art._TexID = static_cast<ImTextureID>(id);
    }
    if (!art._TexData && art._TexID == ImTextureID_Invalid)
        return detailBox.y0;
    const float width = detailBox.width() - 2.0f, height = std::min(artHeight, width * 0.75f);
    const float x0 = detailBox.x0 + 1.0f, y0 = detailBox.y0 + 1.0f;
    // Cover: the middle of the picture, cropped on the sides or at the top and bottom, whichever overflows.
    const float wide = std::min(1.0f, (width / height) / aspect), tall = std::min(1.0f, aspect / (width / height));
    draw.AddImageRounded(art, {x0, y0}, {x0 + width, y0 + height}, {0.5f - wide / 2.0f, 0.5f - tall / 2.0f},
                         {0.5f + wide / 2.0f, 0.5f + tall / 2.0f}, IM_COL32_WHITE, th().radiusCard * s, ImDrawFlags_RoundCornersTop);
    // Into the color the card shows under it, opaque: the card's over the panel's (a theme's card may be almost
    // clear, and the picture would then stop short of it).
    const ImU32 ground = ImAlphaBlendColors(th().panel | IM_COL32_A_MASK, th().card), clear = ground & ~IM_COL32_A_MASK;
    draw.AddRectFilledMultiColor({x0, y0 + height * 0.45f}, {x0 + width, y0 + height}, clear, clear, ground, ground);
    return y0 + height - 56.0f * s - pad;
}

// The detail's head under its picture: `glyph` on a chip, then `title` and `kind` beside it. Returns where what
// follows starts, left of the chip.
float detailHead(ImDrawList& draw, const Pen& name, const Pen& small, const Box& detailBox, float artHeight, float pad,
                 const std::string& glyph, const char* title, const std::string& kind, float s)
{
    const float ix = detailBox.x0 + pad, iy = detailArt(draw, detailBox, artHeight, pad, s) + pad;
    draw.AddRectFilled({ix, iy}, {ix + 48.0f * s, iy + 48.0f * s}, th().chipOn, th().radiusChip * s);
    icon(draw, glyph, ix + 24.0f * s, iy + 24.0f * s, 22.0f * s, th().chipOnText);
    draw.PushClipRect({detailBox.x0, detailBox.y0}, {detailBox.x1 - pad, detailBox.y1}, true);
    name.at(ix + 62.0f * s, iy + 3.0f * s, th().text, fitted(name, title, detailBox.x1 - pad - (ix + 62.0f * s)));
    draw.PopClipRect();
    small.at(ix + 62.0f * s, iy + 9.0f * s + name.size, th().muted, kind); // under the name, at the theme's text scale too
    return iy + 62.0f * s;
}

// The detail's last line at `y`: a rule, then `how` it is used. Returns where the detail ends.
float detailFoot(ImDrawList& draw, const Pen& small, const Box& detailBox, float pad, float y, const std::string& how, float s)
{
    const float ix = detailBox.x0 + pad;
    draw.AddLine({ix, y}, {detailBox.x1 - pad, y}, th().border, 1.0f);
    small.left(ix, y + 2.0f * s, 34.0f * s, th().muted, how);
    return y + 36.0f * s;
}

// A row's state, as its detail says it: a value, or what it is.
std::string stateText(const Row& row)
{
    return std::visit(Overloaded{
        [](const Toggle& toggle) { return std::string(*toggle.value ? "ON" : "OFF"); },
        [](const Slider& slider) { return sliderText(slider); },
        [](const Choice& choice) { return choiceText(choice); },
        [](const Factor& factor) { return syntax::factorName(*factor.value); },
        [](const Action&) { return std::string("ACTION"); },
        [](const Text& field) { return textOrDash(field.get()); },
        [](const Info& info) { return textOrDash(info.get()); },
        [](const Link&) { return std::string("PAGE"); },
    }, row.kind);
}

// The selected row's detail from the top of `detailBox`: its icon, name and kind, its state, what it does, its shortcut
// and pin, and how to use it. Returns where it ends: the card is as tall as that. `artHeight`: the picture's at most.
float rowDetail(ImDrawList& draw, const Pen& name, const Pen& small, const Pen& body, const Pen& pillPen, const Box& detailBox,
                const Menu& menu, const Row& row, float artHeight, float s)
{
    const float pad = 18.0f * s, ix = detailBox.x0 + pad;
    float y = detailHead(draw, name, small, detailBox, artHeight, pad, kindIcon(row), tr(row.label.c_str()), tr(kindOf(row).name), s);
    if (menu.unavailable(row.label) && !std::holds_alternative<Link>(row.kind))
        pill(draw, pillPen, ix, y, tr("Not available"), th().warn, th().border, th().warnText);
    else if (const Toggle* toggle = std::get_if<Toggle>(&row.kind); toggle && *toggle->value)
        pill(draw, pillPen, ix, y, "ON", th().onFill, th().onBorder, th().onText);
    else
        pill(draw, pillPen, ix, y, fitted(pillPen, tr(stateText(row).c_str()), detailBox.x1 - pad - ix - pillWidth(pillPen, "")), th().well, th().borderStrong, toggle ? th().muted : th().text);
    y += 36.0f * s;
    const auto say = [&](ImU32 color, const std::string& text) { y += body.paragraph(ix, y, detailBox.width() - pad * 2.0f, color, text) + 12.0f * s; };
    const std::string* off = menu.unavailable(row.label);
    if (off)
        say(th().warnText, tr(off->c_str()));
    else if (!row.description.empty())
        say(th().text, xm::shown(row.description).c_str());
    if (const auto bounds = off ? std::nullopt : typedBounds(row)) {
        if (const auto& [least, most] = *bounds; menu.editing())
            say(th().warnText, trf("Type a number from {} to {}. Enter keeps it, Esc gives up, Backspace erases.", least, most));
        else
            say(th().muted, trf("Enter: your own number, from {} to {}", least, most));
    } else if (menu.editing()) {
        say(th().warnText, tr("Type the text. Enter keeps it, Esc gives up, Backspace erases."));
    }
    if (menu.binding())
        say(th().warnText, tr("Press the shortcut key, with Ctrl, Shift or Alt if wanted. Esc cancels, Delete removes it."));
    else if (const std::string key = shortcutName(row.shortcut); !key.empty())
        say(th().muted, trf("Shortcut: {}, menu closed", key));
    else if (menu.bindable(row))
        say(th().faint, tr("K, or a click on + Shortcut: a key for it, menu closed"));
    if (row.pinned)
        say(th().muted, tr("Pinned: shown over the game, menu closed"));
    else if (!std::holds_alternative<Link>(row.kind) && menu.pinned().size() >= kMaxPinned)
        say(th().faint, trf("Pinned options: {} at most", kMaxPinned));
    const char* const how = off && !std::holds_alternative<Link>(row.kind) ? "Not available" : kindOf(row).use;
    return detailFoot(draw, small, detailBox, pad, y, tr(how), s);
}

// A focused section heading's detail, as a row's: the picture, its title and kind, how many options it holds and how many
// are on, what they are, and how to open or close it. Returns where it ends.
float sectionDetail(ImDrawList& draw, const Pen& name, const Pen& small, const Pen& body, const Pen& pillPen, const Box& detailBox,
                    const Page& page, const Section& section, float artHeight, float s)
{
    const float pad = 18.0f * s, ix = detailBox.x0 + pad;
    const bool open = page.open(section.title);
    float y = detailHead(draw, name, small, detailBox, artHeight, pad, open ? "chevron-down" : "chevron", tr(section.title.c_str()),
                         tr("Section"), s);
    const int on = switchesOn(page, section);
    std::string names;
    for (const std::size_t row : section.rows)
        names += (names.empty() ? "" : ", ") + std::string(tr(page.rows()[row].label.c_str()));
    const std::string count = section.rows.size() == 1 ? std::string(tr("1 option")) : trf("{} options", section.rows.size());
    pill(draw, pillPen, ix, y, count, th().well, th().borderStrong, th().text);
    if (on > 0)
        pill(draw, pillPen, ix + pillWidth(pillPen, count) + 8.0f * s, y, trf("{} on", on), th().chipOn, th().chipOnBorder, th().chipOnText);
    y += 36.0f * s;
    y += body.paragraph(ix, y, detailBox.width() - pad * 2.0f, th().text, names.c_str()) + 12.0f * s;
    return detailFoot(draw, small, detailBox, pad, y, tr(open ? "Enter or left closes it." : "Enter or right opens it."), s);
}

// A list page's controls: the keys and what they do.
constexpr std::array<std::array<const char*, 4>, 3> kListHints{{
    {"Enter", "Select", "Esc", "Back"}, {"Up / Down", "Move", "Left / Right", "Adjust"}, {"K", "Shortcut", "P", "Pin"}}};

// What keyHint takes for one hint with that pen, its trailing gap included.
float hintWidth(const Pen& pen, const char* keyText, const char* what)
{
    return pen.width(tr(keyText)) + pen.size * kHintPad * 3.0f + pen.width(tr(what)) + pen.size * kHintGap;
}

// The list controls' hints laid out in a card that wide: the widest of each column, and whether both columns fit side
// by side (else one hint per line: a narrow side at a larger text size).
struct HintColumns {
    float first = 0.0f, second = 0.0f;
    bool two = true;
};
// Inside the controls' card, at the menu's own size: its side padding, where the first hint starts, a line of hints.
constexpr float kControlsPad = 18.0f, kHintsTop = 34.0f, kHintLine = 29.0f;

// The controls' card and its heading, `top` menu pixels down.
void controlsCard(ImDrawList& draw, const Pen& heading, const Box& controls, float top, float s)
{
    card(draw, controls, th().radiusCard * s, th().card, th().border, 1.0f);
    heading.at(controls.x0 + kControlsPad * s, controls.y0 + top * s, th().text, tr("CONTROLS"));
}

HintColumns hintColumns(const Pen& pen, float width, float s)
{
    HintColumns columns;
    for (const auto& hint : kListHints) {
        columns.first = std::max(columns.first, hintWidth(pen, hint[0], hint[1]));
        columns.second = std::max(columns.second, hintWidth(pen, hint[2], hint[3]));
    }
    columns.two = columns.first + columns.second <= width - kControlsPad * 2.0f * s;
    return columns;
}

// The controls' height in a panel that wide: taller when the hints go one per line.
float listControlsHeight(ImDrawList& draw, const Fonts& fonts, float width, float s)
{
    const bool two = hintColumns(Pen{draw, fonts.regular, 13.0f * s}, width, s).two;
    const float lines = static_cast<float>(kListHints.size() * (two ? 1 : 2));
    return (kHintsTop + kHintLine * lines + (two ? 5.0f : 8.0f)) * s;
}

void listControls(ImDrawList& draw, const Fonts& fonts, const Box& controls, float s)
{
    const float pad = kControlsPad * s;
    controlsCard(draw, Pen{draw, fonts.semibold, 14.0f * s}, controls, 12.0f, s);
    const Pen key{draw, fonts.regular, 13.0f * s};
    const auto [first, second, two] = hintColumns(key, controls.width(), s);
    // The second column at the middle, or nearer when the second would not fit after it, never over the first.
    const float column = std::max(controls.x0 + pad + first, std::min(controls.x0 + controls.width() / 2.0f, controls.x1 - pad - second));
    float y = controls.y0 + kHintsTop * s;
    for (const auto& hint : kListHints) {
        keyHint(draw, key, controls.x0 + pad, y, 28.0f * s, hint[0], hint[1]);
        if (two) {
            keyHint(draw, key, column, y, 28.0f * s, hint[2], hint[3]);
        } else {
            y += kHintLine * s;
            keyHint(draw, key, controls.x0 + pad, y, 28.0f * s, hint[2], hint[3]);
        }
        y += kHintLine * s;
    }
}

// The latest banners in `activity`, the newest brightest.
void activityPanel(ImDrawList& draw, const Pen& heading, const Pen& small, const Pen& body, const Box& activity, const Chrome& chrome,
                   float s)
{
    const float pad = 18.0f * s;
    card(draw, activity, th().radiusCard * s, th().card, th().border, 1.0f);
    heading.at(activity.x0 + pad, activity.y0 + 16.0f * s, th().text, tr("ACTIVITY"));
    float y = activity.y0 + 48.0f * s;
    if (chrome.activity.empty())
        small.at(activity.x0 + pad, y, th().faint, tr("Nothing yet"));
    for (std::size_t i = 0; i < chrome.activity.size() && y + 24.0f * s < activity.y1; ++i) {
        const ImU32 color = i == 0 ? th().text : i < 3 ? th().muted : th().faint;
        draw.AddCircleFilled({activity.x0 + pad + 3.0f * s, y + body.size / 2.0f + 1.0f * s}, 3.0f * s, color);
        draw.PushClipRect({activity.x0, y}, {activity.x1 - pad, y + 26.0f * s}, true);
        body.at(activity.x0 + pad + 16.0f * s, y, color, fitted(body, chrome.activity[i], activity.x1 - pad - (activity.x0 + pad + 16.0f * s)));
        draw.PopClipRect();
        y += 28.0f * s;
    }
}

// The right column: the selected row's detail, recent activity, the controls.
void side(ImDrawList& draw, const Fonts& fonts, const Box& box, const Menu& menu, const Chrome& chrome, float s)
{
    const Page& current = menu.current();
    const auto rows = current.rows();
    // A section's heading focused: no row's detail.
    const Row* row = rows.empty() || current.headingFocused() ? nullptr : &rows[current.selected()];
    const Pen name{draw, fonts.semibold, 20.0f * s};
    const Pen small{draw, fonts.regular, 13.0f * s};
    const Pen body{draw, fonts.regular, 15.0f * s};
    const Pen heading{draw, fonts.semibold, 14.0f * s};
    const Pen pillPen{draw, fonts.bold, 12.0f * s};

    // Controls, at the bottom.
    const float controlsHeight = listControlsHeight(draw, fonts, box.width(), s);
    const Box controls{box.x0, box.y1 - controlsHeight, box.x1, box.y1};
    listControls(draw, fonts, controls, s);

    // Detail, at the top, as tall as what it says (its card drawn under it once that is known), at most down to a
    // little room for the activity.
    const Box room{box.x0, box.y0, box.x1, controls.y0 - 12.0f * s - 110.0f * s};
    float detailBottom = box.y0 + 120.0f * s;
    const auto sections = current.sections();
    const auto lines = current.lines(sections);
    const Section* section = nullptr; // the focused heading's
    if (const std::size_t focus = current.focus(sections, lines); current.headingFocused() && focus < lines.size() &&
                                                                  lines[focus].row == kHeading)
        section = &sections[lines[focus].section];
    if (row || section) {
        draw.ChannelsSplit(2);
        draw.ChannelsSetCurrent(1);
        draw.PushClipRect({room.x0, room.y0}, {room.x1, room.y1}, true);
        const float art = box.height() * 0.19f;
        const float end = row ? rowDetail(draw, name, small, body, pillPen, room, menu, *row, art, s)
                              : sectionDetail(draw, name, small, body, pillPen, room, current, *section, art, s);
        detailBottom = std::clamp(end, detailBottom, room.y1);
        draw.PopClipRect();
        draw.ChannelsSetCurrent(0);
    }
    card(draw, {box.x0, box.y0, box.x1, detailBottom}, th().radiusCard * s, th().card, th().border, 1.0f);
    if (row || section)
        draw.ChannelsMerge();

    // Activity, between them: the latest banners.
    const Box activity{box.x0, detailBottom + 12.0f * s, box.x1, controls.y0 - 12.0f * s};
    activityPanel(draw, heading, small, body, activity, chrome, s);
}

void footer(ImDrawList& draw, const Fonts& fonts, const Box& box, const Chrome& chrome, float s)
{
    const Pen body{draw, fonts.regular, 15.0f * s};
    const Pen strong{draw, fonts.semibold, 15.0f * s};
    const float mid = (box.y0 + box.y1) / 2.0f;
    float x = box.x0;
    draw.AddCircleFilled({x + 5.0f * s, mid}, 5.0f * s, th().on);
    x += 18.0f * s;
    body.left(x, box.y0, box.height(), th().muted, tr("Game detected:"));
    x += body.width(tr("Game detected:")) + 8.0f * s;
    const std::string game = chrome.game.empty() ? tr("unknown") : chrome.game;
    strong.left(x, box.y0, box.height(), th().text, game);
    x += strong.width(game) + 28.0f * s;
    body.left(x, box.y0, box.height(), th().muted, tr("Menu:"));
    strong.left(x + body.width(tr("Menu:")) + 8.0f * s, box.y0, box.height(), th().onText, tr("active"));
    x += body.width(tr("Menu:")) + 8.0f * s + strong.width(tr("active")) + 40.0f * s;
    // The versions at the far right.
    std::string versions = chrome.menuVersion.empty() ? std::string() : "Pausewand " + chrome.menuVersion;
    const auto addVersion = [&](const char* format, const std::string& version) {
        if (!version.empty())
            versions += (versions.empty() ? "" : "   \xC2\xB7   ") + trf(format, version);
    };
    addVersion("Game {}", chrome.gameVersion);
    addVersion("Support {}", chrome.supportVersion);
    const Pen small{draw, fonts.regular, 13.0f * s};
    small.right(box.x1, box.y0, box.height(), th().muted, versions);
    // The key that opens the menu is said in the header: not again here.
    const float hint = box.x1 - (versions.empty() ? 0.0f : small.width(versions) + 32.0f * s);
    // The banner of now, between the two: the menu's own place, over nothing it would hide.
    if (!chrome.notice.empty() && hint - x > 120.0f * s) {
        const float height = 38.0f * s, width = std::min(hint - 24.0f * s - x, strong.width(chrome.notice) + 56.0f * s);
        const float x0 = x + (hint - 24.0f * s - x - width) / 2.0f, y0 = mid - height / 2.0f;
        card(draw, {x0, y0, x0 + width, y0 + height}, height / 2.0f, th().cardFocus, th().focus, 1.5f * s);
        draw.AddCircleFilled({x0 + 20.0f * s, mid}, 5.0f * s, th().on);
        draw.PushClipRect({x0, y0}, {x0 + width - 16.0f * s, y0 + height}, true);
        strong.left(x0 + 34.0f * s, y0, height, th().text, fitted(strong, chrome.notice, width - 16.0f * s - 34.0f * s));
        draw.PopClipRect();
    }
}

// ---- Item grids.

constexpr float kRailWidth = 76.0f; // the sections as a rail of icons, at the menu's own size

// A side panel `width` wide at the menu's own text size, at most the share of the frame it takes there: a larger text
// size leaves the page in the middle its room.
float keptShare(float width, const Frame& frame)
{
    constexpr float kFrameWidth = (kDesignHeight - kFrameMargin * 2.0f) * kFrameAspect; // at the menu's own size
    return std::min(width * frame.scale, width * frame.width / kFrameWidth);
}

// The sections as icons, for grid and drawing pages.
void rail(ImDrawList& draw, const Box& box, const Menu& menu, float s)
{
    card(draw, box, th().radiusCard * s, th().card, th().border, 1.0f);
    const float side = 54.0f * s, gap = 10.0f * s;
    float y = box.y0 + 12.0f * s;
    for (const auto& [index, row, isOpen, focused] : shownSections(menu, box.height() - 24.0f * s, side, gap)) {
        const float x = (box.x0 + box.x1 - side) / 2.0f;
        spot({x, y, x + side, y + side}, Spot::Section, index);
        if (isOpen || focused)
            card(draw, {x, y, x + side, y + side}, th().radiusChip * s, th().chip, th().focus, (focused ? 3.0f : 2.0f) * s);
        icon(draw, kindIcon(row), x + side / 2.0f, y + side / 2.0f, 24.0f * s, isOpen || focused ? th().text : th().muted);
        y += side + gap;
    }
}

// What draws an image a module gave: its own picture's texture, else the game texture's id (`tile`: as small as a tile
// shows it); false when neither is there.
bool textureOf(const void* image, ImTextureRef& ref, bool tile)
{
    ImTextureData* own = image ? modulePictureTexture(image) : nullptr;
    const bool game = image && !isModulePicture(image); // a module's picture is never a game texture
    const unsigned long long id = game && g_picture && *g_picture ? (*g_picture)(const_cast<void*>(image), tile) : 0;
    if (!id && !own)
        return false;
    ref = ImTextureRef(static_cast<ImTextureID>(id));
    if (own)
        ref._TexData = own;
    return true;
}

// A picture (a module's own, or a game texture as tiles have them) stretched over a box, its part u0,v0-u1,v1, tinted.
// False when it cannot be drawn now (unknown, no texture yet). Only while drawMenu draws (a drawing page's draw).
bool drawPictureIn(ImDrawList& draw, const void* image, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                   float v1, unsigned int tint)
{
    ImTextureRef ref;
    if (!textureOf(image, ref, false))
        return false;
    draw.AddImage(ref, {x0, y0}, {x1, y1}, {u0, v0}, {u1, v1}, tint);
    return true;
}

// A tile's picture, until games give theirs: its title's initial on a color of its group.
void picture(ImDrawList& draw, const Pen& pen, const Box& box, const Tile& tile, float radius)
{
    static constexpr ImU32 colors[] = {IM_COL32(255, 138, 122, 255), IM_COL32(106, 168, 255, 255), IM_COL32(196, 155, 255, 255),
                                       IM_COL32(226, 161, 59, 255),  IM_COL32(143, 209, 143, 255), IM_COL32(201, 162, 122, 255)};
    // A picture the module made from its own pixels, else the game's own texture.
    ImTextureRef ref;
    const bool shown = textureOf(tile.image, ref, true);
    draw.AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, shown && (th().tilePicture >> 24) ? th().tilePicture : th().well, radius);
    // The picture, as large as a square in the box allows: a module's own in its proportions (a game's texture tells none).
    if (shown) {
        const float side = std::min(box.width(), box.height()) - 8.0f;
        const ImVec2 own = ref._TexData ? ImVec2(static_cast<float>(ref._TexData->Width), static_cast<float>(ref._TexData->Height)) : ImVec2(1.0f, 1.0f);
        const float scale = side / std::max({own.x, own.y, 1.0f});
        const float width = own.x * scale, height = own.y * scale;
        const float x = (box.x0 + box.x1 - width) / 2.0f, y = (box.y0 + box.y1 - height) / 2.0f;
        draw.AddImage(ref, {x, y}, {x + width, y + height});
        return;
    }
    const ImU32 color = colors[std::hash<std::string>{}(tile.group) % std::size(colors)];
    const float cx = (box.x0 + box.x1) / 2.0f, cy = (box.y0 + box.y1) / 2.0f;
    const float r = std::min(box.width(), box.height()) * 0.3f;
    draw.AddCircle({cx, cy}, r, color, 0, std::max(1.5f, r / 14.0f));
    pen.center(box.x0, box.x1, cy - pen.size / 2.0f, pen.size, color, initialOf(tile.title));
}

// A turning arc: something is loading.
void spinner(ImDrawList& draw, float cx, float cy, float radius, ImU32 color, float thickness)
{
    const float turn = static_cast<float>(ImGui::GetTime()) * 5.0f;
    draw.AddCircle({cx, cy}, radius, th().border, 0, thickness);
    draw.PathArcTo({cx, cy}, radius, turn, turn + 1.9f);
    draw.PathStroke(color, 0, thickness);
}

// The grid's search field, between `left` and `right` from `y`: what was typed with its caret, or the invitation to type.
void searchBox(ImDrawList& draw, const Pen& body, float left, float right, float y, float searchHeight, const Page& page, float s)
{
    const bool searching = !page.search().empty();
    card(draw, {left, y, right, y + searchHeight}, th().radiusChip * s, th().well, searching ? th().accent : th().border, searching ? 1.5f * s : 1.0f);
    icon(draw, "search", left + 22.0f * s, y + searchHeight / 2.0f, 17.0f * s, th().muted);
    draw.PushClipRect({left, y}, {right - 8.0f * s, y + searchHeight}, true);
    if (searching) {
        const std::string shown = endFitted(body, page.search(), right - left - 54.0f * s); // its caret stays in the box
        body.left(left + 42.0f * s, y, searchHeight, th().text, shown);
        const float caret = left + 44.0f * s + body.width(shown);
        draw.AddLine({caret, y + 13.0f * s}, {caret, y + searchHeight - 13.0f * s}, th().accent, 1.5f * s);
    } else {
        body.left(left + 42.0f * s, y, searchHeight, th().faint, tr("Type to search"));
    }
    draw.PopClipRect();
}

// One group of a grid in `line`: its name and how many tiles it has; the chosen one marked in the theme's motif.
void groupLine(ImDrawList& draw, const Pen& body, const Pen& count, const Box& line, float rowHeight, const std::string& name,
               std::size_t number, bool chosen, float s)
{
    const float y = line.y0;
    float textX = line.x0 + 14.0f * s;
    ImU32 color = th().text;
    if (!chosen || th().motif == Motif::Plain) {
        card(draw, line, th().radiusChip * s, chosen ? th().chip : kClear, chosen ? th().focus : th().border, chosen ? 2.0f * s : 1.0f);
    } else if (th().motif == Motif::Diamond) {
        card(draw, line, th().radiusChip * s, withAlpha(th().accent, 22), withAlpha(th().accent, 110), 1.0f);
        diamond(draw, textX + 4.0f * s, y + rowHeight / 2.0f, 4.5f * s, th().accent, true);
        textX += 16.0f * s;
        color = th().accent;
    } else {
        const ImU32 fill = th().motif == Motif::Ring ? th().danger : withAlpha(th().accent, 40);
        draw.AddRectFilledMultiColor({line.x0, line.y0}, {line.x1, line.y1}, fill, withAlpha(fill, 0), withAlpha(fill, 0), fill);
        if (th().motif == Motif::Ring)
            draw.AddRectFilled({line.x0, line.y0}, {line.x0 + 2.0f * s, line.y1}, th().accent);
        else
            draw.AddRect({line.x0, line.y0}, {line.x1, line.y1}, th().borderStrong, 0, 0, 1.0f);
        color = th().motif == Motif::Ring ? th().accent : th().title;
    }
    draw.PushClipRect({line.x0, line.y0}, {line.x1 - 56.0f * s, line.y1}, true);
    body.left(textX, y, rowHeight, color, fitted(body, name, line.x1 - 56.0f * s - textX));
    draw.PopClipRect();
    count.right(line.x1 - 14.0f * s, y, rowHeight, chosen && th().motif != Motif::Plain ? th().accent : th().muted, std::format("{}", number));
}

void groups(ImDrawList& draw, const Fonts& fonts, const Box& box, const Page& page, float s)
{
    card(draw, box, th().radiusCard * s, th().card, th().border, 1.0f);
    const Pen heading{draw, fonts.display, 17.0f * s, true};
    const Pen body{draw, fonts.regular, 16.0f * s};
    const Pen count{draw, fonts.regular, 14.0f * s};
    const float pad = 14.0f * s;
    float y = box.y0 + pad;

    const std::string total = std::format("{}", page.tiles().size());
    const float titleRoom = box.x1 - pad - 4.0f * s - count.width(total) - 12.0f * s - (box.x0 + pad + 4.0f * s);
    heading.left(box.x0 + pad + 4.0f * s, y, 28.0f * s, th().title, fitted(heading, tr(page.title().c_str()), titleRoom));
    count.right(box.x1 - pad - 4.0f * s, y, 28.0f * s, th().muted, total);
    y += 38.0f * s;

    // The search: typing anywhere fills it.
    const float searchHeight = 46.0f * s;
    searchBox(draw, body, box.x0 + pad, box.x1 - pad, y, searchHeight, page, s);
    y += searchHeight + 12.0f * s;

    const float rowHeight = 46.0f * s, gap = 6.0f * s;
    const auto list = page.groups();
    const std::size_t capacity = howMany(box.y1 - pad - 30.0f * s - y, rowHeight, gap);
    const std::size_t first = firstVisible(page.group(), list.size(), capacity);
    for (std::size_t i = first; i < std::min(list.size(), first + capacity); ++i) {
        const bool chosen = i == page.group();
        const Box line{box.x0 + pad, y, box.x1 - pad, y + rowHeight};
        spot(line, Spot::Group, i);
        groupLine(draw, body, count, line, rowHeight, tr(list[i].first.c_str()), list[i].second, chosen, s);
        y += rowHeight + gap;
    }
    Pen{draw, fonts.regular, 13.0f * s}.left(box.x0 + pad + 4.0f * s, box.y1 - pad - 26.0f * s, 26.0f * s, th().faint, tr("Tab / Shift+Tab: change group"));
}

// A favorite's mark: a five-point star in the picture's bottom right corner, on a dark disc.
void favoriteStar(ImDrawList& draw, const Box& image, float s)
{
    const float cx = image.x1 - 18.0f * s, cy = image.y1 - 18.0f * s, r = 9.0f * s;
    draw.AddCircleFilled({cx, cy}, r + 5.0f * s, IM_COL32(0, 0, 0, 150));
    ImVec2 points[10];
    for (int k = 0; k < 10; ++k) {
        const float angle = -1.5707963f + static_cast<float>(k) * 0.6283185f, radius = k % 2 ? r * 0.45f : r;
        points[k] = {cx + std::cos(angle) * radius, cy + std::sin(angle) * radius};
    }
    fillStar(draw, {cx, cy}, points, th().accent);
}

// The picture's top right corner: the tile's badge, else its note; nothing without either.
void cornerBadge(ImDrawList& draw, const Pen& badge, const Tile& tile, const Box& image, float s)
{
    const bool warn = !tile.badge.empty();
    const std::string& text = warn ? tile.badge : tile.note;
    if (text.empty())
        return;
    const float w = badge.width(text) + 16.0f * s;
    const float x = image.x1 - 8.0f * s - w, y = image.y0 + 8.0f * s;
    draw.AddRectFilled({x, y}, {x + w, y + 22.0f * s}, warn ? th().warn : th().badge, 11.0f * s);
    badge.center(x, x + w, y, 22.0f * s, warn ? th().warnText : th().badgeText, text);
}

// What the theme's motif adds to the focused tile: a glowing ring around the picture, a diamond on the top edge, a line
// at the bottom.
void focusedTile(ImDrawList& draw, const Box& cell, const Box& image, float s)
{
    switch (th().motif) {
    case Motif::Plain:
        break;
    case Motif::Ring: {
        const float r = std::min(image.width(), image.height()) * 0.46f;
        const ImVec2 c{(image.x0 + image.x1) / 2.0f, (image.y0 + image.y1) / 2.0f};
        for (int g = 1; g <= 4; ++g)
            draw.AddCircle(c, r + static_cast<float>(g) * 2.0f * s, withAlpha(th().glow, static_cast<int>(th().glow >> 24) * (5 - g) / 6), 0, 2.0f * s);
        draw.AddCircle(c, r, th().accent, 0, 2.0f * s);
        break;
    }
    case Motif::Diamond:
        diamond(draw, (cell.x0 + cell.x1) / 2.0f, cell.y0, 6.0f * s, th().accent, true);
        break;
    case Motif::Notch:
        draw.AddRectFilled({cell.x0, cell.y1 - 3.0f * s}, {cell.x1, cell.y1}, th().accent);
        break;
    }
}

// One tile of a grid in `cell`: its frame (lit when focused, the theme's motif), its picture, what marks it (kept by the
// game, checked, favorite), its corner badge, and its title under it.
void tileCell(ImDrawList& draw, const Pen& letter, const Pen& badge, const Pen& name, const Page& page, const Tile& tile,
              const Box& cell, float width, float height, bool focused, bool checked, float s)
{
    const float x = cell.x0, y = cell.y0;
    const bool plain = th().motif == Motif::Plain;
    if (focused && !plain)
        glow(draw, cell.x0, cell.y0, cell.x1, cell.y1, th().radiusTile * s, s);
    shape(draw, cell, th().radiusTile * s, checked ? th().tileChecked : th().tile,
          focused ? (plain ? th().focus : th().accent) : checked ? th().checkedBorder : th().border,
          focused ? (plain ? 3.0f : 1.5f) * s : checked ? 2.0f * s : 1.0f, s);
    const Box image{x + 8.0f * s, y + 8.0f * s, x + width - 8.0f * s, y + height - 40.0f * s};
    picture(draw, letter, image, tile, std::max(0.0f, th().radiusTile - 4.0f) * s);
    if (focused)
        focusedTile(draw, cell, image, s);
    if (tile.locked)
        draw.AddRectFilled({image.x0, image.y0}, {image.x1, image.y1}, IM_COL32(20, 21, 24, 110), 12.0f * s);
    if (checked)
        checkMark(draw, image.x0 + 8.0f * s, image.y0 + 8.0f * s, s);
    if (page.favorite(tile))
        favoriteStar(draw, image, s);
    cornerBadge(draw, badge, tile, image, s);
    draw.PushClipRect({x + 8.0f * s, y}, {x + width - 8.0f * s, y + height}, true);
    const std::string shownTitle = fitted(name, tile.title, width - 20.0f * s);
    const float tw = name.width(shownTitle);
    name.left(tw <= width - 16.0f * s ? x + (width - tw) / 2.0f : x + 10.0f * s, y + height - 38.0f * s, 34.0f * s,
              tile.locked ? th().muted : th().text, shownTitle);
    draw.PopClipRect();
}

// The grid's header line: the group shown and how many items, then at the right the order chosen and how many are
// checked. Returns where the right side's free space ends (for the loading spinner).
float gridHeader(const Pen& heading, const Pen& small, const Box& box, float pad, const Page& page, float s)
{
    const std::string group = tr(page.groups()[page.group()].first.c_str());
    heading.left(box.x0 + pad + 4.0f * s, box.y0 + pad, 28.0f * s, th().title, group);
    std::string about = trf("Items: {}", page.visible().size());
    if (!page.search().empty())
        about = std::format("\"{}\"  /  {}", fitted(small, page.search(), box.width() / 4.0f), about);
    small.left(box.x0 + pad + 16.0f * s + heading.width(group), box.y0 + pad, 28.0f * s, th().muted, about);
    float right = box.x1 - pad - 4.0f * s;
    if (page.sort() != std::string(kSorts[0])) { // the order chosen, when it is not the game's
        const std::string order = trf("Sorted by: {}", tr(page.sort()));
        small.right(right, box.y0 + pad, 28.0f * s, th().muted, order);
        right -= small.width(order) + 24.0f * s;
    }
    if (!page.checks().empty()) {
        const std::string checked = trf("Checked: {}", page.checks().size());
        small.right(right, box.y0 + pad, 28.0f * s, th().accent, checked);
        right -= small.width(checked) + 24.0f * s;
    }
    return right;
}

void tiles(ImDrawList& draw, const Fonts& fonts, const Box& box, const Page& page, std::size_t columns, float s)
{
    card(draw, box, th().radiusCard * s, th().card, th().border, 1.0f);
    const float pad = 14.0f * s;
    const Pen heading{draw, fonts.display, 17.0f * s, true};
    const Pen small{draw, fonts.regular, 14.0f * s};
    const Pen name{draw, fonts.regular, 14.0f * s};
    const Pen badge{draw, fonts.bold, 11.0f * s};
    const Pen letter{draw, fonts.semibold, 30.0f * s};

    const float right = gridHeader(heading, small, box, pad, page, s);

    const Box area{box.x0 + pad, box.y0 + pad + 40.0f * s, box.x1 - pad, box.y1 - pad};
    if (!page.loadingText().empty() && page.visible().empty() && page.search().empty()) {
        drawLoading(draw, fonts, area.x0, area.y0, area.x1, area.y1, s, page.loadingText()); // nothing to show yet
        return;
    }
    if (!page.loadingText().empty()) {
        // Tiles shown, more coming (pictures): small, in the header.
        small.right(right, box.y0 + pad, 28.0f * s, th().muted, xm::shown(page.loadingText()).c_str());
        spinner(draw, right - small.width(xm::shown(page.loadingText()).c_str()) - 16.0f * s, box.y0 + pad + 14.0f * s, 8.0f * s, th().text, 2.0f * s);
    }
    if (page.visible().empty()) {
        const std::string note = !page.subtitle().empty() && page.tiles().empty() ? xm::shown(page.subtitle()) : tr("Nothing matches");
        small.center(area.x0, area.x1, area.y0 + 40.0f * s, 30.0f * s, th().muted, note);
        return;
    }
    const float gap = 12.0f * s;
    const float width = (area.width() - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
    const float height = width * 0.72f + 44.0f * s;
    const std::size_t rows = (page.visible().size() + columns - 1) / columns;
    const std::size_t capacity = howMany(area.height(), height, gap);
    // More rows than the area holds: the gap between them wider, the last one down to the area's bottom (the tiles
    // keep their shape).
    const float rowGap = rows > capacity && capacity > 1 ? (area.height() - height * static_cast<float>(capacity)) / static_cast<float>(capacity - 1) : gap;
    const std::size_t firstRow = firstVisible(page.selected() / columns, rows, capacity);
    page.firstShown(firstRow * columns);
    for (std::size_t i = firstRow * columns; i < std::min(page.visible().size(), (firstRow + capacity) * columns); ++i) {
        const std::size_t index = page.visible()[i];
        const Tile& tile = page.tiles()[index];
        const float x = area.x0 + static_cast<float>(i % columns) * (width + gap);
        const float y = area.y0 + static_cast<float>(i / columns - firstRow) * (height + rowGap);
        const bool focused = i == page.selected(), checked = page.checked(index);
        const Box cell{x, y, x + width, y + height};
        spot(cell, Spot::Tile, i);
        tileCell(draw, letter, badge, name, page, tile, cell, width, height, focused, checked, s);
    }
    if (rows > capacity)
        scrollBar(draw, box.x1, area.y0, area.height(), firstRow, capacity, rows, s);
}

// The commands, on the checked tiles or the focused one: Enter's in white, Delete's outlined in red beside it, then what
// this game version lacks of them. Drawn from `y`; returns where what follows starts.
float tileCommands(ImDrawList& draw, const Pen& button, const Pen& small, const Pen& body, const Menu& menu, float x, float y,
                   float width, float s)
{
    const Page& page = menu.current();
    const std::string* off = menu.unavailable(page.verb());
    const std::string* off2 = menu.unavailable(page.alternateVerb());
    const bool nothing = page.checks().empty() && (!page.focused() || page.focused()->locked);
    const bool blocked = nothing || off;
    const bool two = !page.alternateVerb().empty();
    // Each button by its own verb: one this game version lacks shows its bare name.
    const auto label = [&](const std::string& verb, const std::string* unavailable) {
        const std::string name = upperCase(verb, language());
        if (unavailable)
            return name;
        // A unique item carried already says so; any other locked tile is the game's keeping.
        if (nothing && page.focused() && page.focused()->badge == tr("OWNED"))
            return page.focused()->badge;
        if (nothing)
            return std::string(page.focused() ? tr("KEPT BY THE GAME") : tr("NOTHING SELECTED"));
        if (!page.checks().empty() && !two)
            return std::format("{}  ·  {}  ·  x {}", name, trf("CHECKED: {}", page.checks().size()), page.quantity());
        return std::format("{}  x {}", name, page.quantity());
    };
    const float buttonHeight = 54.0f * s, buttonGap = 10.0f * s;
    const float firstWidth = two ? (width - buttonGap) / 2.0f : width;
    if (!blocked && th().motif == Motif::Ring)
        glow(draw, x, y, x + firstWidth, y + buttonHeight, th().radiusButton * s, s);
    if (!blocked && th().motif == Motif::Notch) {
        const float c = 12.0f * s;
        const ImVec2 points[] = {{x + c, y}, {x + firstWidth, y}, {x + firstWidth - c, y + buttonHeight}, {x, y + buttonHeight}};
        draw.AddConvexPolyFilled(points, 4, th().primary);
    } else {
        card(draw, {x, y, x + firstWidth, y + buttonHeight}, th().radiusButton * s, blocked ? th().chip : th().primary,
             blocked ? th().border : th().primaryBorder, 1.0f);
    }
    spot({x, y, x + firstWidth, y + buttonHeight}, Spot::Command, 0);
    button.center(x, x + firstWidth, y, buttonHeight, blocked ? th().muted : th().primaryText, label(tr(page.verb().c_str()), off));
    small.center(x, x + firstWidth, y + buttonHeight + 8.0f * s, 22.0f * s, th().faint, tr("Enter"));
    if (two && (!blocked || off)) {
        const float x2 = x + firstWidth + buttonGap;
        card(draw, {x2, y, x + width, y + buttonHeight}, th().radiusButton * s, off2 ? th().chip : th().danger,
             off2 ? th().border : th().dangerBorder, 1.0f);
        spot({x2, y, x + width, y + buttonHeight}, Spot::Command, 1);
        button.center(x2, x + width, y, buttonHeight, off2 ? th().muted : th().dangerText, label(tr(page.alternateVerb().c_str()), off2));
        small.center(x2, x + width, y + buttonHeight + 8.0f * s, 22.0f * s, th().faint, tr("Delete"));
    }
    y += buttonHeight + 42.0f * s;
    // What this game version lacks, said where the player looks for it.
    for (const std::string* reason : {off, off2 == off ? nullptr : off2})
        if (reason) {
            const std::string verb = tr((reason == off ? page.verb() : page.alternateVerb()).c_str());
            y += body.paragraph(x, y, width, th().warnText, std::format("{}: {}", verb, tr(reason->c_str()))) + 10.0f * s;
        }
    return y;
}

// The grid's controls, under its side panel: the keys and what they do.
void gridControls(ImDrawList& draw, const Fonts& fonts, const Box& controls, const Page& page, float s)
{
    controlsCard(draw, Pen{draw, fonts.semibold, 13.0f * s}, controls, 14.0f, s);
    const Pen key{draw, fonts.regular, 13.0f * s};
    const float half = controls.x0 + controls.width() / 2.0f;
    const float third = controls.x0 + controls.width() * 0.68f;
    const float second = page.alternateVerb().empty() ? half : controls.x0 + controls.width() * 0.36f;
    // One of the four lines' hints, from `x`.
    const auto hint = [&](float x, int line, const char* name, const auto& what) {
        keyHint(draw, key, x, controls.y0 + (38.0f + 32.0f * static_cast<float>(line)) * s, 30.0f * s, name, what);
    };
    const float left = controls.x0 + kControlsPad * s;
    hint(left, 0, "Enter", page.verb());
    if (!page.alternateVerb().empty())
        hint(second, 0, "Del", page.alternateVerb());
    hint(page.alternateVerb().empty() ? half : third, 0, "Space", "Check");
    hint(left, 1, "Arrows", "Move");
    hint(half, 1, "Tab", "Group");
    hint(left, 2, "Backspace", "Erase");
    hint(half, 2, "Esc", page.search().empty() ? "Back" : "Clear search");
    hint(left, 3, "Ctrl+F", "Favorite");
    hint(half, 3, "Ctrl+S", "Sort");
}

// Quantity: the steps, the current one lit. Drawn from `y`; returns where what follows starts.
float quantityChips(ImDrawList& draw, const Pen& heading, const Pen& small, const Pen& body, const Page& page, float x, float y,
                    float width, float s)
{
    heading.at(x, y, th().text, tr("QUANTITY"));
    small.at(x + heading.width(tr("QUANTITY")) + 12.0f * s, y, th().faint, "- / +");
    y += 26.0f * s;
    const std::size_t perRow = 5;
    const float chipGap = 8.0f * s, chipWidth = (width - chipGap * (perRow - 1)) / static_cast<float>(perRow), chipHeight = 40.0f * s;
    for (std::size_t i = 0; i < std::size(kQuantities); ++i) {
        const float cx = x + static_cast<float>(i % perRow) * (chipWidth + chipGap);
        const float cy = y + static_cast<float>(i / perRow) * (chipHeight + chipGap);
        const bool lit = kQuantities[i] == page.quantity();
        card(draw, {cx, cy, cx + chipWidth, cy + chipHeight}, th().radiusChip * s, lit ? th().chipOn : th().well,
             lit ? th().chipOnBorder : th().border, 1.0f);
        spot({cx, cy, cx + chipWidth, cy + chipHeight}, Spot::Quantity, i);
        body.center(cx, cx + chipWidth, cy, chipHeight, lit ? th().chipOnText : th().text, std::format("{}", kQuantities[i]));
    }
    y += (chipHeight + chipGap) * 2.0f + 8.0f * s;
    return y;
}

// The checked tiles, one line each with the quantity, from `y` down to `bottom`, then how many more.
void checkedList(ImDrawList& draw, const Pen& heading, const Pen& small, const Pen& body, const Page& page, float x, float y,
                 float width, float bottom, float s)
{
    if (page.checks().empty())
        return;
    draw.AddLine({x, y}, {x + width, y}, th().border, 1.0f);
    y += 14.0f * s;
    heading.at(x, y, th().text, trf("CHECKED: {}", page.checks().size()));
    y += 28.0f * s;
    for (std::size_t i = 0; i < page.checks().size(); ++i) {
        if (y + 40.0f * s > bottom) {
            small.at(x, y + 4.0f * s, th().muted, trf("More: {}", page.checks().size() - i));
            break;
        }
        const Tile& tile = page.tiles()[page.checks()[i]];
        draw.AddRectFilled({x, y}, {x + width, y + 36.0f * s}, th().well, th().radiusChip * s);
        draw.PushClipRect({x, y}, {x + width - 70.0f * s, y + 36.0f * s}, true);
        body.left(x + 12.0f * s, y, 36.0f * s, th().text, fitted(body, tile.title, width - 70.0f * s - 12.0f * s));
        draw.PopClipRect();
        body.right(x + width - 12.0f * s, y, 36.0f * s, th().muted, std::format("x {}", page.quantity()));
        y += 42.0f * s;
    }
}

// The focused tile, the quantity, the command, the checked tiles, the keys.
void tileSide(ImDrawList& draw, const Fonts& fonts, const Box& box, const Menu& menu, float s)
{
    const Page& page = menu.current();
    const float pad = 18.0f * s;
    const Pen title{draw, fonts.semibold, 20.0f * s};
    const Pen small{draw, fonts.regular, 13.0f * s};
    const Pen body{draw, fonts.regular, 15.0f * s};
    const Pen heading{draw, fonts.semibold, 13.0f * s};
    const Pen pillPen{draw, fonts.semibold, 12.0f * s};
    const Pen button{draw, fonts.bold, 15.0f * s};

    const Tile* tile = page.focused();
    const float side = 92.0f * s, gap = 20.0f * s; // the picture; under it, and under the description
    const float below = 240.0f * s;                // the quantity, the command and the gap over them
    const float controlsHeight = 172.0f * s, controlsSpace = controlsHeight + 14.0f * s;
    const float described = tile && !tile->description.empty() ? body.paragraphHeight(box.width() - pad * 2.0f, tile->description) : 0.0f;
    // In a larger text size, a long description takes the controls' place: it is shown nowhere else to the arrows.
    const bool controls = described == 0.0f || pad + side + gap + described + below + pad <= box.height() - controlsSpace;
    const Box main{box.x0, box.y0, box.x1, box.y1 - (controls ? controlsSpace : 0.0f)};
    card(draw, main, th().radiusCard * s, th().card, th().border, 1.0f);
    float y = main.y0 + pad;
    const float x = main.x0 + pad, width = main.width() - pad * 2.0f;

    if (tile) {
        picture(draw, Pen{draw, fonts.semibold, 34.0f * s}, {x, y, x + side, y + side}, *tile, 14.0f * s);
        draw.PushClipRect({x + side, y}, {main.x1 - pad, y + side}, true);
        title.at(x + side + 16.0f * s, y + 6.0f * s, th().text, fitted(title, tile->title, main.x1 - pad - (x + side + 16.0f * s)));
        draw.PopClipRect();
        float px = x + side + 16.0f * s;
        for (const std::string& text : {std::string(tr(tile->group.c_str())), tile->note, tile->badge}) { // the group translated, as in the list
            if (text.empty())
                continue;
            px += pill(draw, pillPen, px, y + 44.0f * s, text, kClear, th().borderStrong, th().text) + 8.0f * s;
        }
        y += side + gap;
        if (described > 0.0f) { // the whole lines there is room for
            const float lines = std::max(0.0f, std::floor((main.y1 - pad - y - below) / body.size));
            const float height = std::min(described, lines * body.size);
            draw.PushClipRect({x, y}, {x + width, y + height}, true);
            body.paragraph(x, y, width, th().muted, tile->description);
            draw.PopClipRect();
            y += height + gap;
        }
    }

    y = quantityChips(draw, heading, small, body, page, x, y, width, s);
    y = tileCommands(draw, button, small, body, menu, x, y, width, s);
    checkedList(draw, heading, small, body, page, x, y, width, main.y1 - pad, s);

    if (controls)
        gridControls(draw, fonts, {box.x0, box.y1 - controlsHeight, box.x1, box.y1}, page, s);
}

} // namespace

// A font from a file, or from `bytes` when given (the atlas keeps its own copy), with Windows' fonts merged behind it.
ImFont* loadFont(const std::string& path, const std::optional<std::string>& bytes, const char* windowsFace)
{
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    ImFont* font = nullptr;
    if (bytes && !bytes->empty()) {
        void* copy = IM_ALLOC(bytes->size());
        std::memcpy(copy, bytes->data(), bytes->size());
        font = atlas.AddFontFromMemoryTTF(copy, static_cast<int>(bytes->size()), 32.0f); // the atlas frees it
    } else {
        font = atlas.AddFontFromFileTTF(path.c_str(), 32.0f);
    }
    if (!font)
        return nullptr;
    // A theme's face may lack Vietnamese's letters: Windows' own then, rather than a word in two faces.
    if (constexpr ImWchar kVietnamese = 0x1EA1; language() == std::string_view("vi") && path != windowsFace && !font->IsGlyphInFont(kVietnamese)) {
        atlas.RemoveFont(font);
        return loadFont(windowsFace);
    }
    // Glyphs load on demand (ImGui 1.92+): the merged fonts cost nothing until a character needs them.
    const std::string_view language = xm::language();
    std::vector<const char*> behind;
    if (path.find("segoeui") == std::string::npos)
        behind.push_back(kWindowsRegular);
    const char* chinese = "C:\\Windows\\Fonts\\msyh.ttc";
    const char* japanese = "C:\\Windows\\Fonts\\YuGothM.ttc";
    const char* korean = "C:\\Windows\\Fonts\\malgun.ttf";
    const char* traditional = "C:\\Windows\\Fonts\\msjh.ttc";
    if (language == "ja")
        behind.insert(behind.end(), {japanese, chinese, korean});
    else if (language == "ko")
        behind.insert(behind.end(), {korean, chinese, japanese});
    else if (language == "zh-Hant")
        behind.insert(behind.end(), {traditional, chinese, japanese, korean});
    else
        behind.insert(behind.end(), {chinese, japanese, korean});
    behind.push_back("C:\\Windows\\Fonts\\LeelawUI.ttf"); // Thai
    for (const char* file : behind) {
        std::error_code missing;
        if (!std::filesystem::exists(file, missing))
            continue;
        ImFontConfig merge;
        merge.MergeMode = true;
        atlas.AddFontFromFileTTF(file, 32.0f, &merge);
    }
    return font;
}

std::string loadThemeFonts(const Theme& theme, const std::string& folder, Fonts& fonts,
                           const std::function<std::optional<std::string>(const std::string& name)>& stored)
{
    std::string failed;
    const auto load = [&](const std::string& file, const char* windowsFace) -> ImFont* {
        if (file.empty())
            return nullptr;
        const std::string path = folder.empty() ? file : folder + "\\" + file;
        std::string name = folder.empty() ? file : folder + "/" + file; // in the store, '/' between folders
        std::ranges::replace(name, '\\', '/');
        ImFont* font = loadFont(path, stored ? stored(name) : std::nullopt, windowsFace);
        if (!font)
            failed += (failed.empty() ? "" : ", ") + path;
        return font;
    };
    if (ImFont* body = load(theme.bodyFont, kWindowsRegular))
        fonts.regular = body;
    if (ImFont* strong = load(theme.strongFont, kWindowsBold))
        fonts.semibold = fonts.bold = strong;
    if (ImFont* display = load(theme.displayFont, kWindowsBold))
        fonts.display = display;
    return failed;
}

const Hotspot* hotspotAt(std::span<const Hotspot> spots, float x, float y)
{
    // The last drawn is on top.
    for (auto it = spots.rbegin(); it != spots.rend(); ++it)
        if (x >= it->x0 && x < it->x1 && y >= it->y0 && y < it->y1)
            return &*it;
    return nullptr;
}

// Over a grid's tile that has a description, at (x, y): its title and description in a box beside the pointer.
static void tileTip(ImDrawList& draw, const Fonts& fonts, const Menu& menu, std::span<const Hotspot> spots, float x, float y, float scale)
{
    const Hotspot* under = hotspotAt(spots, x, y);
    const Page& page = menu.current();
    if (!under || under->spot != Spot::Tile || !page.isGrid() || under->index >= page.visible().size())
        return;
    const Tile& tile = page.tiles()[page.visible()[under->index]];
    if (tile.description.empty() || !fonts.regular)
        return;
    const float s = scale, pad = 14.0f * s, wrap = 420.0f * s;
    const Pen title{draw, fonts.semibold ? fonts.semibold : fonts.regular, 17.0f * s};
    const Pen body{draw, fonts.regular, 15.0f * s};
    const float textHeight = body.paragraphHeight(wrap, tile.description);
    const float w = wrap + pad * 2.0f, h = pad * 2.0f + 26.0f * s + textHeight;
    // Beside the pointer, kept on screen: to its left, or above it, near the right or bottom edge.
    const ImVec2 screen = draw.GetClipRectMax();
    float bx = x + 24.0f * s, by = y + 24.0f * s;
    if (bx + w > screen.x)
        bx = std::max(0.0f, x - 12.0f * s - w);
    if (by + h > screen.y)
        by = std::max(0.0f, screen.y - h);
    // Opaque over the tiles, and set apart from them: the panel's color under the focused card's (a theme may make both
    // almost clear, and the tiles are as dark), the focus color around. No shadow: tile names just below it, darkened,
    // looked seen through it.
    const float radius = th().radiusCard * s;
    draw.AddRectFilled({bx, by}, {bx + w, by + h}, th().panel | IM_COL32_A_MASK, radius);
    card(draw, {bx, by, bx + w, by + h}, radius, th().cardFocus, th().focus, 1.5f * s);
    title.at(bx + pad, by + pad, th().text, fitted(title, tile.title, wrap));
    body.paragraph(bx + pad, by + pad + 26.0f * s, wrap, th().text, tile.description);
}

void drawPointer(ImDrawList& draw, const Fonts& fonts, const Menu& menu, std::span<const Hotspot> spots, float x, float y, float scale)
{
    if (const Hotspot* under = hotspotAt(spots, x, y))
        draw.AddRect({under->x0, under->y0}, {under->x1, under->y1}, withAlpha(th().focus, 90), th().radiusChip * scale, 0, 1.5f * scale);
    tileTip(draw, fonts, menu, spots, x, y, scale);
    const float s = scale * 1.3f;
    const ImVec2 arrow[] = {{x, y}, {x, y + 22.0f * s}, {x + 6.0f * s, y + 16.5f * s}, {x + 10.5f * s, y + 25.0f * s},
                            {x + 14.0f * s, y + 23.5f * s}, {x + 9.8f * s, y + 15.2f * s}, {x + 17.0f * s, y + 15.2f * s}};
    draw.AddConcavePolyFilled(arrow, 7, th().focus);
    draw.AddPolyline(arrow, 7, th().onAccent, ImDrawFlags_Closed, 1.4f * s);
}

void useTheme(const Theme* theme)
{
    g_theme = theme;
}

// The theme's backdrop picture over the panel, at its opacity, as its fit says (clipped to the menu by the caller).
void backdrop(ImDrawList& draw, const Box& all, ImTextureData* texture, float radius, float s)
{
    const auto ref = themePicture(texture);
    if (!ref || th().backdropOpacity <= 0.0f)
        return;
    const ImU32 tint = IM_COL32(255, 255, 255, static_cast<int>(th().backdropOpacity * 255.0f));
    const float aspect = aspectOf(*texture);
    switch (th().backdropFit) {
    case BackdropFit::Cover: { // the picture's middle, cropped to the menu's shape
        const float boxAspect = all.width() / all.height();
        ImVec2 uv0{0, 0}, uv1{1, 1};
        if (aspect > boxAspect) {
            const float keep = boxAspect / aspect;
            uv0.x = (1.0f - keep) / 2.0f, uv1.x = 1.0f - uv0.x;
        } else {
            const float keep = aspect / boxAspect;
            uv0.y = (1.0f - keep) / 2.0f, uv1.y = 1.0f - uv0.y;
        }
        draw.AddImageRounded(*ref, {all.x0, all.y0}, {all.x1, all.y1}, uv0, uv1, tint, radius);
        break;
    }
    case BackdropFit::Tile: { // at its own size (pixels at 1080 lines), repeated; a tiny picture enlarged (fewer tiles)
        constexpr float kLeastTile = 32.0f; // pixels at 1080 lines: a 4K menu then draws a few thousand tiles at most
        const float grow = std::max({1.0f, kLeastTile / static_cast<float>(texture->Width), kLeastTile / static_cast<float>(texture->Height)});
        const float w = static_cast<float>(texture->Width) * grow * s, h = static_cast<float>(texture->Height) * grow * s;
        for (float y = all.y0; y < all.y1; y += h)
            for (float x = all.x0; x < all.x1; x += w)
                draw.AddImage(*ref, {x, y}, {x + w, y + h}, {0, 0}, {1, 1}, tint);
        break;
    }
    case BackdropFit::Right: { // the menu's height, against its right edge, its left edge faded into the panel
        constexpr float kWidest = 0.6f; // of the menu's width: a wide picture is cropped to its middle
        const float w = std::min(all.height() * aspect, all.width() * kWidest), x0 = all.x1 - w;
        const float keep = w / all.height() / aspect, u0 = (1.0f - keep) / 2.0f;
        draw.AddImage(*ref, {x0, all.y0}, {all.x1, all.y1}, {u0, 0}, {1.0f - u0, 1}, tint);
        constexpr float kFadeShare = 0.35f; // of the picture's width
        const ImU32 top = th().panelTop ? *th().panelTop : th().panel, bottom = th().panelBottom ? *th().panelBottom : th().panel;
        draw.AddRectFilledMultiColor({x0, all.y0}, {x0 + w * kFadeShare, all.y1}, top, withAlpha(top, 0), withAlpha(bottom, 0), bottom);
        break;
    }
    }
}

// Whether the menu's background draws its frame square: a gradient, the vignette, the scanlines or a backdrop other
// than a cover fill the whole box, which ImGui cannot round.
bool squareFrame()
{
    const bool squareBackdrop = !th().backdrop.empty() && th().backdropFit != BackdropFit::Cover;
    return th().panelTop || (th().vignette >> 24) || (th().scanlines >> 24) || squareBackdrop;
}

// The theme's shadow around the menu: rings from its frame out, touching, each a little fainter, moved down.
void shadow(ImDrawList& draw, const Box& all, float radius, float s)
{
    const int alpha = static_cast<int>(th().shadow >> 24);
    if (!alpha)
        return;
    constexpr int kShadowSteps = 8;      // rings from the frame out, touching, each a little fainter
    constexpr float kShadowDrop = 0.3f;  // of the spread, the whole shadow moved down: light from above
    const float step = th().shadowSize * s / kShadowSteps, drop = th().shadowSize * s * kShadowDrop;
    for (int i = kShadowSteps; i >= 1; --i) {
        const float grow = step * (static_cast<float>(i) - 0.5f); // the ring's middle: its stroke is centered there
        draw.AddRect({all.x0 - grow, all.y0 - grow + drop}, {all.x1 + grow, all.y1 + grow + drop},
                     withAlpha(th().shadow, alpha * (kShadowSteps + 1 - i) / (kShadowSteps * 2)), radius + grow, 0, step);
    }
}

// The theme's ornament in the frame's four corners: the top left corner's picture, mirrored into the others.
void ornaments(ImDrawList& draw, const Box& all, ImTextureData* picture, float s)
{
    const auto ref = themePicture(picture);
    if (!ref)
        return;
    const float w = th().ornamentSize * s;
    const float h = w * static_cast<float>(picture->Height) / static_cast<float>(picture->Width);
    constexpr float kOrnamentInset = 4.0f; // from the frame's corner
    const float in = kOrnamentInset * s;
    draw.AddImage(*ref, {all.x0 + in, all.y0 + in}, {all.x0 + in + w, all.y0 + in + h}, {0, 0}, {1, 1});
    draw.AddImage(*ref, {all.x1 - in - w, all.y0 + in}, {all.x1 - in, all.y0 + in + h}, {1, 0}, {0, 1});
    draw.AddImage(*ref, {all.x0 + in, all.y1 - in - h}, {all.x0 + in + w, all.y1 - in}, {0, 1}, {1, 0});
    draw.AddImage(*ref, {all.x1 - in - w, all.y1 - in - h}, {all.x1 - in, all.y1 - in}, {1, 1}, {0, 0});
}

// The menu's background, under every card: its shadow, its panel (plain or a gradient), the backdrop picture, the
// vignette and the scanlines, then its frame, the inner line and the corner ornaments.
void background(ImDrawList& draw, const Box& all, const Chrome& chrome, float s)
{
    const float radius = squareFrame() ? 0.0f : th().radiusFrame * s;
    shadow(draw, all, radius, s);
    if (th().panelTop)
        draw.AddRectFilledMultiColor({all.x0, all.y0}, {all.x1, all.y1}, *th().panelTop, *th().panelTop, *th().panelBottom, *th().panelBottom);
    else
        draw.AddRectFilled({all.x0, all.y0}, {all.x1, all.y1}, th().panel, radius);
    draw.PushClipRect({all.x0, all.y0}, {all.x1, all.y1}, true);
    backdrop(draw, all, chrome.themeBackdrop, radius, s);
    if (const ImU32 v = th().vignette; v >> 24) {
        constexpr float kVignetteShare = 0.18f; // of the menu's smaller side, from each edge inward
        const float e = std::min(all.width(), all.height()) * kVignetteShare;
        const ImU32 none = withAlpha(v, 0);
        draw.AddRectFilledMultiColor({all.x0, all.y0}, {all.x1, all.y0 + e}, v, v, none, none);
        draw.AddRectFilledMultiColor({all.x0, all.y1 - e}, {all.x1, all.y1}, none, none, v, v);
        draw.AddRectFilledMultiColor({all.x0, all.y0}, {all.x0 + e, all.y1}, v, none, none, v);
        draw.AddRectFilledMultiColor({all.x1 - e, all.y0}, {all.x1, all.y1}, none, v, v, none);
    }
    if (th().scanlines >> 24)
        for (float y = all.y0; y < all.y1; y += th().scanlineSpacing * s)
            draw.AddLine({all.x0, y}, {all.x1, y}, th().scanlines, 1.0f);
    draw.PopClipRect();
    draw.AddRect({all.x0, all.y0}, {all.x1, all.y1}, th().frame, radius, 0, 1.0f);
    if (th().frameInner >> 24) {
        const float inset = th().frameInset * s;
        draw.AddRect({all.x0 + inset, all.y0 + inset}, {all.x1 - inset, all.y1 - inset}, th().frameInner,
                     std::max(0.0f, radius - inset), 0, 1.0f);
    }
    ornaments(draw, all, chrome.themeOrnament, s);
}

void drawMenu(ImDrawList& draw, const Fonts& given, const Menu& menu, const Frame& frame, const Chrome& chrome,
              std::vector<Hotspot>* spots)
{
    if (spots)
        spots->clear();
    g_spots = spots;
    g_picture = &chrome.picture;
    g_artwork = chrome.artwork;
    g_themeArtwork = chrome.themeArtwork;
    g_pointer = {chrome.pointerX, chrome.pointerY};
    g_theme = chrome.theme;
    struct Reset {
        ~Reset()
        {
            g_spots = nullptr;
            g_picture = nullptr;
            g_artwork = nullptr;
            g_themeArtwork = nullptr;
            g_pointer = {-1.0f, -1.0f};
        }
    } reset;
    Fonts fonts = given;
    fonts.semibold = fonts.semibold ? fonts.semibold : fonts.regular;
    fonts.bold = fonts.bold ? fonts.bold : fonts.semibold;
    fonts.display = fonts.display ? fonts.display : fonts.bold;
    const float s = frame.scale;
    const Box all{frame.x, frame.y, frame.x + frame.width, frame.y + frame.height};
    background(draw, all, chrome, s);

    const float pad = 16.0f * s;
    const float headerHeight = 64.0f * s, footerHeight = 42.0f * s;
    header(draw, fonts, {all.x0 + 22.0f * s, all.y0, all.x1 - 22.0f * s, all.y0 + headerHeight}, chrome, s);
    draw.AddLine({all.x0, all.y0 + headerHeight}, {all.x1, all.y0 + headerHeight}, th().border, 1.0f);
    draw.AddLine({all.x0, all.y1 - footerHeight}, {all.x1, all.y1 - footerHeight}, th().border, 1.0f);
    footer(draw, fonts, {all.x0 + 22.0f * s, all.y1 - footerHeight, all.x1 - 22.0f * s, all.y1}, chrome, s);

    const float top = all.y0 + headerHeight + pad, bottom = all.y1 - footerHeight - pad;
    if (menu.path().size() > 1 && menu.current().isCanvas()) {
        // A drawing page (a map): the sections a rail of icons, the drawing every pixel left, clipped to its box.
        const float railWidth = kRailWidth * s;
        const Box railBox{all.x0 + pad, top, all.x0 + pad + railWidth, bottom};
        const Box area{railBox.x1 + pad, top, all.x1 - pad, bottom};
        rail(draw, railBox, menu, s);
        draw.AddRectFilled({area.x0, area.y0}, {area.x1, area.y1}, th().well, 10.0f * s);
        draw.PushClipRect({area.x0, area.y0}, {area.x1, area.y1}, true);
        menu.current().canvasDraw()(&draw, area.x0, area.y0, area.x1, area.y1, s);
        draw.PopClipRect();
        return;
    }
    if (menu.path().size() > 1 && menu.current().isGrid()) {
        // Item grid: the sections shrink to a rail of icons, the page's groups take their place.
        const float railWidth = kRailWidth * s;
        const float groupsWidth = keptShare(300.0f, frame), sideWidth = keptShare(400.0f, frame);
        const Box railBox{all.x0 + pad, top, all.x0 + pad + railWidth, bottom};
        const Box groupsBox{railBox.x1 + pad, top, railBox.x1 + pad + groupsWidth, bottom};
        const Box sideBox{all.x1 - pad - sideWidth, top, all.x1 - pad, bottom};
        rail(draw, railBox, menu, s);
        groups(draw, fonts, groupsBox, menu.current(), s);
        tiles(draw, fonts, {groupsBox.x1 + pad, top, sideBox.x0 - pad - 10.0f * s, bottom}, menu.current(), menu.gridColumns(), s);
        tileSide(draw, fonts, sideBox, menu, s);
        return;
    }
    // A larger text size: the sections shrink to a rail of icons, as beside an item grid.
    const bool larger = menu.zoom() > 1.0f;
    const float navWidth = (larger ? kRailWidth : 250.0f) * s;
    const float sideWidth = keptShare(340.0f, frame);
    const Box nav{all.x0 + pad, top, all.x0 + pad + navWidth, bottom};
    const Box detail{all.x1 - pad - sideWidth, top, all.x1 - pad, bottom};
    const Box middle{nav.x1 + pad, top, detail.x0 - pad - 10.0f * s, bottom};
    if (larger)
        rail(draw, nav, menu, s);
    else
        sections(draw, fonts, nav, menu, s);
    page(draw, fonts, middle, menu, s);
    side(draw, fonts, detail, menu, chrome, s);
}

// A card drawn over the game, not over the menu's panel: the panel's color, opaque, under the card's own (a card is a
// veil, often white and nearly clear, #FFFFFF08: made opaque it was white under white text). The pinned options, the
// banner.
void cardOverGame(ImDrawList& draw, const Box& box, float radius, ImU32 border)
{
    constexpr int kOpaque = 250; // the game barely seen through
    draw.AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, withAlpha(th().panel, kOpaque), radius);
    card(draw, box, radius, th().card, border, 1.0f);
}

void drawPinned(ImDrawList& draw, const Fonts& fonts, const Menu& menu, const Frame& frame)
{
    const float s = frame.scale;
    const Pen label{draw, fonts.regular ? fonts.regular : fonts.semibold, 14.0f * s};
    const Pen key{draw, fonts.semibold ? fonts.semibold : fonts.regular, 12.0f * s};
    const float height = 34.0f * s, gap = 6.0f * s, pad = 12.0f * s;
    float y = frame.y + 22.0f * s;
    for (const Row* row : menu.pinned()) {
        // What the option is now: ON / OFF, the slider's value, the choice's option.
        const std::string state = std::visit(Overloaded{
            [](const Toggle& toggle) { return std::string(tr(*toggle.value ? "ON" : "OFF")); },
            [](const Slider& slider) { return sliderText(slider); },
            [](const Choice& choice) { return choiceText(choice); },
            [](const Factor& factor) { return syntax::factorName(*factor.value); },
            [](const Info& info) { return info.get(); },
            [](const auto&) { return std::string(); },
        }, row->kind);
        const bool lit = std::holds_alternative<Toggle>(row->kind) && *std::get<Toggle>(row->kind).value;
        const bool off = menu.unavailable(row->label) != nullptr;
        const std::string name = tr(row->label.c_str()), shortcut = shortcutName(row->shortcut);
        const float keyWidth = shortcut.empty() ? 0.0f : key.width(shortcut) + key.size * 1.2f;
        const float width = pad * 2.0f + (keyWidth > 0 ? keyWidth + 10.0f * s : 0.0f) + label.width(name) +
                            (state.empty() ? 0.0f : 14.0f * s + label.width(state));
        const float x = frame.x + 22.0f * s;
        cardOverGame(draw, {x, y, x + width, y + height}, th().radiusChip * s, lit ? th().onBorder : th().border);
        float cx = x + pad;
        if (keyWidth > 0) {
            keyCap(draw, key, capBox(key, cx, cx + keyWidth, y, height), shortcut, th().well, th().borderStrong, th().muted);
            cx += keyWidth + 10.0f * s;
        }
        label.left(cx, y, height, off ? th().faint : th().text, name);
        cx += label.width(name) + 14.0f * s;
        if (!state.empty())
            label.left(cx, y, height, off ? th().faint : lit ? th().on : th().muted, state);
        y += height + gap;
    }
}

void drawNotice(ImDrawList& draw, const Fonts& fonts, const std::string& text, const Frame& frame)
{
    const float s = frame.scale;
    const Pen body{draw, fonts.regular ? fonts.regular : fonts.semibold, 16.0f * s};
    // In the screen's bottom right corner, out of the game's way, where the eye looks for what just happened.
    const ImVec2 screen = draw.GetClipRectMax();
    const float width = std::min(screen.x - 64.0f * s, body.width(text) + 64.0f * s);
    const float height = 52.0f * s;
    const float x1 = screen.x - 32.0f * s, y0 = screen.y - 32.0f * s - height;
    const Box box{x1 - width, y0, x1, y0 + height};
    cardOverGame(draw, box, th().radiusChip * s, th().borderStrong);
    draw.AddCircleFilled({box.x0 + 22.0f * s, y0 + height / 2.0f}, 5.0f * s, th().on);
    draw.PushClipRect({box.x0, box.y0}, {box.x1 - 16.0f * s, box.y1}, true);
    body.left(box.x0 + 40.0f * s, y0, height, th().text, fitted(body, text, width - 16.0f * s - 40.0f * s));
    draw.PopClipRect();
}

void drawTitleLogo(ImDrawList& draw, ImTextureData& logo, const Frame& frame, float opacity)
{
    const auto ref = themePicture(&logo);
    if (!ref)
        return;
    const float s = frame.scale;
    // At 1080 pixels high; the width a quarter under the store page header's (280), smaller over the game.
    constexpr float kWidth = 210.0f, kMargin = 32.0f, kTop = 28.0f;
    const float width = kWidth * s, height = width * static_cast<float>(logo.Height) / static_cast<float>(logo.Width);
    const ImVec2 screen = draw.GetClipRectMax();
    const ImVec2 at{screen.x - kMargin * s - width, kTop * s};
    const float eased = opacity * opacity * (3.0f - 2.0f * opacity); // smoothstep: a fade that starts and ends gently
    const auto faded = [&](int alpha) { return static_cast<int>(static_cast<float>(alpha) * eased); };
    // A soft shadow under it, readable over any title screen: its shape darkened, drawn around it a few times.
    constexpr int kShadowCopies = 12;        // copies in a ring around the logo
    constexpr float kShadowSpread = 6.0f;    // the ring's radius
    constexpr float kShadowDrop = 2.0f;      // the ring moved down: light from above
    constexpr int kShadowAlpha = 40;         // each copy's darkness; the copies overlap into a soft edge
    for (int i = 0; i < kShadowCopies; ++i) {
        const float angle = kFullTurn * static_cast<float>(i) / kShadowCopies;
        const ImVec2 shift{std::cos(angle) * kShadowSpread * s, std::sin(angle) * kShadowSpread * s + kShadowDrop * s};
        draw.AddImage(*ref, {at.x + shift.x, at.y + shift.y}, {at.x + shift.x + width, at.y + shift.y + height}, {0, 0}, {1, 1},
                      IM_COL32(0, 0, 0, faded(kShadowAlpha)));
    }
    draw.AddImage(*ref, at, {at.x + width, at.y + height}, {0, 0}, {1, 1}, IM_COL32(255, 255, 255, faded(255)));
}

void drawLoading(ImDrawList& draw, const Fonts& fonts, float x0, float y0, float x1, float y1, float s, const std::string& text)
{
    const float cy = y0 + (y1 - y0) * 0.38f; // the spinner a little above the middle, the text under it
    spinner(draw, (x0 + x1) / 2.0f, cy, 26.0f * s, th().text, 4.0f * s);
    Pen{draw, fonts.regular, 17.0f * s}.center(x0, x1, cy + 44.0f * s, 30.0f * s, th().muted, xm::shown(text).c_str());
}

void usePictures(const GamePictures* pictures)
{
    g_picture = pictures;
}

bool drawPicture(ImDrawList& draw, const void* image, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                 float v1, unsigned int tint)
{
    return drawPictureIn(draw, image, x0, y0, x1, y1, u0, v0, u1, v1, tint);
}

} // namespace xm
