// The source's rules for taking and giving back the mouse. Nothing here touches the real one.

#include "input_source.h"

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

constexpr InputSource::Pointer kEdge{true, false, true, 30'000u};
constexpr InputSource::Pointer kClear{false, true, true, 0u};

struct Bench {
    explicit Bench(gm_input_edge edge = GM_INPUT_EDGE_RIGHT, bool client = true)
        : source(edge, client, [this](const gm_input_message &message) {
              std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> bytes{};
              gm_input_message numbered = message;
              numbered.sequence = 1u;
              check(gm_input_encode_message(&numbered, gm_mut_bytes{bytes.data(), bytes.size()}) == GM_OK,
                    "every message can be encoded");
              sent.push_back(message);
          }) {}

    void wait(int ms) { now += milliseconds(ms); }
    void push(int times = 8, int x = 10, int y = 0) {
        for (int index = 0; index < times; ++index) {
            wait(8);
            source.moved(x, y, kEdge, now);
        }
    }
    void reply(gm_input_kind kind, uint32_t state = 0u, uint32_t code = 0u, uint32_t control = 0u) {
        gm_input_message message{};
        message.kind = kind;
        message.control = control != 0u ? control : sent.back().control;
        message.state = state;
        message.code = code;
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
              bench.sent[0].state == GM_INPUT_EDGE_RIGHT && bench.sent[0].code == 30'000u, "40 are");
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
        game.source.moved(50, 0, InputSource::Pointer{true, false, false, 0u}, game.now);
    }
    check(game.sent.empty(), "no crossing while an app holds the pointer");
}

void test_edges() {
    struct Case { gm_input_edge edge; int x; int y; };
    for (const Case &item : {Case{GM_INPUT_EDGE_LEFT, -10, 0}, Case{GM_INPUT_EDGE_RIGHT, 10, 0},
                             Case{GM_INPUT_EDGE_TOP, 0, -10}, Case{GM_INPUT_EDGE_BOTTOM, 0, 10}}) {
        Bench outward(item.edge);
        outward.push(8, item.x, item.y);
        check(outward.sent.size() == 1u && outward.sent[0].state == static_cast<uint32_t>(item.edge), "each edge can be crossed");
        Bench inward(item.edge);
        inward.push(8, -item.x, -item.y);
        check(inward.sent.empty(), "but only outward");
    }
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
    check(end && end->reason == InputSource::End::edge && end->position == 12'345u && !bench.source.controlling(),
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
        {"shortcut", End::shortcut, [](Bench &bench) { bench.source.release(End::shortcut, bench.now); }},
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
    InputSource source(GM_INPUT_EDGE_RIGHT, true, [&](const gm_input_message &) {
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
        source.release(End::shortcut, failing.now);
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
    old.source.release(InputSource::End::shortcut, old.now);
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
    test_no_bouncing();
    if (failures == 0) {
        std::puts("all input source tests passed");
    }
    return failures == 0 ? 0 : 1;
}
