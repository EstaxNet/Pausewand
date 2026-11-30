// SPDX-License-Identifier: MIT (examples/LICENSE): copy it into a module of any license.
// Example module: a settings page, the SDK memory services, and (SDK 1.2) an overlay and a tone.
// It touches no game data.

#include <pausewand.h>

#include <cstdio>

namespace {

const PwHost* g_host = nullptr;
bool g_god = false;
float g_speed = 1.0f;
int g_weather = 1;
bool g_marker = false; // shown
const char* const kWeather[] = {"Clear", "Rain", "Snow", "Storm"};

void heal(void*)
{
    g_host->log(g_host, "Heal: action received");
    g_host->notify("Heal: action received");
}

// Looks for a common x64 function prologue, present in any executable, and reads its bytes back.
void findSignature(void*)
{
    const uintptr_t address = g_host->find("48 89 5C 24 ?? 57");
    unsigned char bytes[6] = {};
    char text[160];
    if (address && g_host->read(address, bytes, sizeof(bytes)))
        std::snprintf(text, sizeof(text), "signature found at 0x%llX: %02X %02X %02X %02X %02X %02X",
                      static_cast<unsigned long long>(address), bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
    else
        std::snprintf(text, sizeof(text), "signature not found");
    g_host->log(g_host, text);
    g_host->notify(text);
}

// Drawn at each frame the menu is closed: a marker as a detector would put over something found, its distance under it.
// Sizes times the canvas's scale look the same on every screen.
void drawMarker(PwCanvas* canvas, void*)
{
    float width = 0, height = 0, scale = 1;
    g_host->canvasInfo(canvas, &width, &height, &scale);
    const float x = width * 0.5f, y = height * 0.4f, radius = 14.0f * scale;
    g_host->drawCircle(canvas, x, y, radius, 0xC0101010, 0.0f);          // a thickness of 0 fills: a dark disc
    g_host->drawCircle(canvas, x, y, radius, 0xFF3FC8FF, 2.0f * scale); // its amber ring
    g_host->drawText(canvas, x, y + 20.0f * scale, "Chest  23 m", 0xFFFFFFFF, 18.0f * scale, 1);
}

// The overlay is set only while the marker shows: while one is set, the menu draws at every frame of the game.
void switchMarker(void*)
{
    g_marker = !g_marker;
    g_host->overlay(g_marker ? drawMarker : nullptr, nullptr);
    g_host->notify(g_marker ? "Marker shown: close the menu" : "Marker hidden");
}

void beep(void*)
{
    g_host->tone(880.0f, 120, 0.5f);
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    // Every 1.x runtime has all of SDK 1.0: the major version is the only check. A field added in a later 1.x would be
    // asked with PW_HAS(host, field) first.
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR)
        return false;
    g_host = host;

    PwPage* page = host->page(host->root, "Example");
    host->toggle(page, "Infinite health", &g_god);
    host->slider(page, "Run speed", &g_speed, 0.1f, 4.0f, 0.1f);
    host->choice(page, "Weather", &g_weather, kWeather, 4);
    host->action(page, "Heal", heal, nullptr);
    host->action(page, "Find a signature", findSignature, nullptr);
    // SDK 1.2: each new field asked before use, so that a 1.0 or 1.1 runtime still runs the rest.
    if (PW_HAS(host, overlay))
        host->action(page, "Show or hide a marker", switchMarker, nullptr);
    if (PW_HAS(host, tone))
        host->action(page, "Beep", beep, nullptr);
    host->log(host, "Example page added");
    return true;
}
