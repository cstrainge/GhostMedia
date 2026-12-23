// Runs the capture on a real desktop with injected events that only it handles. The real
// mouse keeps working, and nothing injected reaches another app.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mouse_capture.h"

#include <windows.h>

#include <cstdio>
#include <string>

using namespace ghostmedia::win;

namespace {

constexpr ULONG_PTR kTag = 0x474D5432u;
int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void inject(DWORD flags, LONG x = 0, LONG y = 0, DWORD data = 0u) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = x;
    input.mi.dy = y;
    input.mi.mouseData = data;
    input.mi.dwFlags = flags;
    input.mi.dwExtraInfo = kTag;
    SendInput(1u, &input, sizeof(input));
}

template <typename Condition> bool eventually(Condition condition) {
    for (int wait = 0; wait < 200; ++wait) {
        if (condition()) {
            return true;
        }
        Sleep(5);
    }
    return false;
}

struct Peer {
    void send(const gm_input_message &message) {
        std::lock_guard lock(mutex);
        sent.push_back(message);
    }
    size_t count(uint32_t kind) {
        std::lock_guard lock(mutex);
        size_t found = 0u;
        for (const auto &message : sent) {
            found += message.kind == kind ? 1u : 0u;
        }
        return found;
    }
    gm_input_message last(uint32_t kind) {
        std::lock_guard lock(mutex);
        for (auto message = sent.rbegin(); message != sent.rend(); ++message) {
            if (message->kind == kind) {
                return *message;
            }
        }
        return {};
    }
    std::mutex mutex;
    std::vector<gm_input_message> sent;
};

}

