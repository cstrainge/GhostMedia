#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        if (++failures <= 40) {
            std::fprintf(stderr, "FAILED: %s\n", what);
        }
    }
}

using Monitors = std::vector<gm_monitor>;
using Crossings = std::vector<gm_desk_crossing>;

gm_monitor monitor(uint32_t id, int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t percent = 100u) {
    return gm_monitor{id, id % 100u == 1u ? 1u : 0u, x, y, width, height, width * percent / 100u, height * percent / 100u};
}

struct Layout {
    std::vector<gm_desk_rect> own;
    std::vector<gm_desk_rect> other;
};

Layout layout(const Monitors &own, const Monitors &other, const gm_desk_place &place) {
    Layout result{std::vector<gm_desk_rect>(own.size()), std::vector<gm_desk_rect>(other.size())};
    check(gm_desk_layout(own.data(), own.size(), other.data(), other.size(), &place, result.own.data(), result.other.data()) == GM_OK,
          "it can be drawn");
    return result;
}

Crossings crossings(const Monitors &own, const Monitors &other, const gm_desk_place &place) {
    Crossings result(GM_MAX_DESK_EXITS);
    size_t count = 0u;
    check(gm_desk_crossings(own.data(), own.size(), other.data(), other.size(), &place, result.data(), result.size(), &count) == GM_OK,
          "it has crossings");
    result.resize(count);
    return result;
}

gm_desk_place flip(const gm_desk_place &place) {
    gm_desk_place result{};
    check(gm_desk_flip_place(&place, &result) == GM_OK, "a place can be flipped");
    return result;
}

bool at(const gm_desk_rect &rect, int32_t x, int32_t y, uint32_t width, uint32_t height) {
    return rect.x == x && rect.y == y && rect.width == width && rect.height == height;
}

bool is(const gm_desk_crossing &c, uint32_t from, uint32_t edge, uint32_t first, uint32_t last, uint32_t to, uint32_t to_first,
        uint32_t to_last) {
    return c.monitor == from && c.edge == edge && c.first == first && c.last == last && c.to_monitor == to && c.to_first == to_first &&
           c.to_last == to_last;
}

bool overlap(const gm_desk_rect &a, const gm_desk_rect &b) {
    const auto apart = [](int64_t x, uint32_t width, int64_t other, uint32_t other_width) {
        return x + width <= other || other + other_width <= x;
    };
    return !apart(a.x, a.width, b.x, b.width) && !apart(a.y, a.height, b.y, b.height);
}

const Monitors kPc{monitor(1u, 0, 0, 3840u, 2160u)};
const Monitors kMac{gm_monitor{101u, 1u, 0, 0, 1408u, 881u, 2408u, 1506u}};

void test_two_monitors() {
    gm_desk_place place{};
    check(gm_desk_default_place(kPc.data(), 1u, kMac.data(), 1u, 1u, &place) == GM_OK && place.edge == GM_INPUT_EDGE_RIGHT &&
              place.monitor == 1u && place.other_monitor == 101u && place.offset == 0 && place.revision == 0u,
          "the server starts on the client's right");
    gm_desk_place there{};
    check(gm_desk_default_place(kMac.data(), 1u, kPc.data(), 1u, 0u, &there) == GM_OK && there.edge == GM_INPUT_EDGE_LEFT &&
              there.monitor == 101u && there.other_monitor == 1u, "and the server agrees");
    const Layout drawn = layout(kPc, kMac, place);
    check(at(drawn.own[0], 0, 0, 3840u, 2160u) && at(drawn.other[0], 3840, 0, 2408u, 1506u), "both are drawn in real pixels");
    auto ways = crossings(kPc, kMac, place);
    check(ways.size() == 1u && is(ways[0], 1u, GM_INPUT_EDGE_RIGHT, 0u, 65535u, 101u, 0u, 65535u) &&
              ways[0].to_edge == GM_INPUT_EDGE_LEFT, "the whole edge leads to the whole edge");
    gm_desk_arrival arrival{};
    for (const uint32_t position : {0u, 1u, 32768u, 65535u}) {
        check(gm_desk_cross(ways.data(), ways.size(), 1u, GM_INPUT_EDGE_RIGHT, position, &arrival) == GM_OK && arrival.monitor == 101u &&
                  arrival.edge == GM_INPUT_EDGE_LEFT && arrival.position == position, "each position has its own");
    }
    check(gm_desk_cross(ways.data(), ways.size(), 1u, GM_INPUT_EDGE_LEFT, 5u, &arrival) == GM_OK && arrival.monitor == 0u,
          "nothing is beyond the other edge");
    ways = crossings(kMac, kPc, flip(place));
    check(ways.size() == 1u && is(ways[0], 101u, GM_INPUT_EDGE_LEFT, 0u, 65535u, 1u, 0u, 65535u), "and back");
}

