#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "injector.h"

#include <windows.h>

namespace ghostmedia::win {
namespace {

void mouse(DWORD flags, int32_t data = 0, int32_t x = 0, int32_t y = 0) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = x;
    input.mi.dy = y;
    input.mi.mouseData = static_cast<DWORD>(data);
    input.mi.dwFlags = flags;
    input.mi.dwExtraInfo = kInjectedTag;
    SendInput(1u, &input, sizeof(input));
}

}

void inject_movement(int32_t x, int32_t y) { mouse(MOUSEEVENTF_MOVE, 0, x, y); }

void inject_wheel(int32_t vertical, int32_t horizontal) {
    if (vertical != 0) {
        mouse(MOUSEEVENTF_WHEEL, vertical);
    }
    if (horizontal != 0) {
        mouse(MOUSEEVENTF_HWHEEL, horizontal);
    }
}

void inject_button(uint32_t button, bool down) {
    switch (button) {
    case 1u: mouse(down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP); break;
    case 2u: mouse(down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP); break;
    case 3u: mouse(down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP); break;
    case 4u: mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON1); break;
    case 5u: mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON2); break;
    default: break;
    }
}

bool inject_key(KeyUsage key, bool down) {
    const auto press = key_press(key);
    if (!press) {
        return false;
    }
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = press->virtual_key;
    input.ki.wScan = press->scan_code;
    input.ki.dwFlags = (press->virtual_key == 0u ? KEYEVENTF_SCANCODE : 0u) | (press->extended ? KEYEVENTF_EXTENDEDKEY : 0u) |
                       (down ? 0u : KEYEVENTF_KEYUP);
    input.ki.dwExtraInfo = kInjectedTag;
    SendInput(1u, &input, sizeof(input));
    return true;
}

}
