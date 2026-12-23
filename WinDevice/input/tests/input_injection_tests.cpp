// Lets a made-up computer control this one on a real desktop. It moves the pointer for a few
// seconds, presses only F14, which ordinary apps ignore, and never clicks. Run it by hand.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mouse_capture.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

using namespace ghostmedia::win;

namespace {

constexpr ULONG_PTR kTag = 0x474D5432u; // Stands for this computer's own mouse.
int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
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

bool f14_down() { return (GetAsyncKeyState(VK_F14) & 0x8000) != 0; }

POINT pointer() {
    POINT at{};
    GetCursorPos(&at);
    return at;
}

}

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::mutex mutex;
    std::vector<gm_input_message> sent;
    gm_monitor screen{};
    std::atomic<bool> allowed{true};
    MouseCapture::Config config;
    config.only_tag = kTag;
    config.may_be_controlled = [&] { return allowed.load(); };
    config.log = [](const std::string &text) { std::printf("  %s\n", text.c_str()); };
    config.send = [&](const std::variant<gm_input_message, gm_desk_message> &item) {
        const std::lock_guard lock(mutex);
        if (const auto *message = std::get_if<gm_input_message>(&item)) {
            sent.push_back(*message);
        } else if (const auto &desk = std::get<gm_desk_message>(item); desk.kind == GM_INPUT_MONITOR && desk.monitor.main != 0u) {
            screen = desk.monitor;
        }
    };
    const auto left_with = [&](uint32_t reason) {
        const std::lock_guard lock(mutex);
        return !sent.empty() && sent.back().kind == GM_INPUT_LEAVE && sent.back().state == reason;
    };
    const POINT home = pointer();
    MouseCapture capture(config);
    capture.connected(true);
    check(eventually([&] { const std::lock_guard lock(mutex); return screen.id != 0u; }), "this computer's monitors are sent");

    gm_input_message message{};
    const auto give = [&](uint32_t kind, uint32_t state = 0u, uint32_t code = 0u) {
        gm_input_message out = message;
        out.kind = kind;
        out.state = state;
        out.code = code;
        out.usage_page = kind == GM_INPUT_KEY ? 7u : 0u;
        out.monitor = kind == GM_INPUT_ENTER ? screen.id : 0u;
        capture.received(out);
    };
    const auto enter = [&] {
        message.control += 2u;
        message.total_x = message.total_y = 0;
        give(GM_INPUT_ENTER, GM_INPUT_EDGE_LEFT, 32'768u);
        check(eventually([&] { return capture.controlled(); }), "control begins");
        give(GM_INPUT_KEY, 1u, 0x69u);
        check(eventually(f14_down), "a key goes down");
    };
    const auto move = [&](int32_t x) {
        message.total_x += x;
        give(GM_INPUT_MOVE);
        Sleep(8);
    };

    enter();
    const POINT arrived = pointer();
    check(std::abs(arrived.x - (screen.x + 80)) <= 2, "the pointer arrives inside the edge");
    for (int step = 0; step < 20; ++step) {
        move(10);
    }
    const LONG moved = pointer().x - arrived.x;
    std::printf("  200 counts moved the pointer by %ld pixels\n", moved);
    check(moved > 50 && pointer().y == arrived.y, "movement moves it");
    allowed = false;
    check(eventually([&] { return left_with(GM_INPUT_LEAVE_PERMISSION); }) && eventually([] { return !f14_down(); }),
          "withdrawing permission lets the key go");
    allowed = true;

    enter();
    INPUT own{};
    own.type = INPUT_MOUSE;
    own.mi.dx = 60;
    own.mi.dwFlags = MOUSEEVENTF_MOVE;
    own.mi.dwExtraInfo = kTag;
    SendInput(1u, &own, sizeof(own));
    check(eventually([&] { return left_with(GM_INPUT_LEAVE_LOCAL_INPUT); }) && eventually([] { return !f14_down(); }),
          "this computer's own mouse takes control back");

    gm_desk_message exit{};
    exit.kind = GM_INPUT_EXIT;
    exit.number = exit.count = 1u;
    exit.exit = gm_desk_exit{GM_INPUT_EDGE_LEFT, screen.id, 0u, 65'535u};
    capture.received(exit);
    enter();
    Sleep(200);
    for (int step = 0; step < 200 && capture.controlled(); ++step) {
        move(-15);
    }
    check(eventually([&] { return left_with(GM_INPUT_LEAVE_EDGE); }) && eventually([] { return !f14_down(); }), "a push at the edge goes home");

    enter();
    capture.connected(false);
    check(eventually([] { return !f14_down(); }) && eventually([&] { return !capture.controlled(); }), "a lost connection lets the key go");
    SetCursorPos(home.x, home.y);
    std::puts(failures == 0 ? "all input injection tests passed" : "input injection tests FAILED");
    return failures == 0 ? 0 : 1;
}