void test_several_monitors() {
    // Two beyond one edge, with a gap of 200 pixels between them.
    const Monitors two{monitor(101u, 0, 0, 1000u, 800u), monitor(102u, 0, 1000, 1000u, 800u)};
    const Monitors tall{monitor(1u, 0, 0, 1000u, 1800u)};
    gm_desk_place place{1u, GM_INPUT_EDGE_RIGHT, 1u, 101u, 0};
    auto ways = crossings(tall, two, place);
    // They do not touch each other, so the second is drawn directly below the first.
    check(ways.size() == 2u && ways[0].first == 0u && ways[0].last + 1u == ways[1].first && ways[1].last == 65535u,
          "two neighbours share the edge without a dead spot");

    // This computer's own second monitor takes the upper part of the edge.
    const Monitors own{monitor(1u, 0, 0, 1000u, 1000u), monitor(2u, 1000, 0, 500u, 500u)};
    place = gm_desk_place{1u, GM_INPUT_EDGE_RIGHT, 2u, 101u, 0};
    const Monitors one{monitor(101u, 0, 0, 800u, 500u)};
    ways = crossings(own, one, place);
    check(ways.size() == 1u && ways[0].monitor == 2u && ways[0].edge == GM_INPUT_EDGE_RIGHT, "only its outer monitor leads there");
    place = gm_desk_place{1u, GM_INPUT_EDGE_RIGHT, 1u, 101u, 500};
    ways = crossings(own, one, place);
    check(std::any_of(ways.begin(), ways.end(), [](const gm_desk_crossing &c) { return is(c, 1u, GM_INPUT_EDGE_RIGHT, 32768u, 65535u, 101u, c.to_first, 65535u); }),
          "the free half of an edge leads there");
    check(std::any_of(ways.begin(), ways.end(), [](const gm_desk_crossing &c) { return c.monitor == 2u && c.edge == GM_INPUT_EDGE_BOTTOM; }),
          "and so does the monitor above it");

    // Different scale factors: the neighbours still touch.
    const Monitors mixed{monitor(1u, 0, 0, 1920u, 1080u, 200u), monitor(2u, 1920, 0, 1920u, 1080u), monitor(3u, -1280, 0, 1280u, 720u, 150u)};
    const Layout drawn = layout(mixed, one, gm_desk_place{1u, GM_INPUT_EDGE_BOTTOM, 1u, 101u, 0});
    check(at(drawn.own[0], 0, 0, 3840u, 2160u) && at(drawn.own[1], 3840, 0, 1920u, 1080u) && at(drawn.own[2], -1920, 0, 1920u, 1080u) &&
              at(drawn.other[0], 0, 2160, 800u, 500u), "mixed scale factors keep their neighbours");
}

void test_missing() {
    const Monitors two{monitor(1u, 0, 0, 1920u, 1080u), monitor(2u, 1920, 0, 1920u, 1080u)};
    const gm_desk_place place{4u, GM_INPUT_EDGE_RIGHT, 2u, 101u, 100};
    auto ways = crossings(two, kMac, place);
    check(ways.size() == 1u && ways[0].monitor == 2u, "it stands at the second monitor");
    const Monitors one{two[0]};
    ways = crossings(one, kMac, place);
    check(ways.size() == 1u && ways[0].monitor == 1u && ways[0].edge == GM_INPUT_EDGE_RIGHT, "unplugged, the same side of the first is used");
    const gm_desk_place far{4u, GM_INPUT_EDGE_RIGHT, 1u, 101u, 5000};
    ways = crossings(one, kMac, far);
    check(ways.size() == 1u && ways[0].monitor == 1u, "one that no longer touches is attached again");
}

