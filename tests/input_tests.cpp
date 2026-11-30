#include "host/input_guard.hpp"

#include <cstdio>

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

int main()
{
    pressBecomesRelease();
    mouseStillAndReleased();
    shortDataUntouched();

    std::printf(failures ? "%d failure(s)\n" : "input tests ok\n", failures);
    return failures != 0;
}
