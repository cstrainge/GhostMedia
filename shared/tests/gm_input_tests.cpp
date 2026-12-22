#include <ghostmedia/gm_core.h>

#include <array>
#include <cstdio>
#include <cstring>

namespace {
int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", what);
        ++failures;
    }
}

using Wire = std::array<uint8_t, GM_INPUT_MESSAGE_BYTES>;

gm_input_message make(uint32_t kind) {
    gm_input_message m{};
    m.struct_size = sizeof(m);
    m.abi_version = GM_ABI_VERSION;
    m.kind = kind;
    m.control = 7u;
    m.sequence = 9u;
    return m;
}

gm_status encode(const gm_input_message &m, Wire &wire) {
    return gm_input_encode_message(&m, gm_mut_bytes{wire.data(), wire.size()});
}

gm_status decode(const Wire &wire, gm_input_message &m) {
    m = {};
    m.struct_size = sizeof(m);
    return gm_input_decode_message(gm_bytes{wire.data(), wire.size()}, &m);
}

void round_trip(const gm_input_message &m, const char *what) {
    Wire wire{};
    gm_input_message back{};
    check(encode(m, wire) == GM_OK && decode(wire, back) == GM_OK, what);
    check(back.kind == m.kind && back.control == m.control && back.sequence == m.sequence && back.state == m.state &&
              back.code == m.code && back.usage_page == m.usage_page && back.total_x == m.total_x && back.total_y == m.total_y &&
              back.wheel_vertical == m.wheel_vertical && back.wheel_horizontal == m.wheel_horizontal && back.time_us == m.time_us,
          what);
}

void rejected(const gm_input_message &m, const char *what) {
    Wire wire{};
    check(encode(m, wire) == GM_BAD_ARGUMENT, what);
}

void test_messages() {
    auto m = make(GM_INPUT_ENTER);
    m.state = GM_INPUT_EDGE_RIGHT;
    m.code = 65535u;
    round_trip(m, "enter");
    m.state = 5u;
    rejected(m, "an unknown edge");
    round_trip(make(GM_INPUT_ACCEPT), "accept");
    m = make(GM_INPUT_REFUSE);
    rejected(m, "a refusal without a reason");
    m.state = GM_INPUT_REFUSED_LOCKED;
    round_trip(m, "refuse");
    m = make(GM_INPUT_MOVE);
    m.total_x = INT32_MIN;
    m.total_y = INT32_MAX;
    round_trip(m, "move");
    m.code = 1u;
    rejected(m, "a move with a code");
    m = make(GM_INPUT_BUTTON);
    m.state = 1u;
    m.total_x = -40;
    rejected(m, "button 0");
    m.code = GM_INPUT_MAX_BUTTON;
    round_trip(m, "button");
    m.code = GM_INPUT_MAX_BUTTON + 1u;
    rejected(m, "a button too many");
    m = make(GM_INPUT_WHEEL);
    rejected(m, "a wheel that did not turn");
    m.wheel_vertical = -GM_INPUT_MAX_WHEEL;
    m.wheel_horizontal = GM_INPUT_MAX_WHEEL;
    round_trip(m, "wheel");
    m.wheel_vertical = -GM_INPUT_MAX_WHEEL - 1;
    rejected(m, "too much wheel");
    m.wheel_vertical = INT32_MIN;
    rejected(m, "far too much wheel");
    m = make(GM_INPUT_KEY);
    m.state = 1u;
    m.code = 0xE3u;
    m.usage_page = 0x07u;
    round_trip(m, "key");
    m.code = 3u;
    rejected(m, "a key error report");
    m.code = 0xE8u;
    rejected(m, "a key past the last modifier");
    m.usage_page = 0x0Cu;
    m.code = 0xE9u;
    round_trip(m, "media key");
    m.usage_page = 0x01u;
    rejected(m, "another usage page");
    m = make(GM_INPUT_LEAVE);
    m.state = GM_INPUT_LEAVE_EDGE;
    m.code = 300u;
    round_trip(m, "leave through an edge");
    m.state = GM_INPUT_LEAVE_SHORTCUT;
    rejected(m, "a position without an edge");
    m.code = 0u;
    round_trip(m, "leave by shortcut");
    for (const uint32_t kind : {GM_INPUT_ALIVE, GM_INPUT_ALIVE_REPLY}) {
        m = make(kind);
        m.time_us = 0x0123456789ABCDEFu;
        round_trip(m, "alive");
    }
    rejected(make(0u), "kind 0");
    rejected(make(11u), "an unknown kind");
    m = make(GM_INPUT_MOVE);
    m.control = 0u;
    rejected(m, "control 0");
    m = make(GM_INPUT_MOVE);
    m.sequence = 0u;
    rejected(m, "sequence 0");
}