void test_drop() {
    gm_desk_place place{};
    const auto drop = [&](int32_t x, int32_t y) {
        check(gm_desk_drop(kPc.data(), 1u, kMac.data(), 1u, x, y, 6u, &place) == GM_OK && place.revision == 6u, "it lands somewhere");
        return place;
    };
    drop(4000, 300);
    check(place.edge == GM_INPUT_EDGE_RIGHT && place.offset == 300, "it snaps to the right edge");
    drop(-2500, 20);
    check(place.edge == GM_INPUT_EDGE_LEFT && place.offset == 0, "tops that are nearly level become level");
    drop(3900, 2160 - 1506 + 30);
    check(place.edge == GM_INPUT_EDGE_RIGHT && place.offset == 2160 - 1506, "and so do bottoms");
    drop(700, -1600);
    check(place.edge == GM_INPUT_EDGE_TOP && place.offset == 700, "it snaps to the top");
    drop(700, 1900);
    check(place.edge == GM_INPUT_EDGE_BOTTOM, "dropped on the lower part, it goes below");
    check(gm_desk_drop(kPc.data(), 1u, kMac.data(), 1u, INT32_MAX, 0, 6u, &place) == GM_BAD_ARGUMENT, "but not absurdly far away");
}

// Every arrangement must be the same from both sides, without overlaps or doubtful edges.
void test_random() {
    std::mt19937 random(20261222u);
    const auto pick = [&](int64_t low, int64_t high) {
        return low + static_cast<int64_t>(random() % static_cast<uint32_t>(high - low + 1));
    };
    size_t most = 0u;
    for (int round = 0; round < 20000; ++round) {
        const bool mixed = round % 2 != 0;
        const int64_t grid = round % 4 < 2 ? 400 : 1; // On a grid, many share one edge.
        const size_t largest = round % 50 == 0 ? GM_MAX_MONITORS : 4u;
        const auto computer = [&](uint32_t first) {
            Monitors list;
            const auto wanted = static_cast<size_t>(pick(1, static_cast<int64_t>(largest)));
            for (int attempt = 0; attempt < 400 && list.size() < wanted; ++attempt) {
                const auto snap = [grid](int64_t value) { return static_cast<int32_t>(value / grid * grid); };
                const auto width = static_cast<uint32_t>(snap(pick(400, grid > 1 ? 1200 : 4000)));
                const auto height = static_cast<uint32_t>(snap(pick(400, grid > 1 ? 1200 : 3000)));
                gm_monitor next = monitor(first + static_cast<uint32_t>(list.size()), 0, 0, width, height,
                                          mixed ? static_cast<uint32_t>(100 + 25 * pick(0, 8)) : 100u);
                if (!list.empty()) {
                    const gm_monitor &by = list[static_cast<size_t>(pick(0, static_cast<int64_t>(list.size()) - 1))];
                    const int64_t side = pick(0, 3);
                    next.x = side == 0   ? by.x - static_cast<int32_t>(width)
                             : side == 1 ? by.x + static_cast<int32_t>(by.width)
                                         : by.x + snap(pick(1 - static_cast<int64_t>(width), by.width - 1));
                    next.y = side == 2   ? by.y - static_cast<int32_t>(height)
                             : side == 3 ? by.y + static_cast<int32_t>(by.height)
                                         : by.y + snap(pick(1 - static_cast<int64_t>(height), by.height - 1));
                }
                const gm_desk_rect rect{next.x, next.y, width, height};
                if (std::none_of(list.begin(), list.end(),
                                 [&](const gm_monitor &m) { return overlap(rect, gm_desk_rect{m.x, m.y, m.width, m.height}); })) {
                    list.push_back(next);
                }
            }
            return list;
        };
        const Monitors own = computer(1u);
        const Monitors other = computer(101u);
        gm_desk_place place{static_cast<uint32_t>(round), static_cast<uint32_t>(pick(1, 4)), static_cast<uint32_t>(pick(1, 5)),
                            static_cast<uint32_t>(pick(101, 105)), static_cast<int32_t>(pick(-6000, 6000))};
        const bool dropped = round % 3 == 0;
        if (dropped) {
            check(gm_desk_drop(own.data(), own.size(), other.data(), other.size(), static_cast<int32_t>(pick(-20000, 20000)),
                               static_cast<int32_t>(pick(-20000, 20000)), 1u, &place) == GM_OK, "every drop lands");
        }
        const Layout here = layout(own, other, place);
        const Layout there = layout(other, own, flip(place));
        std::vector<gm_desk_rect> all = here.own;
        all.insert(all.end(), here.other.begin(), here.other.end());
        for (size_t a = 0u; a < all.size(); ++a) {
            for (size_t b = 0u; b < a; ++b) {
                check(!overlap(all[a], all[b]), "no monitors overlap");
            }
        }
        const int64_t dx = static_cast<int64_t>(there.other[0].x) - here.own[0].x;
        const int64_t dy = static_cast<int64_t>(there.other[0].y) - here.own[0].y;
        for (size_t index = 0u; index < other.size(); ++index) {
            check(there.own[index].x == here.other[index].x + dx && there.own[index].y == here.other[index].y + dy,
                  "both computers draw the same desk");
        }
        const Crossings out = crossings(own, other, place);
        const Crossings back = crossings(other, own, flip(place));
        most = std::max({most, out.size(), back.size()});
        check(!dropped || mixed || (!out.empty() && !back.empty()), "a dropped computer can be reached");
        for (const Crossings *ways : {&out, &back}) {
            for (size_t a = 0u; a < ways->size(); ++a) {
                const gm_desk_crossing &c = (*ways)[a];
                check(c.first <= c.last && c.last <= 65535u && c.to_first <= c.to_last && c.to_last <= 65535u, "positions are in range");
                for (size_t b = 0u; b < a; ++b) {
                    const gm_desk_crossing &d = (*ways)[b];
                    check(c.monitor != d.monitor || c.edge != d.edge || c.last < d.first || d.last < c.first, "exits do not overlap");
                }
            }
        }
        if (own.size() == 1u && other.size() == 1u) {
            check(out.size() == 1u && back.size() == 1u && out[0].first == 0u && out[0].last == 65535u, "one of each always connects");
        }
    }
    std::printf("most crossings: %zu\n", most);
    check(most > 4u, "several monitors shared an edge");
}