int main() {
    Peer peer;
    std::atomic<int> monitors{0};
    MouseCapture::Config config;
    config.only_tag = kTag;
    config.send = [&](const std::variant<gm_input_message, gm_desk_message> &item) {
        if (const auto *message = std::get_if<gm_input_message>(&item)) {
            peer.send(*message);
        } else {
            ++monitors;
        }
    };
    config.log = [](const std::string &text) { std::printf("  %s\n", text.c_str()); };
    config.pointer = [] { return InputSource::Pointer{true, false, true, GM_INPUT_EDGE_RIGHT, {101u, GM_INPUT_EDGE_LEFT, 777u}}; };
    MouseCapture capture(config);

    const auto push = [] {
        for (int index = 0; index < 20; ++index) { // Right for this test's edge, then undone.
            inject(MOUSEEVENTF_MOVE, 5);
            Sleep(2);
        }
    };
    const auto reply = [&](uint32_t kind, uint32_t state = 0u) {
        gm_input_message message{};
        message.kind = kind;
        message.control = peer.last(GM_INPUT_ENTER).control;
        message.state = state;
        capture.received(message);
    };
    POINT home{};
    GetCursorPos(&home);

    push();
    Sleep(50);
    check(peer.count(GM_INPUT_ENTER) == 0u, "nothing happens without a connection");
    capture.connected(true);
    push();
    check(eventually([&] { return peer.count(GM_INPUT_ENTER) == 1u; }) && peer.last(GM_INPUT_ENTER).code == 777u, "a push asks");
    check(monitors >= 1, "this computer's monitors were sent");
    reply(GM_INPUT_ACCEPT);
    check(eventually([&] { return capture.controlling(); }), "accept takes the mouse");
    if (!capture.controlling()) {
        SetCursorPos(home.x, home.y);
        return 1; // Never inject a click that could reach another app.
    }
    POINT before{};
    GetCursorPos(&before);

    // Each click must carry exactly the movement made before it.
    LONG total = 0;
    bool placed = true;
    LARGE_INTEGER frequency{}, begin{}, end{};
    QueryPerformanceFrequency(&frequency);
    double slowest = 0.0;
    for (int round = 0; round < 50; ++round) {
        for (int step = 0; step < 20; ++step) {
            QueryPerformanceCounter(&begin);
            inject(MOUSEEVENTF_MOVE, 7, -2);
            QueryPerformanceCounter(&end);
            slowest = std::max(slowest, static_cast<double>(end.QuadPart - begin.QuadPart) * 1e3 / static_cast<double>(frequency.QuadPart));
        }
        total += 140;
        inject(MOUSEEVENTF_XDOWN, 0, 0, XBUTTON2);
        inject(MOUSEEVENTF_XUP, 0, 0, XBUTTON2);
        const size_t expected = static_cast<size_t>(round + 1) * 2u;
        check(eventually([&] { return peer.count(GM_INPUT_BUTTON) == expected; }), "a click arrives");
        const auto click = peer.last(GM_INPUT_BUTTON);
        placed = placed && click.total_x == total && click.total_y == -total * 2 / 7 && click.code == 5u;
    }
    check(placed, "every click lands where the mouse was");
    inject(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(-240));
    check(eventually([&] { return peer.last(GM_INPUT_WHEEL).wheel_vertical == -240; }), "scrolling arrives");
    std::printf("  1000 movements and 50 clicks; the slowest movement held Windows up for %.2f ms\n", slowest);
    POINT after{};
    GetCursorPos(&after);
    std::printf("  the pointer here moved %ld,%ld meanwhile (0,0 unless the real mouse moved)\n", after.x - before.x, after.y - before.y);

    // The peer never answers `alive`, so the mouse must come home by itself.
    const ULONGLONG silent = GetTickCount64();
    check(eventually([&] { return !capture.controlling(); }) || eventually([&] { return !capture.controlling(); }), "silence brings it home");
    std::printf("  home %llu ms after the last test input\n", GetTickCount64() - silent);

    Sleep(600);
    push();
    check(eventually([&] { return peer.count(GM_INPUT_ENTER) == 2u; }), "it can cross again");
    reply(GM_INPUT_ACCEPT);
    check(eventually([&] { return capture.controlling(); }), "and take control again");
    reply(GM_INPUT_MOVE);
    check(eventually([&] { return capture.failed() && !capture.controlling(); }), "a broken peer loses the mouse at once");
    push();
    Sleep(50);
    check(peer.count(GM_INPUT_ENTER) == 2u, "and gets nothing more");
    capture.connected(true);
    Sleep(600);
    push();
    check(eventually([&] { return peer.count(GM_INPUT_ENTER) == 3u; }) && peer.last(GM_INPUT_ENTER).control == 1u && !capture.failed(),
          "a new connection starts afresh");
    // F13 and F14 do nothing in ordinary apps, should one ever get through.
    const auto press = [](WORD key, WORD scan, bool down) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        input.ki.wScan = scan;
        input.ki.dwFlags = down ? 0u : KEYEVENTF_KEYUP;
        input.ki.dwExtraInfo = kTag;
        SendInput(1u, &input, sizeof(input));
    };
    const auto seen_here = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    press(VK_F13, 0x64, true); // Before control, so it belongs here.
    check(eventually([&] { return seen_here(VK_F13); }), "a key works here");
    reply(GM_INPUT_ACCEPT);
    check(eventually([&] { return capture.controlling(); }), "control for the keyboard");
    press(VK_F13, 0x64, false);
    check(eventually([&] { return !seen_here(VK_F13); }) && peer.count(GM_INPUT_KEY) == 0u, "its release stays here too");
    press(VK_F14, 0x65, true);
    press(VK_F14, 0x65, true);
    check(eventually([&] { return peer.count(GM_INPUT_KEY) == 1u; }) && peer.last(GM_INPUT_KEY).code == 0x69u && !seen_here(VK_F14),
          "a key goes there once, and not here");
    capture.release(InputSource::End::stopped);
    check(eventually([&] { return !capture.controlling(); }), "home with a key down");
    press(VK_F14, 0x65, true);
    check(!seen_here(VK_F14), "a held key is not seen here");
    press(VK_F14, 0x65, false);
    Sleep(150); // The keyboard is let go within one tick.
    press(VK_F14, 0x65, true);
    check(eventually([&] { return seen_here(VK_F14); }), "after its release it works here again");
    press(VK_F14, 0x65, false);
    check(peer.count(GM_INPUT_KEY) == 1u, "and nothing more was sent");

    // The Windows key must reach the other computer without opening the Start menu here.
    const auto front = [] {
        wchar_t name[128]{};
        GetClassNameW(GetForegroundWindow(), name, 128);
        return std::wstring(name);
    };
    const std::wstring window = front();
    const auto cross = [&](size_t visit) {
        Sleep(600);
        push();
        check(eventually([&] { return peer.count(GM_INPUT_ENTER) == visit; }), "a push for the Windows key");
    };
    const auto windows_key = [&](bool down) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = VK_LWIN;
        input.ki.wScan = 0x5B;
        input.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | (down ? 0u : KEYEVENTF_KEYUP);
        input.ki.dwExtraInfo = kTag;
        SendInput(1u, &input, sizeof(input));
    };
    cross(4u);
    reply(GM_INPUT_ACCEPT);
    check(eventually([&] { return capture.controlling(); }), "control for the Windows key");
    if (capture.controlling()) {
        windows_key(true);
        check(eventually([&] { return peer.last(GM_INPUT_KEY).code == 0xE3u && peer.last(GM_INPUT_KEY).state == 1u; }) &&
                  !seen_here(VK_LWIN), "the Windows key goes there only");
        windows_key(false);
        check(eventually([&] { return peer.last(GM_INPUT_KEY).code == 0xE3u && peer.last(GM_INPUT_KEY).state == 0u; }), "and comes up");
        Sleep(500);
        check(front() == window, "no Start menu");
        capture.release(InputSource::End::stopped);
        check(eventually([&] { return !capture.controlling(); }), "home again");
    }
    cross(5u);
    windows_key(true); // Held while crossing, so its release belongs here.
    reply(GM_INPUT_ACCEPT);
    check(eventually([&] { return capture.controlling(); }), "control with the Windows key down");
    windows_key(false);
    check(eventually([&] { return !seen_here(VK_LWIN); }), "it comes up here");
    Sleep(500);
    check(front() == window, "still no Start menu");
    capture.release(InputSource::End::stopped);
    SetCursorPos(home.x, home.y);
    std::puts(failures == 0 ? "all mouse capture tests passed" : "mouse capture tests FAILED");
    return failures == 0 ? 0 : 1;
}
