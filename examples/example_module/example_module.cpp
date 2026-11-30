// SPDX-License-Identifier: MIT (examples/LICENSE): copy it into a module of any license.
// Example module: a settings page and the SDK memory services.
// It touches no game data.

#include <pausewand.h>

#include <cstdio>

namespace {

const PwHost* g_host = nullptr;
bool g_god = false;
float g_speed = 1.0f;
int g_weather = 1;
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
    host->log(host, "Example page added");
    return true;
}
