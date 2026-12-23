// The source's rules for taking and giving back the mouse. Nothing here touches the real one.

#include "input_source.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ghostmedia::win;
using std::chrono::milliseconds;

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

constexpr InputSource::Pointer kEdge{true, false, true, GM_INPUT_EDGE_RIGHT, {101u, GM_INPUT_EDGE_LEFT, 30'000u}};
constexpr InputSource::Pointer kClear{false, true, true};

struct Bench {
    explicit Bench(gm_input_edge edge = GM_INPUT_EDGE_RIGHT, bool client = true)
        : source(client, [this](const gm_input_message &message) {
              std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> bytes{};
              gm_input_message numbered = message;
              numbered.sequence = 1u;
              check(gm_input_encode_message(&numbered, gm_mut_bytes{bytes.data(), bytes.size()}) == GM_OK,
                    "every message can be encoded");
              sent.push_back(message);
          }) {
        at.edge = edge;
    }

    void wait(int ms) { now += milliseconds(ms); }
    void push(int times = 8, int x = 10, int y = 0) {
        for (int index = 0; index < times; ++index) {
            wait(8);
            source.moved(x, y, at, now);
        }
    }
    void reply(gm_input_kind kind, uint32_t state = 0u, uint32_t code = 0u, uint32_t control = 0u) {
        gm_input_message message{};
        message.kind = kind;
        message.control = control != 0u ? control : sent.back().control;
        message.state = state;
        message.code = code;
        if (kind == GM_INPUT_LEAVE && state == GM_INPUT_LEAVE_EDGE) {
            message.monitor = 101u;
            message.edge = GM_INPUT_EDGE_LEFT;
        }
        source.received(message, now);
    }
    void take() {
        push();
        check(!sent.empty() && sent.back().kind == GM_INPUT_ENTER, "the push asks for control");
        wait(5);
        reply(GM_INPUT_ACCEPT);
        check(source.controlling(), "accept gives control");
    }
    size_t count(gm_input_kind kind) const {
        size_t found = 0u;
        for (const auto &message : sent) {
            found += message.kind == static_cast<uint32_t>(kind) ? 1u : 0u;
        }
        return found;
    }
    bool ended(InputSource::End reason) {
        const auto end = source.take_ended();
        return end && end->reason == reason && !source.controlling();
    }

    InputSource::Pointer at = kEdge;
    std::vector<gm_input_message> sent;
    InputSource::Time now = InputSource::Time{} + std::chrono::hours(1);
    InputSource source;
};

void test_push() {
    Bench bench;
    bench.source.moved(5'000, 0, kEdge, bench.now);
    check(bench.sent.empty(), "a flick that reaches the edge stops there");
    bench.wait(5);
    bench.source.moved(39, 0, kEdge, bench.now);
    check(bench.sent.empty(), "39 counts are not enough");
    bench.wait(5);
    bench.source.moved(1, 0, kEdge, bench.now);
    check(bench.sent.size() == 1u && bench.sent[0].kind == GM_INPUT_ENTER && bench.sent[0].control == 1u &&
              bench.sent[0].monitor == 101u && bench.sent[0].state == GM_INPUT_EDGE_LEFT && bench.sent[0].code == 30'000u, "40 are");
    check(!bench.source.controlling(), "the mouse stays here until the answer");

    Bench slow;
    for (int index = 0; index < 200; ++index) {
        slow.wait(50);
        slow.source.moved(9, 0, kEdge, slow.now);
    }
    check(slow.sent.empty(), "slowly leaning on the edge does not cross");

    Bench along;
    along.push(100, 0, 30);
    check(along.sent.empty(), "moving along the edge does not cross");
    along.push(3, 9, 0);
    along.push(1, -1, 0);
    along.push(4, 9, 0);
    check(along.sent.empty(), "moving back starts the push again");

    Bench held;
    check(!held.source.button(1u, true, held.now), "a local click stays local");
    held.push(50);
    check(held.sent.empty(), "a drag does not cross");
    check(!held.source.button(1u, false, held.now), "nor does its release go anywhere");
    held.push();
    check(held.sent.size() == 1u, "it crosses once released");

    Bench game;
    for (int index = 0; index < 50; ++index) {
        game.wait(8);
        game.source.moved(50, 0, InputSource::Pointer{true, false, false}, game.now);
    }
    check(game.sent.empty(), "no crossing while an app holds the pointer");
}

void test_edges() {
    struct Case { gm_input_edge edge; int x; int y; };
    for (const Case &item : {Case{GM_INPUT_EDGE_LEFT, -10, 0}, Case{GM_INPUT_EDGE_RIGHT, 10, 0},
                             Case{GM_INPUT_EDGE_TOP, 0, -10}, Case{GM_INPUT_EDGE_BOTTOM, 0, 10}}) {
        Bench outward(item.edge);
        outward.push(8, item.x, item.y);
        check(outward.sent.size() == 1u && outward.sent[0].kind == GM_INPUT_ENTER, "each edge can be crossed");
        Bench inward(item.edge);
        inward.push(8, -item.x, -item.y);
        check(inward.sent.empty(), "but only outward");
    }
    Bench corner;
    corner.push(4, 9, 9);
    corner.at.edge = GM_INPUT_EDGE_BOTTOM;
    corner.push(3, 9, 9);
    check(corner.sent.empty(), "pushes against two edges do not add up");
    Bench server(GM_INPUT_EDGE_LEFT, false);
    server.push(8, -10, 0);
    check(server.sent.size() == 1u && server.sent[0].control == 2u, "the server's control numbers are even");
}

void test_control() {
    Bench bench;
    bench.push();
    bench.source.moved(700, 700, kEdge, bench.now);
    bench.reply(GM_INPUT_ACCEPT);
    bench.source.moved(3, -4, kEdge, bench.now);
    check(bench.sent.back().kind == GM_INPUT_MOVE && bench.sent.back().total_x == 3 && bench.sent.back().total_y == -4,
          "totals start when control does");
    bench.source.moved(10, 1, kEdge, bench.now);
    check(bench.sent.back().total_x == 13 && bench.sent.back().total_y == -3, "and add up");
    check(bench.source.button(1u, true, bench.now) && bench.sent.back().kind == GM_INPUT_BUTTON &&
              bench.sent.back().state == 1u && bench.sent.back().code == 1u && bench.sent.back().total_x == 13,
          "a click goes there with its position, and not to local apps");
    check(bench.source.button(1u, false, bench.now) && bench.sent.back().state == 0u, "so does its release");
    const size_t before = bench.sent.size();
    check(bench.source.wheel(-30'000, 120) && bench.sent.size() == before + 3u, "a huge scroll is split");
    int64_t vertical = 0, horizontal = 0;
    for (size_t index = before; index < bench.sent.size(); ++index) {
        vertical += bench.sent[index].wheel_vertical;
        horizontal += bench.sent[index].wheel_horizontal;
    }
    check(vertical == -30'000 && horizontal == 120, "without losing any");

    for (int index = 0; index < 3; ++index) {
        bench.source.moved(2'000'000'000, 0, kEdge, bench.now);
    }
    const uint32_t expected = 13u + 6'000'000'000ull % (1ull << 32u);
    check(static_cast<uint32_t>(bench.sent.back().total_x) == expected, "totals wrap");
    check(!Bench{}.source.wheel(120, 0), "scrolling stays here without control");
}

void test_return() {
    Bench bench;
    bench.take();
    bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 12'345u);
    const auto end = bench.source.take_ended();
    check(end && end->reason == InputSource::End::edge && end->from.monitor == 101u && end->from.edge == GM_INPUT_EDGE_LEFT && end->from.position == 12'345u && !bench.source.controlling(),
          "the edge brings it home at the matching place");
    check(!bench.source.take_ended(), "which is told once");
    bench.sent.clear();
    bench.push(50);
    check(bench.sent.empty(), "pushing on at once does not bounce back");
    bench.wait(150);
    bench.push();
    check(bench.sent.size() == 1u && bench.sent[0].control == 3u, "but half a second later it crosses again");

    Bench clear;
    clear.take();
    clear.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 1u);
    clear.sent.clear();
    clear.wait(8);
    clear.source.moved(-300, 0, kClear, clear.now);
    clear.push();
    check(clear.sent.size() == 1u, "so does moving away and coming back at once");
}

// Every way that control can end, with a button held.
void test_getting_home() {
    using End = InputSource::End;
    struct Case {
        const char *name;
        End reason;
        std::function<void(Bench &)> act;
    };
    const std::vector<Case> cases{
        {"lock here", End::locked, [](Bench &bench) { bench.source.release(End::locked, bench.now); }},
        {"connection lost", End::stopped, [](Bench &bench) { bench.source.release(End::stopped, bench.now); }},
        {"silence", End::silence, [](Bench &bench) { bench.wait(1'000); bench.source.tick(bench.now); }},
        {"permission", End::permission, [](Bench &bench) { bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_PERMISSION); }},
        {"lock there", End::locked, [](Bench &bench) { bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_LOCKED); }},
        {"used there", End::target_input, [](Bench &bench) { bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_LOCAL_INPUT); }},
        {"app ended there", End::target_ended, [](Bench &bench) { bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_ENDING); }},
    };
    for (const Case &item : cases) {
        const std::string name = item.name;
        Bench bench;
        bench.take();
        check(bench.source.button(1u, true, bench.now), "a button goes down there");
        item.act(bench);
        check(bench.ended(item.reason), name + ": control ends");
        const size_t before = bench.sent.size();
        check(bench.source.button(1u, false, bench.now) && bench.sent.size() == before,
              name + ": local apps don't see a release without its press");
        check(!bench.source.button(1u, true, bench.now) && !bench.source.button(1u, false, bench.now),
              name + ": the next click works here");
        bench.source.moved(50, 0, kClear, bench.now);
        check(bench.sent.size() == before, name + ": nothing more is sent");
    }

    Bench failing;
    bool broken = false;
    InputSource source(true, [&](const gm_input_message &) {
        if (broken) {
            throw std::runtime_error("send failed");
        }
    });
    for (int index = 0; index < 8; ++index) {
        source.moved(10, 0, kEdge, failing.now);
    }
    gm_input_message accept{};
    accept.kind = GM_INPUT_ACCEPT;
    accept.control = 1u;
    source.received(accept, failing.now);
    broken = true;
    try {
        source.release(End::stopped, failing.now);
    } catch (const std::exception &) {
    }
    check(!source.controlling(), "the mouse comes home even if sending fails");
}

void test_answers() {
    for (const uint32_t reason : {1u, 2u, 3u, 4u}) {
        Bench bench;
        bench.push();
        bench.reply(GM_INPUT_REFUSE, reason);
        check(!bench.source.controlling() && bench.source.take_refusal() == static_cast<gm_input_refusal>(reason),
              "a refusal leaves the mouse here and says why");
        bench.push(20);
        check(bench.sent.size() == 1u, "pushing on does not ask again at once");
    }
    Bench late;
    late.push();
    late.wait(300);
    late.source.tick(late.now);
    late.wait(50);
    late.reply(GM_INPUT_ACCEPT);
    check(!late.source.controlling() && late.sent.back().kind == GM_INPUT_LEAVE &&
              late.sent.back().state == GM_INPUT_LEAVE_TOO_LATE, "a late accept is handed back");

    Bench untimed;
    untimed.push();
    untimed.wait(301);
    untimed.reply(GM_INPUT_ACCEPT);
    check(!untimed.source.controlling() && untimed.sent.back().kind == GM_INPUT_LEAVE, "even if no tick came first");

    Bench clicked;
    clicked.push();
    check(!clicked.source.button(1u, true, clicked.now), "a click while waiting stays here");
    clicked.reply(GM_INPUT_ACCEPT);
    check(!clicked.source.controlling() && clicked.sent.back().kind == GM_INPUT_LEAVE, "and so does the mouse");

    Bench old;
    old.take();
    old.source.release(InputSource::End::stopped, old.now);
    old.wait(600);
    old.take();
    old.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 0u, 1u);
    check(old.source.controlling(), "a message about an earlier control is ignored");
}

void test_restart() {
    Bench bench;
    bench.take();
    bench.source.release(InputSource::End::stopped, bench.now);
    bench.source.restart();
    bench.wait(600);
    bench.push();
    check(bench.sent.back().kind == GM_INPUT_ENTER && bench.sent.back().control == 1u, "a new connection starts its numbers again");
    bench.reply(GM_INPUT_ACCEPT);
    check(bench.source.controlling(), "and works");
}

void test_alive() {
    Bench bench;
    bench.take();
    for (int index = 0; index < 100; ++index) {
        bench.wait(50);
        bench.source.tick(bench.now);
        gm_input_message alive{};
        alive.kind = GM_INPUT_ALIVE;
        alive.control = 1u;
        alive.time_us = 77u;
        bench.source.received(alive, bench.now);
        check(bench.sent.back().kind == GM_INPUT_ALIVE_REPLY && bench.sent.back().time_us == 77u, "alive is echoed");
    }
    check(bench.source.controlling() && bench.count(GM_INPUT_ALIVE) == 20u, "five quiet seconds stay connected");
    gm_input_message echo = bench.sent[bench.sent.size() - 2u];
    for (const auto &message : bench.sent) {
        if (message.kind == GM_INPUT_ALIVE) {
            echo = message;
        }
    }
    echo.kind = GM_INPUT_ALIVE_REPLY;
    bench.wait(7);
    bench.source.received(echo, bench.now);
    check(bench.source.round_trip() == std::chrono::microseconds(7'000), "the echo measures the delay");
    bench.wait(1'000);
    bench.reply(GM_INPUT_ALIVE);
    check(bench.ended(InputSource::End::silence), "a message after a second of silence is too late");
}

void test_violations() {
    const auto throws = [](const std::function<void(Bench &)> &act) {
        Bench bench;
        bench.take();
        try {
            act(bench);
        } catch (const std::exception &) {
            return true;
        }
        return false;
    };
    for (const gm_input_kind kind : {GM_INPUT_ENTER, GM_INPUT_MOVE, GM_INPUT_BUTTON, GM_INPUT_WHEEL, GM_INPUT_KEY}) {
        check(throws([kind](Bench &bench) { bench.reply(kind); }), "the target cannot send input");
    }
    check(throws([](Bench &bench) { bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 0u, 3u); }), "or name a future control");
    check(throws([](Bench &bench) { bench.reply(GM_INPUT_ACCEPT); }), "or accept twice");
    bool threw = false;
    try {
        Bench{}.reply(GM_INPUT_ACCEPT, 0u, 0u, 1u);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "or take control by itself");
}

void test_keys() {
    constexpr KeyUsage a{0x07u, 0x04u}, shift{0x07u, 0xE1u}, unknown{0u, 0x5Fu};
    Bench bench;
    check(!bench.source.key(a, true) && !bench.source.key(a, false) && bench.sent.empty(), "typing here stays here");
    bench.take();
    check(!bench.source.key(a, false) && bench.count(GM_INPUT_KEY) == 0u, "a key from before comes up here only");
    check(bench.source.key(shift, true) && bench.source.key(a, true) && bench.count(GM_INPUT_KEY) == 2u &&
              bench.sent.back().code == 0x04u && bench.sent.back().usage_page == 0x07u && bench.sent.back().state == 1u,
          "keys go there");
    check(bench.source.key(a, true) && bench.source.key(a, true) && bench.count(GM_INPUT_KEY) == 2u, "repeats do not");
    check(bench.source.key(a, false) && bench.sent.back().state == 0u && bench.count(GM_INPUT_KEY) == 3u, "the release does");
    check(bench.source.key(unknown, true) && bench.source.key(unknown, false) && bench.count(GM_INPUT_KEY) == 3u,
          "a key without a usage goes nowhere");
    bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 9u);
    const size_t before = bench.sent.size();
    check(bench.source.holds_keys() && bench.source.key(shift, true) && bench.source.key(shift, false) && !bench.source.holds_keys() &&
              bench.sent.size() == before, "a key held on the way home is seen nowhere until it is up");
    check(!bench.source.key(shift, true) && !bench.source.key(shift, false), "then it works here");

    Bench gone;
    gone.take();
    check(gone.source.key(a, true), "down there");
    gone.source.forget_keys();
    check(!gone.source.key(a, false), "a forgotten key is ordinary again");
}

void test_key_map() {
    const auto is = [](uint32_t virtual_key, uint32_t scan, bool extended, uint32_t page, uint32_t usage) {
        return key_usage(virtual_key, scan, extended) == KeyUsage{page, usage};
    };
    check(is('A', 0x1Eu, false, 7u, 0x04u) && is('Q', 0x1Eu, false, 7u, 0x04u), "the place of a key counts, not its letter");
    check(is('Z', 0x2Cu, false, 7u, 0x1Du) && is('1', 0x02u, false, 7u, 0x1Eu) && is('0', 0x0Bu, false, 7u, 0x27u) &&
              is('L', 0x26u, false, 7u, 0x0Fu) && is('M', 0x32u, false, 7u, 0x10u) && is('P', 0x19u, false, 7u, 0x13u), "letters and digits");
    check(is(0x0Du, 0x1Cu, false, 7u, 0x28u) && is(0x0Du, 0x1Cu, true, 7u, 0x58u) && is(0x20u, 0x39u, false, 7u, 0x2Cu) &&
              is(0x7Bu, 0x58u, false, 7u, 0x45u) && is(0x70u, 0x3Bu, false, 7u, 0x3Au), "Enter, Space and function keys");
    check(is(0xA2u, 0x1Du, false, 7u, 0xE0u) && is(0xA0u, 0x2Au, false, 7u, 0xE1u) && is(0xA4u, 0x38u, false, 7u, 0xE2u) &&
              is(0x5Bu, 0x5Bu, true, 7u, 0xE3u) && is(0xA3u, 0x1Du, true, 7u, 0xE4u) && is(0xA1u, 0x36u, true, 7u, 0xE5u) &&
              is(0xA5u, 0x38u, true, 7u, 0xE6u) && is(0x5Cu, 0x5Cu, true, 7u, 0xE7u), "left and right modifiers");
    check(is(0x25u, 0x4Bu, true, 7u, 0x50u) && is(0x64u, 0x4Bu, false, 7u, 0x5Cu) && is(0x90u, 0x45u, true, 7u, 0x53u) &&
              is(0x13u, 0x45u, false, 7u, 0x48u) && is(0x2Cu, 0x37u, true, 7u, 0x46u), "arrows, keypad, Num Lock, Pause, Print Screen");
    check(is(0xAFu, 0x30u, true, 0x0Cu, 0xE9u) && is(0xB3u, 0u, false, 0x0Cu, 0xCDu), "media keys, with a scan code or without");
    check(is(0xA2u, 0x21Du, false, 0u, 0u) && is(0xE7u, 0x61u, false, 0u, 0u) && is(0xFFu, 0x7Fu, true, 0u, 0u), "what is not a key");

    std::vector<KeyUsage> seen;
    for (uint32_t scan = 0u; scan < 0x200u; ++scan) {
        const KeyUsage key = key_usage(0u, scan & 0xFFu, scan >= 0x100u);
        if (key.page == 0u) {
            continue;
        }
        gm_input_message message{};
        message.struct_size = sizeof(message);
        message.abi_version = GM_ABI_VERSION;
        message.kind = GM_INPUT_KEY;
        message.control = message.sequence = 1u;
        message.code = key.usage;
        message.usage_page = key.page;
        std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> bytes{};
        check(gm_input_encode_message(&message, gm_mut_bytes{bytes.data(), bytes.size()}) == GM_OK, "every usage can be sent");
        // Print Screen has a second code while Alt is down.
        check(key.usage == 0x46u || std::find(seen.begin(), seen.end(), key) == seen.end(), "no two keys share a usage");
        seen.push_back(key);
        // And back: pressing it here must be that same key.
        const auto press = key_press(key);
        check(press && (key.usage == 0x46u || key.usage == 0x48u || key.usage == 0x53u ||
                        (press->virtual_key == 0u && press->scan_code == (scan & 0xFFu) && press->extended == (scan >= 0x100u)) ||
                        key_usage(press->virtual_key, press->scan_code, press->extended) == key),
              "every key can be pressed here");
    }
    for (const uint32_t media : {0xE2u, 0xE9u, 0xEAu, 0xB5u, 0xB6u, 0xB7u, 0xCDu}) {
        const auto press = key_press({0x0Cu, media});
        check(press && key_usage(press->virtual_key, 0u, true) == KeyUsage{0x0Cu, media}, "media keys, back");
    }
    check(!key_press({7u, 0xFFu}) && !key_press({7u, 0u}) && !key_press({0x0Cu, 1u}) && !key_press({0u, 'A'}), "no such key");
    check(seen.size() > 110u, "a full keyboard");
}

// Hands that never rest: whatever happens, no crossing follows a return within the delay.
void test_no_bouncing() {
    Bench bench;
    int visits = 0;
    InputSource::Time home{};
    for (int index = 0; index < 100'000; ++index) {
        bench.wait(4);
        bench.source.moved((index * 7919) % 61 - 20, (index * 104'729) % 41 - 20, kEdge, bench.now);
        bench.source.tick(bench.now);
        if (!bench.source.controlling() && !bench.sent.empty() && bench.sent.back().kind == GM_INPUT_ENTER) {
            check(bench.now - home >= milliseconds(500), "no bounce");
            bench.reply(GM_INPUT_ACCEPT);
            bench.reply(GM_INPUT_LEAVE, GM_INPUT_LEAVE_EDGE, 5u);
            bench.sent.clear();
            home = bench.now;
            ++visits;
        }
    }
    check(visits > 100, "it did cross");
}

}

int main() {
    test_push();
    test_edges();
    test_control();
    test_return();
    test_getting_home();
    test_answers();
    test_restart();
    test_alive();
    test_violations();
    test_keys();
    test_key_map();
    test_no_bouncing();
    if (failures == 0) {
        std::puts("all input source tests passed");
    }
    return failures == 0 ? 0 : 1;
}
