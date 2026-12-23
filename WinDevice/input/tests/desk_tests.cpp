// Two Desks that talk to each other, as the two computers do.

#include "desk.h"
#include "monitors.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <string>

using namespace ghostmedia::win;

namespace {

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

const std::vector<gm_monitor> kPc{{1u, 1u, 0, 0, 3840u, 2160u, 3840u, 2160u}, {2u, 0u, -1920, 0, 1920u, 1080u, 1920u, 1080u}};
const std::vector<gm_monitor> kMac{{101u, 1u, 0, 0, 1408u, 881u, 2408u, 1506u}};

struct Computer {
    Computer(bool client, std::vector<gm_monitor> monitors, std::optional<gm_desk_place> saved = {})
        : desk(client, saved, [this](const gm_desk_message &message) {
              gm_desk_message numbered = message;
              numbered.sequence = 1u;
              std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> bytes{};
              check(gm_desk_encode_message(&numbered, gm_mut_bytes{bytes.data(), bytes.size()}) == GM_OK, "every message can be sent");
              out.push_back(message);
          }, [this](const gm_desk_place &place) { saves.push_back(place); }) {
        desk.set_own(std::move(monitors));
    }
    std::deque<gm_desk_message> out;
    std::vector<gm_desk_place> saves;
    std::vector<gm_desk_exit> exits; // The last complete list that it was sent.
    Desk desk;
};

void deliver(Computer &from, Computer &to) {
    const gm_desk_message message = from.out.front();
    from.out.pop_front();
    if (message.kind == GM_INPUT_EXIT) {
        if (message.number <= 1u) {
            to.exits.clear();
        }
        if (message.number != 0u) {
            to.exits.push_back(message.exit);
        }
    }
    to.desk.received(message);
}

void settle(Computer &a, Computer &b) {
    for (int turn = 0; turn < 200 && !(a.out.empty() && b.out.empty()); ++turn) {
        if (!a.out.empty()) {
            deliver(a, b);
        }
        if (!b.out.empty()) {
            deliver(b, a);
        }
    }
    check(a.out.empty() && b.out.empty(), "they do not talk forever");
}

void connect(Computer &a, Computer &b) {
    a.out.clear();
    b.out.clear();
    a.desk.connect();
    b.desk.connect();
    settle(a, b);
}

bool agree(const Computer &a, const Computer &b) {
    const auto mine = a.desk.place();
    const auto its = b.desk.place();
    gm_desk_place flipped{};
    return mine && its && gm_desk_flip_place(&*its, &flipped) == GM_OK && flipped.revision == mine->revision &&
           flipped.edge == mine->edge && flipped.monitor == mine->monitor && flipped.other_monitor == mine->other_monitor &&
           flipped.offset == mine->offset;
}

void test_first_time() {
    Computer pc(true, kPc), mac(false, kMac);
    check(!pc.desk.beyond(1u, GM_INPUT_EDGE_RIGHT, 5u), "no edge leads anywhere without a connection");
    connect(pc, mac);
    check(agree(pc, mac) && pc.saves.empty() && mac.saves.empty(), "both start the same way, and nothing is saved");
    const auto there = pc.desk.beyond(1u, GM_INPUT_EDGE_RIGHT, 30'000u);
    check(there && there->monitor == 101u && there->edge == GM_INPUT_EDGE_LEFT && there->position == 30'000u, "the right edge leads there");
    const auto home = pc.desk.home(101u, GM_INPUT_EDGE_LEFT, 30'000u);
    check(home && home->monitor == 1u && home->edge == GM_INPUT_EDGE_RIGHT && home->position == 30'000u, "and back");
    check(!pc.desk.beyond(2u, GM_INPUT_EDGE_LEFT, 5u) && !pc.desk.beyond(1u, GM_INPUT_EDGE_LEFT, 5u), "no other edge does");
    check(!pc.desk.home(999u, GM_INPUT_EDGE_LEFT, 5u), "an unknown monitor leads nowhere");
    check(mac.exits.size() == 1u && mac.exits[0].monitor == 101u && mac.exits[0].edge == GM_INPUT_EDGE_LEFT && mac.exits[0].first == 0u &&
              mac.exits[0].last == 65'535u, "the target knows its exit");
    pc.desk.disconnect();
    check(!pc.desk.beyond(1u, GM_INPUT_EDGE_RIGHT, 5u), "a lost connection closes the edge");
}

void test_arranging() {
    Computer pc(true, kPc), mac(false, kMac);
    connect(pc, mac);
    pc.desk.arrange(gm_desk_place{0u, GM_INPUT_EDGE_LEFT, 2u, 101u, 100});
    settle(pc, mac);
    check(agree(pc, mac) && pc.desk.place()->revision == 1u && mac.saves.size() == 1u, "a change here shows there");
    check(pc.desk.beyond(2u, GM_INPUT_EDGE_LEFT, 5u) && !pc.desk.beyond(1u, GM_INPUT_EDGE_RIGHT, 5u), "and moves the crossing");
    check(mac.exits.size() == 1u && mac.exits[0].edge == GM_INPUT_EDGE_RIGHT, "and the exit");
    mac.desk.arrange(gm_desk_place{0u, GM_INPUT_EDGE_BOTTOM, 101u, 1u, 0});
    settle(pc, mac);
    check(agree(pc, mac) && pc.desk.place()->edge == GM_INPUT_EDGE_TOP && pc.desk.place()->revision == 2u, "so does a change there");

    // Both users drag at once.
    pc.desk.arrange(gm_desk_place{0u, GM_INPUT_EDGE_LEFT, 2u, 101u, 0});
    mac.desk.arrange(gm_desk_place{0u, GM_INPUT_EDGE_LEFT, 101u, 1u, 0});
    settle(pc, mac);
    check(agree(pc, mac) && pc.desk.place()->edge == GM_INPUT_EDGE_LEFT, "the client's counts, on both");

    // A drag while apart, then a new connection.
    pc.desk.disconnect();
    mac.desk.disconnect();
    mac.desk.arrange(gm_desk_place{0u, GM_INPUT_EDGE_TOP, 101u, 1u, 7});
    connect(pc, mac);
    check(agree(pc, mac) && pc.desk.place()->edge == GM_INPUT_EDGE_BOTTOM, "the newer one counts after a break");

    // One of them was installed again.
    Computer fresh(true, kPc);
    connect(fresh, mac);
    check(agree(fresh, mac) && fresh.saves.size() == 1u && fresh.desk.place()->edge == GM_INPUT_EDGE_BOTTOM, "a new installation learns it");
    Computer restarted(true, kPc, fresh.saves.back());
    Computer new_mac(false, kMac);
    connect(restarted, new_mac);
    check(agree(restarted, new_mac) && new_mac.saves.size() == 1u, "and a saved one is sent on");
}

void test_plugging() {
    Computer pc(true, kPc, gm_desk_place{3u, GM_INPUT_EDGE_LEFT, 2u, 101u, 0}), mac(false, kMac);
    connect(pc, mac);
    check(pc.desk.beyond(2u, GM_INPUT_EDGE_LEFT, 5u).has_value(), "it stands at the second monitor");
    pc.desk.set_own({kPc[0]});
    settle(pc, mac);
    check(pc.desk.beyond(1u, GM_INPUT_EDGE_LEFT, 5u).has_value() && pc.saves.empty() && agree(pc, mac), "unplugged, the next one is used");
    pc.desk.set_own({});
    check(pc.desk.own().size() == 1u && pc.out.empty(), "monitors that sleep change nothing");
    pc.desk.set_own(kPc);
    settle(pc, mac);
    check(pc.desk.beyond(2u, GM_INPUT_EDGE_LEFT, 5u) && !pc.desk.beyond(1u, GM_INPUT_EDGE_LEFT, 5u), "plugged in again, it is as before");
    pc.desk.set_own(kPc);
    check(pc.out.empty(), "the same list is not sent twice");
}

void test_violations() {
    const auto throws = [](std::vector<gm_desk_message> messages) {
        Computer pc(true, kPc);
        pc.desk.connect();
        try {
            for (const gm_desk_message &message : messages) {
                pc.desk.received(message);
            }
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    };
    const auto monitor = [](uint32_t number, uint32_t count, gm_monitor value) {
        gm_desk_message message{};
        message.kind = GM_INPUT_MONITOR;
        message.number = number;
        message.count = count;
        message.monitor = value;
        return message;
    };
    check(throws({monitor(2u, 2u, kPc[1])}), "a list without its beginning");
    check(throws({monitor(1u, 3u, kPc[0]), monitor(3u, 3u, kPc[1])}), "a list with a hole");
    check(throws({monitor(1u, 2u, kPc[0]), monitor(2u, 2u, kPc[0])}), "the same monitor twice");
    check(throws({monitor(1u, 1u, kPc[1])}), "no main monitor");
    check(!throws({monitor(1u, 2u, kPc[0]), monitor(1u, 1u, kMac[0])}), "a list may start again");
}

void test_ids() {
    const auto ids = monitor_ids({L"one", L"two", L"one"});
    check(ids[0] != 0u && ids[0] != ids[1] && ids[0] != ids[2] && ids[1] != ids[2], "every monitor has its own ID");
    const auto swapped = monitor_ids({L"two", L"one"});
    check(swapped[0] == ids[1] && swapped[1] == ids[0], "which does not depend on the order");
    // As the app does. Otherwise Windows gives sizes divided by the scale.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto monitors = read_monitors();
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!monitors.empty() && GetMonitorInfoW(MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY), &info) &&
        EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
        check(monitors[0].pixel_width == mode.dmPelsWidth && monitors[0].pixel_height == mode.dmPelsHeight, "sizes are in real pixels");
    }
    if (!monitors.empty()) { // A build server may have none.
        check(gm_desk_validate_monitors(monitors.data(), monitors.size()) == GM_OK, "this computer's own list is valid");
        for (const gm_monitor &m : monitors) {
            std::printf("  monitor %08x%s: %u x %u at %d, %d\n", m.id, m.main != 0u ? " (main)" : "", m.pixel_width, m.pixel_height, m.x, m.y);
        }
    }
}

}

int main() {
    test_first_time();
    test_arranging();
    test_plugging();
    test_violations();
    test_ids();
    if (failures == 0) {
        std::puts("all desk tests passed");
    }
    return failures == 0 ? 0 : 1;
}
