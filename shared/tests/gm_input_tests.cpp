#include <ghostmedia/gm_core.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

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
              back.wheel_vertical == m.wheel_vertical && back.wheel_horizontal == m.wheel_horizontal && back.time_us == m.time_us && back.monitor == m.monitor &&
              back.edge == m.edge,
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
    rejected(m, "entering no monitor");
    m.monitor = 0x01020304u;
    round_trip(m, "enter");
    Wire entering{};
    check(encode(m, entering) == GM_OK && entering[20] == 1u && entering[23] == 4u, "the monitor is at offset 20");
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
    m.state = GM_INPUT_SCROLL_FINE;
    round_trip(m, "fine scrolling");
    m.state = GM_INPUT_SCROLL_FINE + 1u;
    rejected(m, "an unknown kind of scrolling");
    m.state = GM_INPUT_SCROLL_NOTCHES;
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
    m.monitor = 0x01020304u;
    rejected(m, "leaving through no edge");
    m.edge = GM_INPUT_EDGE_TOP;
    round_trip(m, "leave through an edge");
    Wire leaving{};
    check(encode(m, leaving) == GM_OK && leaving[20] == 3u && leaving[21] == 0u && leaving[24] == 1u && leaving[27] == 4u,
          "the edge is at offset 20 and the monitor at 24");
    m.monitor = 0u;
    rejected(m, "leaving no monitor");
    m.monitor = m.edge = 0u;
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

gm_status parse(const std::string &json, gm_control_message_info &info) {
    info = {};
    info.struct_size = sizeof(info);
    return gm_control_parse_message(gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()}, &info);
}

class Session {
public:
    Session(bool supported, const std::string &offer) {
        gm_control_session_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        config.role = GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER;
        config.apple_udp_port = 51838u;
        config.max_audio_subscribers = 1u;
        config.playout_target_ms_min = 15u;
        config.playout_target_ms_max = 120u;
        config.output_available = 1u;
        config.camera_supported = 1u;
        config.input_supported = supported ? 1u : 0u;
        config.clipboard_supported = config.input_supported;
        std::memcpy(config.server_id, "01234567-89ab-cdef-0123-456789abcdef", 37u);
        std::memcpy(config.boot_id, "11111111-2222-3333-4444-555555555555", 37u);
        std::memcpy(config.session_id, "00112233445566778899aabbccddeeff", 33u);
        value.struct_size = sizeof(value);
        check(gm_control_session_init(&config, &value) == GM_OK, "the session starts");
        (void)gm_control_session_set_camera_permitted(&value, 1u);
        check(send("\"session.hello\",\"role\":\"win-client\",\"client_name\":\"test\",\"versions\":[1],\"udp_port\":49152" + offer) ==
                  GM_OK, "hello");
        offered = action.input_offered != 0u;
        negotiated = action.input != 0u;
        check(send("\"transport.bind\",\"session_id\":\"00112233445566778899aabbccddeeff\",\"udp_port\":49152") == GM_OK, "bind");
    }

    gm_status send(const std::string &request) {
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(++id_) + ",\"type\":" + request + "}";
        action.struct_size = sizeof(action);
        return gm_control_session_ingest(&value, gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()}, 1000u, &action);
    }

    gm_status on_stream(const char *type, uint32_t stream, const std::string &more = "") {
        return send(std::string("\"") + type + "\",\"stream_id\":" + std::to_string(stream) + more);
    }

    bool open() const { return value.state != GM_CONTROL_SESSION_STATE_CLOSED; }

    gm_control_session value{};
    gm_control_action action{};
    bool offered = false;
    bool negotiated = false;

private:
    uint32_t id_ = 0u;
};

const std::string kOpenInput = "\"stream.open\",\"kind\":\"input\"";
const std::string kOpenClipboard = "\"stream.open\",\"kind\":\"clipboard\"";
const std::string kOpenCamera = "\"stream.open\",\"kind\":\"video\",\"direction\":\"apple_to_win\",\"profile\":"
                                "{\"codec\":\"h264\",\"width\":1280,\"height\":720,\"frames_per_second\":30}";