void test_invalid() {
    const auto valid = [](const Monitors &list) { return gm_desk_validate_monitors(list.data(), list.size()) == GM_OK; };
    check(valid(kPc) && valid(kMac), "ordinary lists");
    check(gm_desk_validate_monitors(kPc.data(), 0u) == GM_BAD_ARGUMENT, "an empty list");
    check(!valid({kPc[0], kPc[0]}), "the same ID twice");
    check(!valid({monitor(2u, 0, 0, 100u, 100u)}), "no main monitor");
    check(!valid({monitor(1u, 0, 0, 0u, 100u)}), "no width");
    check(!valid({gm_monitor{1u, 1u, 0, 0, 100u, 100u, 100u, 10000u}}), "an absurd scale");
    check(!valid({monitor(1u, GM_MONITOR_MAX_POSITION + 1, 0, 100u, 100u)}), "too far away");
    gm_desk_place place{1u, 0u, 1u, 101u, 0};
    check(gm_desk_validate_place(&place) == GM_BAD_ARGUMENT, "no edge");
    place.edge = GM_INPUT_EDGE_TOP;
    size_t count = 9u;
    check(gm_desk_crossings(kPc.data(), 1u, kMac.data(), 1u, &place, nullptr, 0u, &count) == GM_BUFFER_TOO_SMALL && count == 0u, "no room");
}

using Wire = std::array<uint8_t, GM_INPUT_MESSAGE_BYTES>;

gm_desk_message make(uint32_t kind, uint32_t number = 0u, uint32_t count = 0u) {
    gm_desk_message m{};
    m.struct_size = sizeof(m);
    m.abi_version = GM_ABI_VERSION;
    m.kind = kind;
    m.sequence = 0x05060708u;
    m.number = number;
    m.count = count;
    return m;
}

gm_status encode(const gm_desk_message &m, Wire &wire) { return gm_desk_encode_message(&m, gm_mut_bytes{wire.data(), wire.size()}); }

gm_status decode(const Wire &wire, gm_desk_message &m) {
    m = {};
    m.struct_size = sizeof(m);
    return gm_desk_decode_message(gm_bytes{wire.data(), wire.size()}, &m);
}