void test_wire() {
    auto m = make(GM_INPUT_BUTTON);
    m.state = 1u;
    m.code = 2u;
    m.control = 0x01020304u;
    m.sequence = 0x05060708u;
    m.total_x = -2;
    m.total_y = 0x0A0B0C0D;
    const Wire expected = {5, 1, 0, 2, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0xFF, 0xFF, 0xFE, 0x0A, 0x0B, 0x0C, 0x0D};
    Wire wire{};
    check(encode(m, wire) == GM_OK && wire == expected, "the bytes are as documented");
    gm_input_message back{};
    for (size_t index = 20u; index < wire.size(); ++index) {
        Wire wrong = wire;
        wrong[index] = 1u;
        check(decode(wrong, back) == GM_BAD_MESSAGE && back.kind == 0u && back.code == 0u, "an unused byte must be 0");
    }
    back = {};
    back.struct_size = sizeof(back);
    check(gm_input_decode_message(gm_bytes{wire.data(), wire.size() - 1u}, &back) == GM_BAD_MESSAGE, "a short message");
    check(gm_input_encode_message(&m, gm_mut_bytes{wire.data(), wire.size() - 1u}) == GM_BUFFER_TOO_SMALL, "a short buffer");
    // Whatever arrives is either rejected or encodes to the same bytes again.
    uint32_t random = 1u;
    for (int round = 0; round < 200000; ++round) {
        Wire noise{};
        const size_t used = round % 2 == 0 ? noise.size() : 20u;
        for (size_t index = 0u; index < used; ++index) {
            random = random * 1664525u + 1013904223u;
            noise[index] = static_cast<uint8_t>(random >> 24u);
        }
        noise[0] = static_cast<uint8_t>(noise[0] % 12u);
        noise[1] = static_cast<uint8_t>(noise[1] % 8u);
        Wire again{};
        if (decode(noise, back) == GM_OK) {
            check(encode(back, again) == GM_OK && again == noise, "an accepted message is unambiguous");
        }
    }
}

void test_attach() {
    gm_input_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = 4u;
    std::memset(attach.session_id, 0xA1, sizeof(attach.session_id));
    std::memset(attach.token, 0xB2, sizeof(attach.token));
    std::array<uint8_t, GM_INPUT_ATTACH_BYTES> wire{};
    check(gm_input_encode_attach(&attach, gm_mut_bytes{wire.data(), wire.size()}) == GM_OK, "attach encodes");
    check(std::memcmp(wire.data(), "GMI1", 4u) == 0, "attach has its own magic");
    gm_input_attach back{};
    back.struct_size = sizeof(back);
    check(gm_input_decode_attach(gm_bytes{wire.data(), wire.size()}, &back) == GM_OK && back.stream_id == 4u &&
              std::memcmp(back.token, attach.token, sizeof(back.token)) == 0 &&
              std::memcmp(back.session_id, attach.session_id, sizeof(back.session_id)) == 0,
          "attach decodes");
    gm_video_attach video{};
    video.struct_size = sizeof(video);
    check(gm_video_decode_attach(gm_bytes{wire.data(), wire.size()}, &video) == GM_BAD_MESSAGE, "it is not a video attach");
    wire[23] = 0u;
    check(gm_input_decode_attach(gm_bytes{wire.data(), wire.size()}, &back) == GM_BAD_MESSAGE, "stream 0 is rejected");
}
}

int main() {
    test_messages();
    test_wire();
    test_attach();
    if (failures == 0) {
        std::puts("all input message tests passed");
    }
    return failures == 0 ? 0 : 1;
}