const std::string kBoth = ",\"direction\":\"both\"";

void test_control_messages() {
    gm_control_message_info info{};
    const std::string request = "{\"v\":1,\"id\":3,\"type\":";
    const std::string hello = request + "\"session.hello\",\"role\":\"win-client\",\"client_name\":\"x\",\"versions\":[1],\"udp_port\":1";
    check(parse(hello + "}", info) == GM_OK && info.input == 0u, "a hello from 0.1.0 still works");
    check(parse(hello + ",\"microphone\":true,\"camera\":true,\"input\":true}", info) == GM_OK && info.input == 1u &&
              info.camera == 1u && info.microphone == 1u, "a hello can offer everything");
    check(parse(hello + ",\"input\":false}", info) == GM_BAD_MESSAGE, "input is left out, not false");
    check(parse(hello + ",\"clipboard\":true}", info) == GM_OK && info.clipboard == 1u && info.input == 0u, "the clipboard can be offered alone");
    check(parse(hello + ",\"clipboard\":false}", info) == GM_BAD_MESSAGE, "it is left out too, not false");
    check(parse(hello + ",\"printer\":true}", info) == GM_BAD_MESSAGE, "an unknown offer is rejected");
    check(parse(request + kOpenClipboard + "}", info) == GM_OK && info.clipboard_stream == 1u && info.input_stream == 0u, "a clipboard open");
    check(parse(request + kOpenClipboard + ",\"direction\":\"both\"}", info) == GM_BAD_MESSAGE, "it has no other fields either");
    check(parse(request + kOpenInput + "}", info) == GM_OK && info.input_stream == 1u, "an open");
    check(parse(request + kOpenInput + ",\"direction\":\"both\"}", info) == GM_BAD_MESSAGE, "an open has no other fields");
    check(parse(request + "\"stream.start\",\"stream_id\":2,\"direction\":\"both\"}", info) == GM_OK && info.input_stream == 1u &&
              info.direction == GM_MEDIA_DIRECTION_UNKNOWN, "a start");
    check(parse(request + "\"stream.start\",\"stream_id\":2,\"direction\":\"apple_to_win\"}", info) == GM_OK && info.input_stream == 0u,
          "a camera start is not one");
    const std::string result = "{\"v\":1,\"id\":1,\"type\":\"result\",\"result\":{\"version\":1,\"role\":\"apple-output-server\","
                               "\"server_id\":\"01234567-89ab-cdef-0123-456789abcdef\",\"session_id\":\"00112233445566778899aabbccddeeff\","
                               "\"boot_id\":\"11111111-2222-3333-4444-555555555555\",\"udp_port\":51838,\"capabilities\":{\"audio_send\":false,"
                               "\"audio_receive\":true,\"microphone\":true,\"camera\":true";
    const std::string rest = ",\"audio_profiles\":[{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":2,"
                             "\"channel_layout\":\"stereo\",\"frames_per_packet\":240}]},\"limits\":{\"max_audio_subscribers\":1,"
                             "\"playout_target_ms_min\":15,\"playout_target_ms_max\":120}}}";
    check(parse(result + rest, info) == GM_OK && info.input == 0u, "a hello result from 0.1.0 still works");
    check(parse(result + ",\"input\":true" + rest, info) == GM_OK && info.input == 1u, "a result can support input");
    check(parse(result + ",\"input\":false" + rest, info) == GM_OK && info.input == 0u, "or say that it does not");
    check(parse(result + ",\"input\":1" + rest, info) == GM_BAD_MESSAGE, "it is a boolean");
    check(parse(result + ",\"input\":true,\"clipboard\":true" + rest, info) == GM_OK && info.clipboard == 1u && info.input == 1u, "a result can support both");
    check(parse(result + ",\"clipboard\":false" + rest, info) == GM_OK && info.clipboard == 0u, "or not the clipboard");
    check(parse(result + ",\"clipboard\":1" + rest, info) == GM_BAD_MESSAGE, "that is a boolean too");
}