void test_messages() {
    Wire wire{};
    gm_desk_message back{};
    auto m = make(GM_INPUT_MONITOR, 2u, 3u);
    m.monitor = gm_monitor{0x01020304u, 1u, -2, 0x0A0B, 0x0C0Du, 0x0E0Fu, 0x1011u, 0x1213u};
    const Wire expected_monitor = {11, 1, 2, 3, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0xFF, 0xFF, 0xFE,
                                   0, 0, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13};
    check(encode(m, wire) == GM_OK && wire == expected_monitor, "a monitor's bytes are as documented");
    check(decode(wire, back) == GM_OK && back.number == 2u && back.count == 3u && back.monitor.x == -2 && back.monitor.pixel_height == 0x1213u,
          "and it comes back");
    gm_input_message input{};
    input.struct_size = sizeof(input);
    check(gm_input_decode_message(gm_bytes{wire.data(), wire.size()}, &input) == GM_BAD_MESSAGE, "it is not an input message");
    m.number = 4u;
    check(encode(m, wire) == GM_BAD_ARGUMENT, "a number past the end of its list");
    m = make(GM_INPUT_MONITOR, 1u, GM_MAX_MONITORS + 1u);
    m.monitor = kPc[0];
    check(encode(m, wire) == GM_BAD_ARGUMENT, "too many monitors");

    m = make(GM_INPUT_EXIT, 1u, GM_MAX_DESK_EXITS);
    m.exit = gm_desk_exit{GM_INPUT_EDGE_LEFT, 0x01020304u, 0x0A0Bu, 0xFFFFu};
    const Wire expected_exit = {12, 1, 1, 64, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0x0A, 0x0B, 0xFF, 0xFF};
    check(encode(m, wire) == GM_OK && wire == expected_exit, "an exit's bytes are as documented");
    m.exit.first = 0x10000u;
    check(encode(m, wire) == GM_BAD_ARGUMENT, "an exit that ends before it starts");
    m = make(GM_INPUT_EXIT);
    check(encode(m, wire) == GM_OK && decode(wire, back) == GM_OK && back.count == 0u, "no exits");
    m.exit.monitor = 1u;
    check(encode(m, wire) == GM_BAD_ARGUMENT, "no exits, but a monitor");

    m = make(GM_INPUT_PLACE);
    check(encode(m, wire) == GM_OK && decode(wire, back) == GM_OK && back.place.edge == 0u, "not placed");
    m.place = gm_desk_place{0x11121314u, GM_INPUT_EDGE_BOTTOM, 0x01020304u, 0x21222324u, -2};
    const Wire expected_place = {13, 4, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0xFF, 0xFF, 0xFE, 0x11, 0x12, 0x13, 0x14, 0x21, 0x22, 0x23, 0x24};
    check(encode(m, wire) == GM_OK && wire == expected_place, "a place's bytes are as documented");
    check(decode(wire, back) == GM_OK && back.place.offset == -2 && back.place.other_monitor == 0x21222324u, "and it comes back");
    m.sequence = 0u;
    check(encode(m, wire) == GM_BAD_ARGUMENT, "sequence 0");
    check(encode(make(GM_INPUT_MOVE), wire) == GM_BAD_ARGUMENT, "another kind");

    // Whatever arrives is either rejected or encodes to the same bytes again.
    std::mt19937 random(7u);
    size_t accepted = 0u;
    for (int round = 0; round < 200000; ++round) {
        Wire noise{};
        for (uint8_t &byte : noise) {
            byte = random() % 3u == 0u ? static_cast<uint8_t>(random()) : uint8_t{0};
        }
        noise[0] = static_cast<uint8_t>(10u + random() % 5u);
        noise[1] = static_cast<uint8_t>(random() % 6u);
        Wire again{};
        if (decode(noise, back) == GM_OK) {
            ++accepted;
            check(encode(back, again) == GM_OK && again == noise, "an accepted message is unambiguous");
        } else {
            check(back.kind == 0u && back.monitor.id == 0u, "a rejected one leaves nothing behind");
        }
    }
    check(accepted > 100u, "the noise reached the accepted cases");
}
}

int main() {
    test_two_monitors();
    test_several_monitors();
    test_missing();
    test_drop();
    test_invalid();
    test_messages();
    test_random();
    if (failures == 0) {
        std::puts("all desk tests passed");
    }
    return failures == 0 ? 0 : 1;
}
