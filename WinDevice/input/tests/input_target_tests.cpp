#include "input_target.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <random>
#include <set>
#include <string>

using namespace ghostmedia::win;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::cout << "FAIL: " << what << '\n';
        ++failures;
    }
}

// Two monitors: the main one, and a smaller one to its right.
class Screen final : public InputTargetHost {
public:
    bool allowed() const override { return permitted; }
    bool busy() const override { return controls; }
    std::optional<Pointer> pointer() const override { return locked ? std::nullopt : std::optional(Pointer{x, y, held}); }
    const std::vector<gm_monitor> &monitors() const override { return screens; }
    KeyRepeat key_repeat() const override { return {500ms, 50ms}; }
    WheelSetting wheel_setting() const override { return wheel_set; }
    void place(int32_t to_x, int32_t to_y) override {
        x = to_x;
        y = to_y;
        ++places;
    }
    void move(int32_t by_x, int32_t by_y) override {
        moved_x += by_x;
        moved_y += by_y;
        if (held) {
            return;
        }
        // Like Windows: stay on whichever monitor is there.
        const int32_t to_x = x + by_x, to_y = y + by_y;
        const auto &screen = to_x >= 1000 && y < 600 ? screens[1] : screens[0];
        x = std::clamp(to_x, screen.x, screen.x + static_cast<int32_t>(screen.width) - 1);
        y = std::clamp(to_y, screen.y, screen.y + static_cast<int32_t>(screen.height) - 1);
    }
    void button(uint32_t button, bool down) override { down ? (void)buttons.insert(button) : (void)buttons.erase(button); }
    void wheel(int32_t vertical, int32_t horizontal) override {
        scrolled += vertical;
        sideways += horizontal;
        even = even && vertical % 30 == 0 && horizontal % 30 == 0;
        ++wheels;
    }
    bool key(KeyUsage key, bool down) override {
        if (key.usage == 0xFFu) {
            return false;
        }
        presses += down ? 1 : 0;
        down ? (void)keys.insert(key.usage) : (void)keys.erase(key.usage);
        return true;
    }

    std::vector<gm_monitor> screens{{7u, 1u, 0, 0, 1000u, 800u, 1000u, 800u}, {8u, 0u, 1000, 0, 500u, 600u, 500u, 600u}};
    bool permitted = true, controls = false, locked = false, held = false;
    int32_t x = 500, y = 400, moved_x = 0, moved_y = 0, scrolled = 0;
    int places = 0, presses = 0, wheels = 0;
    int32_t sideways = 0;
    bool even = true; // Only multiples of 30.
    WheelSetting wheel_set;
    std::set<uint32_t> buttons, keys;
};

