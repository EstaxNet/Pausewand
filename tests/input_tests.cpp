// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "../modules/common/free_camera.hpp"
#include "host/iat.hpp"
#include "host/input_guard.hpp"
#include "host/log.hpp"

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <xinput.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace xm;

static int failures = 0;

// Not assert(): it vanishes in Release.
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);     \
            ++failures;                                                         \
        }                                                                       \
    } while (0)

constexpr UINT kKeyboardBytes = sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD);
constexpr UINT kMouseBytes = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);

static RAWINPUT keyDown(UINT message)
{
    RAWINPUT input{};
    input.header.dwType = RIM_TYPEKEYBOARD;
    input.data.keyboard.VKey = VK_UP;
    input.data.keyboard.Flags = RI_KEY_MAKE;
    input.data.keyboard.Message = message;
    return input;
}

static void pressBecomesRelease()
{
    RAWINPUT input = keyDown(WM_KEYDOWN);
    neutralize(input, kKeyboardBytes);
    CHECK(input.data.keyboard.Flags & RI_KEY_BREAK);
    CHECK(input.data.keyboard.Message == WM_KEYUP);
    CHECK(input.data.keyboard.VKey == VK_UP);

    RAWINPUT system = keyDown(WM_SYSKEYDOWN);
    neutralize(system, kKeyboardBytes);
    CHECK(system.data.keyboard.Message == WM_SYSKEYUP);
}

static void mouseStillAndReleased()
{
    RAWINPUT input{};
    input.header.dwType = RIM_TYPEMOUSE;
    input.data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_WHEEL;
    input.data.mouse.usButtonData = 120;
    input.data.mouse.lLastX = 5;
    input.data.mouse.lLastY = -3;
    neutralize(input, kMouseBytes);
    CHECK(input.data.mouse.usButtonFlags == (RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_BUTTON_5_UP));
    CHECK(input.data.mouse.usButtonData == 0);
    CHECK(input.data.mouse.lLastX == 0 && input.data.mouse.lLastY == 0);
}

static void shortDataUntouched()
{
    RAWINPUT input = keyDown(WM_KEYDOWN);
    neutralize(input, sizeof(RAWINPUTHEADER));
    CHECK(input.data.keyboard.Message == WM_KEYDOWN);
    CHECK(!(input.data.keyboard.Flags & RI_KEY_BREAK));
}

// DirectInput buffered events while the menu is open: releases kept, in order; presses and mouse motion dropped.
static void directInputReleasesOnly()
{
    DIDEVICEOBJECTDATA keys[] = {{DIK_W, 0x80}, {DIK_W, 0x00}, {DIK_A, 0x80}, {DIK_S, 0x00}};
    CHECK(keepReleases(keys, 4, sizeof(DIDEVICEOBJECTDATA), true) == 2);
    CHECK(keys[0].dwOfs == DIK_W && keys[0].dwData == 0 && keys[1].dwOfs == DIK_S);

    DIDEVICEOBJECTDATA mouse[] = {{DIMOFS_X, 25}, {DIMOFS_BUTTON0, 0x80}, {DIMOFS_Y, 0}, {DIMOFS_BUTTON0, 0x00}};
    CHECK(keepReleases(mouse, 4, sizeof(DIDEVICEOBJECTDATA), false) == 1);
    CHECK(mouse[0].dwOfs == DIMOFS_BUTTON0 && mouse[0].dwData == 0);

    // The older 16-byte events (DirectX 3 layout): same fields first.
    DIDEVICEOBJECTDATA_DX3 old[] = {{DIK_E, 0x80}, {DIK_E, 0x00}};
    CHECK(keepReleases(old, 2, sizeof(DIDEVICEOBJECTDATA_DX3), true) == 1 && old[0].dwData == 0);
}

// A read of an unmapped address, caught here as the menu's guarded reads catch theirs.
static bool faultCaught(volatile const int* address)
{
    __try {
        return *address == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// An access violation is logged once with its module and what it read, then passed on to the handler that catches it.
static void exceptionsLogged()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "pausewand_exception_test.log";
    std::filesystem::remove(path);
    openLog(path);
    logExceptions();
    auto* unmapped = reinterpret_cast<volatile const int*>(std::uintptr_t{0x10});
    CHECK(faultCaught(unmapped));
    CHECK(faultCaught(unmapped)); // the same address: not logged again
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    const std::string log = text.str();
    CHECK(log.find("exception 0xC0000005") != std::string::npos);
    CHECK(log.find("input_tests.exe+0x") != std::string::npos);
    CHECK(log.find("(reading 0x10)") != std::string::npos);
    CHECK(log.find("exception") == log.rfind("exception"));
}

static DWORD(WINAPI* g_realState)(DWORD, XINPUT_STATE*) = nullptr;
static DWORD WINAPI ownState(DWORD, XINPUT_STATE*)
{
    return 0xBEEF;
}

// An import bound at its first call is replaced before that call, and stays so after the real function was called.
static void delayedImportReplaced()
{
    XINPUT_STATE state{};
    CHECK(!hookImport("other.dll", "XInputGetState", 2, &ownState, g_realState));
    CHECK(hookImport("xinput1_4.dll", "XInputGetState", 2, &ownState, g_realState));
    CHECK(XInputGetState(0, &state) == 0xBEEF);
    CHECK(g_realState && g_realState != &ownState);
    if (g_realState)
        CHECK(g_realState(XUSER_MAX_COUNT, &state) == ERROR_BAD_ARGUMENTS); // the real one's answer for no such gamepad
    CHECK(XInputGetState(0, &state) == 0xBEEF);
}

// A camera's key up or down by its place, unless the player moves with that key.
void testSpareKey()
{
    namespace freecam = xm::modules::freecam;
    const auto jumpOnQ = [](int vk) { return vk == 'Q'; };
    CHECK(freecam::spareKey(jumpOnQ, 'Q', freecam::kDownStandIn) == VK_CONTROL);
    CHECK(freecam::spareKey(jumpOnQ, 'E', freecam::kUpStandIn) == 'E');
}

int main()
{
    testSpareKey();
    delayedImportReplaced();
    pressBecomesRelease();
    mouseStillAndReleased();
    shortDataUntouched();
    directInputReleasesOnly();
    exceptionsLogged();

    std::printf(failures ? "%d failure(s)\n" : "input tests ok\n", failures);
    return failures != 0;
}