void test_clipboard_session() {
    Session older(true, ",\"input\":true");
    check(older.action.clipboard_offered == 0u && older.send(kOpenClipboard) == GM_STATE_CONFLICT && older.open(),
          "a client that did not offer the clipboard cannot open it");
    Session unsupported(false, ",\"clipboard\":true");
    check(unsupported.value.clipboard.offered == 1u && unsupported.send(kOpenClipboard) == GM_STATE_CONFLICT, "it takes both sides");

    Session session(true, ",\"input\":true,\"clipboard\":true");
    check(session.send(kOpenInput) == GM_OK && session.action.stream_id == 1u && session.action.clipboard_stream == 0u, "input opens");
    check(session.send(kOpenClipboard) == GM_OK && session.action.stream_id == 2u && session.action.clipboard_stream == 1u &&
              session.action.input_stream == 0u && std::strcmp(session.action.state, "open") == 0, "the clipboard opens beside it");
    check(session.send(kOpenClipboard) == GM_OK && session.action.stream_id == 2u, "there is never a second one");
    check(session.on_stream("stream.start", 2u, kBoth) == GM_OK && session.action.clipboard_stream == 1u && session.action.input_stream == 0u &&
              session.value.clipboard.started == 1u && session.value.input.started == 0u, "it starts alone");
    check(session.on_stream("stream.start", 1u, kBoth) == GM_OK && session.action.input_stream == 1u && session.action.clipboard_stream == 0u &&
              session.value.input.started == 1u, "and so does input");
    check(session.on_stream("stream.start", 2u, ",\"direction\":\"apple_to_win\"") == GM_STATE_CONFLICT &&
              session.on_stream("stream.rekey", 2u, ",\"key_epoch\":2") == GM_STATE_CONFLICT &&
              session.on_stream("camera.keyframe", 2u) == GM_STATE_CONFLICT && session.open(), "nothing else fits it");
    check(session.on_stream("stream.close", 1u) == GM_OK && session.value.clipboard.started == 1u, "closing input leaves it running");
    check(session.on_stream("stream.stop", 2u) == GM_OK && session.action.clipboard_stream == 1u && session.value.clipboard.started == 0u, "it stops");
    check(session.on_stream("stream.close", 2u) == GM_OK && session.on_stream("stream.close", 2u) == GM_OK &&
              session.action.clipboard_stream == 1u && session.open(), "a repeated close is harmless");
    check(session.on_stream("stream.close", 1u) == GM_OK && session.action.input_stream == 1u, "also of the other one");
    check(session.on_stream("stream.start", 2u, kBoth) == GM_STATE_CONFLICT, "a closed stream cannot start");
    check(session.send(kOpenClipboard) == GM_OK && session.action.stream_id == 3u, "it reopens with a new ID");
    check(session.send("\"session.close\"") == GM_OK && session.value.clipboard.stream_id == 0u, "a session close ends it");
}

