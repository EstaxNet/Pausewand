// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "overlay_icons.hpp"

#include <pausewand.h>

#include <algorithm>

namespace icons {

// A marker's icon, `r` its radius, on a dark disc that keeps it readable over any ground: a chest, a gem (a treasure),
// a sword, crossed swords (an enemy), a leaf, a bag, scales (a merchant), a pin (the map's marker), a flame (a place to
// rest: a bonfire, a site of grace), a bottle, a drop (a tear), a stone, a rune, a key, a spirit, a scroll, a coin (money);
// a ring for any other name. A new name also goes in xm::knownIcon's list (src/core/manifest_syntax.cpp), which refuses any other.
void draw(const PwHost& host, PwCanvas* canvas, const std::string& name, float x, float y, float r, std::uint32_t color,
          std::uint32_t shade, float scale)
{
    const float t = std::max(1.5f, 1.8f * scale); // stroke
    const auto line = [&](float x0, float y0, float x1, float y1) { host.drawLine(canvas, x + x0 * r, y + y0 * r, x + x1 * r, y + y1 * r, color, t); };
    host.drawCircle(canvas, x, y, r * 1.15f, shade, 0.0f);
    if (name == "chest") {
        host.drawRect(canvas, x - 0.65f * r, y - 0.3f * r, x + 0.65f * r, y + 0.5f * r, color, 1.5f * scale, t);
        host.drawRect(canvas, x - 0.65f * r, y - 0.6f * r, x + 0.65f * r, y - 0.3f * r, color, 2.5f * scale, t);
        host.drawRect(canvas, x - 0.12f * r, y - 0.38f * r, x + 0.12f * r, y - 0.05f * r, color, 0.0f, 0.0f);
    } else if (name == "gem") {
        line(-0.65f, -0.2f, -0.35f, -0.6f);
        line(-0.35f, -0.6f, 0.35f, -0.6f);
        line(0.35f, -0.6f, 0.65f, -0.2f);
        line(-0.65f, -0.2f, 0.65f, -0.2f);
        line(-0.65f, -0.2f, 0.0f, 0.7f);
        line(0.65f, -0.2f, 0.0f, 0.7f);
        line(-0.2f, -0.2f, 0.0f, 0.7f);
        line(0.2f, -0.2f, 0.0f, 0.7f);
    } else if (name == "sword") {
        line(-0.55f, 0.55f, 0.6f, -0.6f);    // blade
        line(-0.55f, 0.05f, -0.05f, 0.55f);  // guard
        line(-0.55f, 0.55f, -0.75f, 0.75f);  // grip
    } else if (name == "swords") {
        line(-0.6f, 0.6f, 0.6f, -0.6f);
        line(0.6f, 0.6f, -0.6f, -0.6f);
        line(-0.65f, 0.25f, -0.25f, 0.65f);
        line(0.65f, 0.25f, 0.25f, 0.65f);
    } else if (name == "leaf") {
        line(0.0f, -0.7f, 0.55f, -0.1f);
        line(0.55f, -0.1f, 0.0f, 0.5f);
        line(0.0f, 0.5f, -0.55f, -0.1f);
        line(-0.55f, -0.1f, 0.0f, -0.7f);
        line(0.0f, -0.55f, 0.0f, 0.8f); // vein and stem
    } else if (name == "bag") {
        host.drawRect(canvas, x - 0.55f * r, y - 0.2f * r, x + 0.55f * r, y + 0.65f * r, color, 3.0f * scale, t);
        host.drawCircle(canvas, x, y - 0.35f * r, 0.28f * r, color, t);
    } else if (name == "scales") {
        line(0.0f, -0.65f, 0.0f, 0.6f);      // post
        line(-0.35f, 0.6f, 0.35f, 0.6f);     // base
        line(-0.65f, -0.4f, 0.65f, -0.4f);   // beam
        for (const float side : {-1.0f, 1.0f}) { // a pan under each end
            line(side * 0.65f, -0.4f, side * 0.85f, 0.1f);
            line(side * 0.65f, -0.4f, side * 0.45f, 0.1f);
            line(side * 0.85f, 0.1f, side * 0.45f, 0.1f);
        }
    } else if (name == "pin") {
        host.drawCircle(canvas, x, y - 0.25f * r, 0.4f * r, color, t);
        line(-0.28f, 0.0f, 0.0f, 0.75f);
        line(0.28f, 0.0f, 0.0f, 0.75f);
    } else if (name == "flame") {
        line(0.0f, -0.75f, 0.45f, 0.05f);   // the outer flame, a drop
        line(0.45f, 0.05f, 0.3f, 0.5f);
        line(0.3f, 0.5f, -0.3f, 0.5f);
        line(-0.3f, 0.5f, -0.45f, 0.05f);
        line(-0.45f, 0.05f, 0.0f, -0.75f);
        line(0.0f, -0.15f, 0.15f, 0.25f);   // the inner flame
        line(0.15f, 0.25f, -0.15f, 0.25f);
        line(-0.15f, 0.25f, 0.0f, -0.15f);
        line(-0.55f, 0.75f, 0.55f, 0.75f);  // its ground
    } else if (name == "bottle") {
        line(-0.15f, -0.75f, 0.15f, -0.75f); // stopper
        line(-0.12f, -0.75f, -0.12f, -0.35f); // neck
        line(0.12f, -0.75f, 0.12f, -0.35f);
        host.drawCircle(canvas, x, y + 0.2f * r, 0.5f * r, color, t); // belly
    } else if (name == "drop") {
        line(0.0f, -0.75f, 0.42f, 0.05f);
        line(0.0f, -0.75f, -0.42f, 0.05f);
        host.drawCircle(canvas, x, y + 0.25f * r, 0.45f * r, color, t);
    } else if (name == "stone") {
        line(-0.6f, 0.1f, -0.25f, -0.5f);
        line(-0.25f, -0.5f, 0.35f, -0.55f);
        line(0.35f, -0.55f, 0.65f, 0.05f);
        line(0.65f, 0.05f, 0.3f, 0.55f);
        line(0.3f, 0.55f, -0.35f, 0.5f);
        line(-0.35f, 0.5f, -0.6f, 0.1f);
        line(-0.25f, -0.5f, 0.0f, 0.0f); // a facet
        line(0.0f, 0.0f, 0.65f, 0.05f);
    } else if (name == "rune") {
        host.drawCircle(canvas, x, y, 0.65f * r, color, t);
        line(0.0f, -0.65f, 0.0f, 0.65f);
        line(0.0f, -0.2f, 0.4f, -0.5f);
        line(0.0f, 0.2f, -0.4f, 0.5f);
    } else if (name == "key") {
        host.drawCircle(canvas, x - 0.35f * r, y - 0.3f * r, 0.3f * r, color, t); // bow
        line(-0.15f, -0.1f, 0.6f, 0.65f);     // shank
        line(0.3f, 0.35f, 0.5f, 0.15f);       // bits
        line(0.45f, 0.5f, 0.65f, 0.3f);
    } else if (name == "spirit") {
        host.drawCircle(canvas, x, y - 0.2f * r, 0.45f * r, color, t); // head
        line(-0.45f, -0.2f, -0.45f, 0.6f);     // the body, its wavy hem
        line(0.45f, -0.2f, 0.45f, 0.6f);
        line(-0.45f, 0.6f, -0.15f, 0.4f);
        line(-0.15f, 0.4f, 0.15f, 0.6f);
        line(0.15f, 0.6f, 0.45f, 0.4f);
    } else if (name == "scroll") {
        host.drawRect(canvas, x - 0.45f * r, y - 0.55f * r, x + 0.45f * r, y + 0.55f * r, color, 1.0f * scale, t);
        line(-0.6f, -0.55f, 0.6f, -0.55f); // its rolls
        line(-0.6f, 0.55f, 0.6f, 0.55f);
        line(-0.25f, -0.2f, 0.25f, -0.2f); // writing
        line(-0.25f, 0.1f, 0.25f, 0.1f);
    } else if (name == "coin") {
        host.drawCircle(canvas, x, y, 0.6f * r, color, t); // the coin's rim
        line(0.0f, -0.32f, 0.0f, 0.32f);                   // a value mark across its face
        line(-0.18f, -0.12f, 0.18f, -0.12f);
        line(-0.18f, 0.12f, 0.18f, 0.12f);
    } else {
        host.drawCircle(canvas, x, y, r * 0.8f, color, t);
    }
}

} // namespace icons