struct Fixture {
    Fixture() {
        exits({{GM_INPUT_EDGE_RIGHT, 8u, 0u, 65'535u}});
    }
    void exits(const std::vector<gm_desk_exit> &list) {
        gm_desk_message message{};
        message.kind = GM_INPUT_EXIT;
        message.count = static_cast<uint32_t>(list.size());
        if (list.empty()) {
            target.received_exit(message);
        }
        for (const gm_desk_exit &exit : list) {
            ++message.number;
            message.exit = exit;
            target.received_exit(message);
        }
    }
    void give(uint32_t kind, const std::function<void(gm_input_message &)> &fill = {}) {
        gm_input_message message{};
        message.kind = kind;
        message.control = control;
        message.total_x = total_x;
        message.total_y = total_y;
        if (fill) {
            fill(message);
        }
        target.received(message, now);
    }
    // From the right edge of the second monitor, half way down.
    void enter() {
        control += 2u;
        total_x = total_y = 0;
        give(GM_INPUT_ENTER, [](gm_input_message &message) {
            message.state = GM_INPUT_EDGE_RIGHT;
            message.monitor = 8u;
            message.code = 32'768u;
        });
    }
    void move(int32_t x, int32_t y, std::chrono::milliseconds after = 8ms) {
        now += after;
        total_x = static_cast<int32_t>(static_cast<uint32_t>(total_x) + static_cast<uint32_t>(x));
        total_y = static_cast<int32_t>(static_cast<uint32_t>(total_y) + static_cast<uint32_t>(y));
        give(GM_INPUT_MOVE);
    }
    void button(uint32_t code, bool down) {
        give(GM_INPUT_BUTTON, [&](gm_input_message &message) { message.code = code; message.state = down ? 1u : 0u; });
    }
    void key(uint32_t usage, bool down) {
        give(GM_INPUT_KEY, [&](gm_input_message &message) { message.usage_page = 7u; message.code = usage; message.state = down ? 1u : 0u; });
    }
    void alive() { give(GM_INPUT_ALIVE, [](gm_input_message &message) { message.time_us = 5u; }); }
    void wait(std::chrono::milliseconds length, bool talking = true) {
        for (auto passed = 0ms; passed < length; passed += 10ms) {
            now += 10ms;
            if (talking && passed % 200ms == 0ms) {
                alive();
            }
            target.tick(now);
        }
    }
    const gm_input_message *last(uint32_t kind) const {
        const auto found = std::find_if(sent.rbegin(), sent.rend(), [&](const gm_input_message &one) { return one.kind == kind; });
        return found == sent.rend() ? nullptr : &*found;
    }

    Screen screen;
    std::vector<gm_input_message> sent;
    InputTarget target{false, screen, [this](const gm_input_message &message) { sent.push_back(message); }};
    InputTarget::Time now{std::chrono::hours(1)};
    uint32_t control = 0u; // The Mac is the server, so its numbers are even.
    int32_t total_x = 0, total_y = 0;
};

void test_arrival() {
    Fixture f;
    f.enter();
    check(f.target.controlled() && f.last(GM_INPUT_ACCEPT) != nullptr && f.last(GM_INPUT_ACCEPT)->control == 2u, "control is accepted");
    check(f.screen.x == 1419 && f.screen.y == 300, "it arrives well inside, at the right height");
    f.move(-30, 10);
    check(f.screen.x == 1389 && f.screen.y == 310 && f.screen.places == 1, "movement is relative");
    f.give(GM_INPUT_WHEEL, [](gm_input_message &message) { message.wheel_vertical = 120; });
    check(f.screen.scrolled == 120, "the wheel");
    f.total_x -= 100;
    f.button(1u, true);
    check(f.screen.x == 1289 && f.screen.buttons.count(1u) == 1u, "a click first catches up with the movement");
    f.button(1u, false);
    check(f.screen.buttons.empty(), "and is released");

    Fixture gone;
    gone.screen.screens.pop_back();
    gone.enter();
    check(gone.target.controlled() && gone.screen.x == 919, "an unplugged monitor becomes the main one");
    Fixture game;
    game.screen.held = true;
    game.enter();
    check(game.target.controlled() && game.screen.places == 0, "a game keeps the pointer that it holds");
}

void test_refusals() {
    const auto refused = [](const std::function<void(Fixture &)> &change, uint32_t reason, const std::string &what) {
        Fixture f;
        change(f);
        f.enter();
        check(!f.target.controlled() && f.screen.places == 0 && f.last(GM_INPUT_REFUSE) != nullptr && f.last(GM_INPUT_REFUSE)->state == reason, what);
        f.move(50, 0);
        f.key(4u, true);
        check(f.screen.moved_x == 0 && f.screen.keys.empty(), what + ": nothing is injected");
    };
    refused([](Fixture &f) { f.screen.permitted = false; }, GM_INPUT_REFUSED_PERMISSION, "without permission");
    refused([](Fixture &f) { f.screen.locked = true; }, GM_INPUT_REFUSED_LOCKED, "while locked");
    refused([](Fixture &f) { f.screen.controls = true; }, GM_INPUT_REFUSED_BUSY, "while it controls the other computer");
    refused([](Fixture &f) { f.screen.screens.clear(); }, GM_INPUT_REFUSED_UNAVAILABLE, "without a monitor");
}

void test_going_home() {
    Fixture f;
    f.enter();
    f.move(2'000, 0);
    check(f.target.controlled() && f.screen.x == 1499, "a flick stops at the edge");
    f.move(100, 0);
    check(f.target.controlled(), "it cannot bounce straight back");
    f.move(-300, 0);
    f.move(10, 0);
    f.move(500, 0);
    check(f.target.controlled(), "the movement to the edge is not a push");
    f.move(20, 0);
    check(f.target.controlled(), "nor is a touch");
    f.move(5, 0, 400ms);
    f.move(25, 0);
    check(f.target.controlled(), "or a slow one");
    f.move(25, 0);
    const auto *const leave = f.last(GM_INPUT_LEAVE);
    check(!f.target.controlled() && leave != nullptr && leave->state == GM_INPUT_LEAVE_EDGE && leave->monitor == 8u &&
              leave->edge == GM_INPUT_EDGE_RIGHT && leave->code > 32'000u && leave->code < 33'500u, "a push goes home, and says where");
    const int32_t before = f.screen.moved_x;
    f.move(50, 0);
    check(f.screen.moved_x == before, "nothing more is injected");
    f.enter();
    check(f.target.controlled(), "and it can come again");

    const auto stays = [](const std::string &what, const std::function<void(Fixture &)> &change) {
        Fixture g;
        g.enter();
        g.wait(600ms);
        g.move(500, 0);
        change(g);
        for (int step = 0; step < 20; ++step) {
            g.move(100, 0);
        }
        check(g.target.controlled(), what);
    };
    stays("a drag does not go home", [](Fixture &g) { g.button(1u, true); });
    stays("a game that holds the pointer does not", [](Fixture &g) { g.screen.held = true; });
    stays("an edge without an exit does not", [](Fixture &g) { g.exits({{GM_INPUT_EDGE_LEFT, 7u, 0u, 65'535u}}); });
    stays("nor beside the exit", [](Fixture &g) { g.exits({{GM_INPUT_EDGE_RIGHT, 8u, 0u, 9'000u}}); });
    stays("nor without any exits", [](Fixture &g) { g.exits({}); });
    stays("nor through an unplugged monitor", [](Fixture &g) { g.exits({{GM_INPUT_EDGE_RIGHT, 99u, 0u, 65'535u}}); });
}

// Every way that control ends, with a button and two keys held.
void test_everything_is_released() {
    const auto ends = [](const std::string &what, uint32_t reason, const std::function<void(Fixture &)> &cause) {
        Fixture f;
        f.enter();
        f.button(1u, true);
        f.key(0xE1u, true);
        f.key(4u, true);
        check(f.screen.buttons.size() == 1u && f.screen.keys.size() == 2u, what + ": held before");
        cause(f);
        check(!f.target.controlled() && f.screen.buttons.empty() && f.screen.keys.empty(), what + ": everything is released");
        const auto *const leave = f.last(GM_INPUT_LEAVE);
        check(reason == 0u ? leave == nullptr : leave != nullptr && leave->state == reason, what + ": the other computer is told");
        const int presses = f.screen.presses;
        f.wait(2'000ms, false);
        check(f.screen.presses == presses, what + ": no key repeats afterwards");
    };
    ends("leave", 0u, [](Fixture &f) { f.give(GM_INPUT_LEAVE, [](gm_input_message &m) { m.state = GM_INPUT_LEAVE_ENDING; }); });
    ends("silence", 0u, [](Fixture &f) { f.wait(1'000ms, false); });
    ends("a new connection", 0u, [](Fixture &f) { f.target.restart(); });
    ends("permission", GM_INPUT_LEAVE_PERMISSION, [](Fixture &f) { f.screen.permitted = false; f.target.tick(f.now); });
    ends("locking", GM_INPUT_LEAVE_LOCKED, [](Fixture &f) {
        f.screen.locked = true;
        f.target.tick(f.now);
        f.now += 700ms;
        f.target.tick(f.now);
        check(f.target.controlled(), "a screen that is out of reach for a moment does not end control");
        f.screen.locked = false;
        f.target.tick(f.now);
        f.screen.locked = true;
        f.give(GM_INPUT_ALIVE);
        f.now += 700ms;
        f.target.tick(f.now);
        check(f.target.controlled(), "the wait starts again after it was reached");
        f.now += 200ms;
        f.target.tick(f.now);
    });
    ends("a key here", GM_INPUT_LEAVE_LOCAL_INPUT, [](Fixture &f) { f.target.local_press(); });
    ends("the mouse here", GM_INPUT_LEAVE_LOCAL_INPUT, [](Fixture &f) { f.target.local_movement(30, 0, f.now); f.target.local_movement(0, -30, f.now); });
    ends("quitting", GM_INPUT_LEAVE_ENDING, [](Fixture &f) { f.target.end(GM_INPUT_LEAVE_ENDING); });
    ends("a late message", 0u, [](Fixture &f) { f.move(5, 0, 1'500ms); });

    Fixture bumped;
    bumped.enter();
    for (int bump = 0; bump < 20; ++bump) {
        bumped.target.local_movement(10, 0, bumped.now);
        bumped.wait(600ms);
    }
    check(bumped.target.controlled(), "a bumped desk does not take over");
}

void test_keys() {
    Fixture f;
    f.enter();
    f.key(4u, true);
    f.wait(480ms);
    check(f.screen.presses == 1, "no repeat before the delay");
    f.wait(500ms);
    check(f.screen.presses >= 9 && f.screen.presses <= 12, "then at the user's rate");
    const int before = f.screen.presses;
    f.wait(800ms, false);
    check(f.screen.presses - before <= 8, "not while the other computer is quiet");
    f.alive();
    f.key(4u, false);
    check(f.screen.keys.empty(), "a release");
    f.key(0xE1u, true);
    const int shift = f.screen.presses;
    f.wait(900ms);
    check(f.screen.presses == shift, "Shift does not repeat");
    f.key(0xFFu, true);
    f.key(0xFFu, false);
    f.key(5u, false);
    check(f.screen.keys.size() == 1u, "an unknown key and a stray release do nothing");
}

void test_fine_scrolling() {
    const auto scroll = [](Fixture &f, int32_t vertical, int32_t horizontal = 0) {
        f.give(GM_INPUT_WHEEL, [&](gm_input_message &message) {
            message.state = GM_INPUT_SCROLL_FINE;
            message.wheel_vertical = vertical;
            message.wheel_horizontal = horizontal;
        });
    };
    const auto after = [&](uint32_t lines, int32_t step, int count) {
        Fixture f;
        f.screen.wheel_set = {lines, lines};
        f.enter();
        for (int index = 0; index < count; ++index) {
            scroll(f, step);
            scroll(f, 0, -step);
        }
        check(f.screen.even && f.screen.sideways == -f.screen.scrolled, "fine scrolling comes in steps of 30, the same both ways");
        return f.screen.scrolled;
    };
    check(after(3u, 7, 120) == 840, "at 3 lines nothing changes");
    check(after(10u, 10, 400) == 1'200, "at 10 lines it is 0.3 of the amount");
    check(after(10u, -1, 4'000) == -1'200, "however small the steps are");
    check(after(1u, 10, 12) == 360, "at 1 line it is 3 times the amount");
    check(after(0u, 10, 12) == 120 && after(0xFFFFFFFFu, 10, 12) == 120, "no lines or a page leave it alone");

    Fixture f;
    f.screen.wheel_set = {10u, 3u};
    f.enter();
    scroll(f, 90);
    check(f.screen.wheels == 0, "too little waits");
    scroll(f, -90);
    scroll(f, -10);
    check(f.screen.scrolled == -30, "turning round starts at once");
    scroll(f, -90);
    f.enter();
    scroll(f, -10);
    check(f.screen.scrolled == -30, "the rest ends with control");
    f.give(GM_INPUT_WHEEL, [](gm_input_message &message) { message.wheel_vertical = 120; });
    check(f.screen.scrolled == 90, "a real wheel follows the user's setting");
}

void test_broken_rules() {
    const auto throws = [](const std::string &what, const std::function<void(Fixture &)> &act) {
        Fixture f;
        f.enter();
        try {
            act(f);
        } catch (const std::exception &) {
            return;
        }
        check(false, what);
    };
    throws("a control number that does not rise", [](Fixture &f) { f.control = 0u; f.enter(); });
    throws("a number that belongs to this side", [](Fixture &f) { f.control = 3u; f.enter(); });
    throws("a control that was never asked for", [](Fixture &f) { f.control = 8u; f.move(1, 0); });
    throws("an accept", [](Fixture &f) { f.give(GM_INPUT_ACCEPT); });
    throws("a missing exit", [](Fixture &f) {
        gm_desk_message exit{};
        exit.number = 2u;
        exit.count = 2u;
        f.target.received_exit(exit);
    });
    Fixture old;
    old.enter();
    old.enter();
    old.control = 2u;
    old.move(70, 0);
    check(old.target.controlled() && old.screen.moved_x == 0, "an old control number is ignored");
}

// Nothing may be left down, whatever happens in whatever order.
void test_random() {
    std::mt19937 random(12u);
    const auto pick = [&](int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); };
    int visits = 0;
    for (int round = 0; round < 2'000; ++round) {
        Fixture f;
        for (int step = 0; step < 100; ++step) {
            switch (pick(12)) {
            case 0: f.enter(); visits += f.target.controlled() ? 1 : 0; break;
            case 1: f.screen.permitted = pick(5) != 0; break;
            case 2: f.screen.locked = pick(5) == 0; break;
            case 3: f.wait(std::chrono::milliseconds(pick(120) * 10), pick(2) == 0); break;
            case 4: f.target.local_movement(pick(50), pick(50), f.now); break;
            case 5: f.screen.held = pick(3) == 0; break;
            case 6: case 7: f.button(1u + static_cast<uint32_t>(pick(5)), pick(2) == 0); break;
            case 8: case 9: f.key(4u + static_cast<uint32_t>(pick(8)), pick(2) == 0); break;
            default: f.move(pick(900) - 300, pick(400) - 200); break;
            }
            f.target.tick(f.now);
            if (!f.target.controlled() && !(f.screen.buttons.empty() && f.screen.keys.empty())) {
                check(false, "something is still down in round " + std::to_string(round));
                return;
            }
        }
    }
    check(visits > 1'000, "the random test really takes control");
}

}

int main() {
    test_arrival();
    test_refusals();
    test_going_home();
    test_everything_is_released();
    test_keys();
    test_fine_scrolling();
    test_broken_rules();
    test_random();
    std::cout << (failures == 0 ? "all input target tests passed\n" : "input target tests failed\n");
    return failures == 0 ? 0 : 1;
}