void test_session() {
    Session old_client(true, ",\"camera\":true");
    check(!old_client.offered && !old_client.negotiated, "a 0.1.0 client is not told about input");
    check(old_client.send(kOpenInput) == GM_STATE_CONFLICT && old_client.open(), "and cannot open it");
    Session unsupported(false, ",\"input\":true");
    check(unsupported.offered && !unsupported.negotiated && unsupported.send(kOpenInput) == GM_STATE_CONFLICT, "it takes both sides");

    Session session(true, ",\"camera\":true,\"input\":true");
    check(session.negotiated, "input is negotiated");
    check(session.on_stream("stream.start", 1u, kBoth) == GM_STATE_CONFLICT && session.open(), "no start before the open");
    check(session.send(kOpenCamera) == GM_OK && session.action.stream_id == 1u && session.action.input_stream == 0u, "the camera opens");
    check(session.send(kOpenInput) == GM_OK && session.action.stream_id == 2u && session.action.input_stream == 1u &&
              session.action.kind == GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT && std::strcmp(session.action.state, "open") == 0 &&
              session.action.video_profile.codec == GM_VIDEO_CODEC_UNKNOWN, "input opens beside it");
    check(session.send(kOpenInput) == GM_OK && session.action.stream_id == 2u, "there is never a second one");
    check(session.on_stream("stream.start", 1u, kBoth) == GM_STATE_CONFLICT && session.value.camera.started == 0u,
          "an input start cannot start the camera");
    check(session.on_stream("stream.start", 2u, ",\"direction\":\"apple_to_win\"") == GM_STATE_CONFLICT && session.value.input.started == 0u,
          "a camera start cannot start input");
    check(session.on_stream("stream.start", 2u, ",\"first_media_timestamp\":\"0\"") == GM_STATE_CONFLICT, "nor can an audio start");
    check(session.on_stream("stream.start", 2u, kBoth) == GM_OK && session.value.input.started == 1u && session.action.input_stream == 1u &&
              session.action.kind == GM_CONTROL_ACTION_SEND_STREAM_START_RESULT, "input starts");
    check(session.on_stream("stream.start", 2u, kBoth) == GM_OK && session.value.streams_started == 1u, "a repeated start is for a new token");
    check(session.on_stream("stream.rekey", 2u, ",\"key_epoch\":2") == GM_STATE_CONFLICT, "it has no media keys");
    check(session.on_stream("camera.keyframe", 2u) == GM_STATE_CONFLICT && session.open(), "it has no keyframes");
    check(session.on_stream("stream.close", 1u) == GM_OK && session.value.input.started == 1u, "closing the camera leaves it running");
    check(session.on_stream("stream.stop", 2u) == GM_OK && session.value.input.started == 0u, "it stops");
    check(session.on_stream("stream.close", 2u) == GM_OK && session.on_stream("stream.close", 2u) == GM_OK && session.open(),
          "a repeated close is harmless");
    check(session.on_stream("stream.stop", 2u) == GM_STATE_CONFLICT, "a closed stream cannot stop");
    check(session.send(kOpenInput) == GM_OK && session.action.stream_id == 3u, "it reopens with a new ID");
    check(session.send("\"session.close\"") == GM_OK && session.value.input.stream_id == 0u, "a session close ends it");
}

void test_permission() {
    gm_trust_record record{};
    uint8_t authorized = 0u;
    check(gm_trust_record_authorizes(&record, GM_TRUST_PERMISSION_CONTROL_INPUT, &authorized) != GM_OK || authorized == 0u,
          "nothing is authorized without a record");
    record.struct_size = sizeof(record);
    record.abi_version = GM_ABI_VERSION;
    record.permissions = GM_TRUST_PERMISSION_CONNECT | GM_TRUST_PERMISSION_PROVIDE_CAMERA;
    check(gm_trust_record_authorizes(&record, GM_TRUST_PERMISSION_CONTROL_INPUT, &authorized) != GM_OK || authorized == 0u,
          "the camera's permission does not allow control");
    for (const uint32_t granted : {GM_TRUST_PERMISSION_CONTROL_INPUT, GM_TRUST_PERMISSION_SHARE_CLIPBOARD}) {
        record.permissions = granted;
        for (const uint32_t asked : {GM_TRUST_PERMISSION_CONTROL_INPUT, GM_TRUST_PERMISSION_SHARE_CLIPBOARD}) {
            check(gm_trust_record_authorizes(&record, asked, &authorized) == GM_OK && authorized == (asked == granted ? 1u : 0u),
                  "control and the clipboard are allowed separately");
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
    check(std::memcmp(wire.data(), "GMI2", 4u) == 0, "attach has its own magic");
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
    test_control_messages();
    test_session();
    test_clipboard_session();
    test_permission();
    if (failures == 0) {
        std::puts("all input message tests passed");
    }
    return failures == 0 ? 0 : 1;
}
