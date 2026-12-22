// The camera stream: control messages, session rules, and the video connection's format.

#include <ghostmedia/gm_core.h>

#include <array>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::string profile(const char *codec = "h264", int width = 1280, int height = 720, int rate = 30) {
    return std::string("{\"codec\":\"") + codec + "\",\"width\":" + std::to_string(width) + ",\"height\":" +
           std::to_string(height) + ",\"frames_per_second\":" + std::to_string(rate) + "}";
}

std::string open_camera(const std::string &video = profile(), const char *direction = "apple_to_win") {
    return std::string("\"stream.open\",\"kind\":\"video\",\"direction\":\"") + direction + "\",\"profile\":" + video;
}

const std::string kOpenMicrophone =
    "\"stream.open\",\"kind\":\"audio\",\"direction\":\"apple_to_win\",\"profile\":{\"codec\":\"pcm_s16le\","
    "\"sample_rate_hz\":48000,\"channels\":1,\"channel_layout\":\"mono\",\"frames_per_packet\":240}";
const std::string kOpenSpeakers =
    "\"stream.open\",\"kind\":\"audio\",\"direction\":\"win_to_apple\",\"playout_target_ms\":30,\"profile\":"
    "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":2,\"channel_layout\":\"stereo\",\"frames_per_packet\":240}";
const std::string kToken(64u, 'a');

gm_status parse(const std::string &json, gm_control_message_info *info = nullptr) {
    gm_control_message_info local{};
    gm_control_message_info &message = info == nullptr ? local : *info;
    message.struct_size = sizeof(message);
    return gm_control_parse_message(gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()}, &message);
}

std::string on_stream(const char *type, uint32_t stream, const std::string &more = "") {
    return std::string("\"") + type + "\",\"stream_id\":" + std::to_string(stream) + more;
}

std::string start(uint32_t stream) { return on_stream("stream.start", stream, ",\"direction\":\"apple_to_win\""); }

class Session {
public:
    explicit Session(bool supported = true, const std::string &offer = ",\"microphone\":true,\"camera\":true",
                     bool permitted = true) {
        gm_control_session_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        config.role = GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER;
        config.apple_udp_port = 51838u;
        config.max_audio_subscribers = 1u;
        config.playout_target_ms_min = 15u;
        config.playout_target_ms_max = 120u;
        config.output_available = 1u;
        config.microphone_supported = 1u;
        config.camera_supported = supported ? 1u : 0u;
        std::memcpy(config.server_id, "01234567-89ab-cdef-0123-456789abcdef", 37u);
        std::memcpy(config.boot_id, "11111111-2222-3333-4444-555555555555", 37u);
        std::memcpy(config.session_id, "00112233445566778899aabbccddeeff", 33u);
        value.struct_size = sizeof(value);
        check(gm_control_session_init(&config, &value) == GM_OK, "the session starts");
        (void)gm_control_session_set_microphone_permitted(&value, 1u);
        check(gm_control_session_set_camera_permitted(&value, permitted ? 1u : 0u) == GM_OK, "permission is set");
        check(send("\"session.hello\",\"role\":\"win-client\",\"client_name\":\"test\",\"versions\":[1],\"udp_port\":49152" +
                   offer) == GM_OK, "hello");
        negotiated = action.camera != 0u;
        check(send("\"transport.bind\",\"session_id\":\"00112233445566778899aabbccddeeff\",\"udp_port\":49152") == GM_OK,
              "bind");
    }

    gm_status send(const std::string &request) {
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(++id_) + ",\"type\":" + request + "}";
        action.struct_size = sizeof(action);
        return gm_control_session_ingest(&value, gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()},
                                         1000u, &action);
    }

    gm_status validate(uint32_t stream) {
        action.struct_size = sizeof(action);
        return gm_control_session_mark_path_validated(&value, stream, 1u, &action);
    }

    bool open() const { return value.state != GM_CONTROL_SESSION_STATE_CLOSED; }
    bool state_is(const char *text) const { return std::strcmp(action.state, text) == 0; }

    gm_control_session value{};
    gm_control_action action{};
    bool negotiated = false;

private:
    uint32_t id_ = 0u;
};

void test_messages() {
    const std::string request = "{\"v\":1,\"id\":3,\"type\":";
    gm_control_message_info info{};
    check(parse(request + open_camera() + "}", &info) == GM_OK && info.kind == GM_CONTROL_REQUEST_STREAM_OPEN &&
              info.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN && info.video_profile.codec == GM_VIDEO_CODEC_H264 &&
              info.video_profile.width == 1280u && info.video_profile.height == 720u &&
              info.video_profile.frames_per_second == 30u, "a 720p open is accepted");
    check(parse(request + open_camera(profile("h264", 1920, 1080)) + "}") == GM_OK, "a 1080p open is accepted");
    check(parse(request + kOpenMicrophone + "}", &info) == GM_OK && info.video_profile.codec == GM_VIDEO_CODEC_UNKNOWN,
          "a microphone open is not a camera open");
    for (const std::string &wrong : {profile("hevc"), profile("h264", 1280, 1080), profile("h264", 640, 480),
                                     profile("h264", 1280, 720, 60), profile("h264", 0), std::string("{}"),
                                     std::string("{\"codec\":\"h264\",\"width\":1280,\"height\":720}")}) {
        check(parse(request + open_camera(wrong) + "}") == GM_BAD_MESSAGE, "a wrong profile is rejected: " + wrong);
    }
    check(parse(request + open_camera(profile(), "win_to_apple") + "}") == GM_BAD_MESSAGE, "Windows sends no video");
    check(parse(request + open_camera() + ",\"playout_target_ms\":30}") == GM_BAD_MESSAGE, "it has no playout target");

    check(parse(request + on_stream("camera.keyframe", 3u) + "}", &info) == GM_OK &&
              info.kind == GM_CONTROL_REQUEST_CAMERA_KEYFRAME && info.stream_id == 3u, "a keyframe request is accepted");
    check(parse(request + "\"camera.keyframe\"}") == GM_BAD_MESSAGE, "it names its stream");
    check(parse(request + on_stream("camera.keyframe", 3u, ",\"now\":true") + "}") == GM_BAD_MESSAGE, "and nothing else");

    const auto hello = [&](const char *more) {
        return parse(request + "\"session.hello\",\"role\":\"win-client\",\"client_name\":\"x\",\"versions\":[1],\"udp_port\":1" +
                     more + "}", &info);
    };
    check(hello("") == GM_OK && info.camera == 0u, "a hello without an offer still works");
    check(hello(",\"camera\":true") == GM_OK && info.camera == 1u && info.microphone == 0u, "a hello can offer the camera alone");
    check(hello(",\"microphone\":true,\"camera\":false") == GM_OK && info.camera == 0u && info.microphone == 1u,
          "each offer is separate");
    check(hello(",\"camera\":\"yes\"") == GM_BAD_MESSAGE, "the offer is a boolean");

    const auto result = [&](const std::string &body) {
        return parse("{\"v\":1,\"id\":3,\"type\":\"result\",\"result\":" + body + "}", &info);
    };
    check(result("{\"stream_id\":3,\"profile\":" + profile() + "}") == GM_OK && info.stream_id == 3u &&
              info.video_profile.height == 720u, "an open result returns the profile");
    check(result("{\"stream_id\":3,\"profile\":" + profile("vp9") + "}") == GM_BAD_MESSAGE, "its profile is checked");
    check(result("{\"state\":\"started\",\"attach_token\":\"" + kToken + "\"}") == GM_OK && kToken == info.attach_token,
          "a start result returns the token");
    for (const std::string &wrong : {kToken.substr(1u), kToken + "a", std::string(64u, 'A'), std::string(64u, 'g')}) {
        check(result("{\"state\":\"started\",\"attach_token\":\"" + wrong + "\"}") == GM_BAD_MESSAGE, "a wrong token is rejected");
    }
    check(result("{\"state\":\"stopped\",\"attach_token\":\"" + kToken + "\"}") == GM_BAD_MESSAGE, "only a start has one");

    check(parse("{\"v\":1,\"type\":\"event.camera.permitted\"}", &info) == GM_OK &&
              info.kind == GM_CONTROL_EVENT_CAMERA_PERMITTED, "the permitted event parses");
    check(parse("{\"v\":1,\"type\":\"event.camera.permitted\",\"stream_id\":3}") == GM_BAD_MESSAGE, "it has no other fields");
}

void test_negotiation_and_permission() {
    check(Session().negotiated, "a supported and offered camera is negotiated");
    for (const bool supported : {true, false}) {
        Session session(supported, supported ? ",\"microphone\":true" : ",\"camera\":true");
        check(!session.negotiated, "it takes both sides");
        check(session.send(open_camera()) == GM_STATE_CONFLICT && session.open(), "an unnegotiated open is refused");
    }
    Session session(true, ",\"camera\":true", false);
    check(session.negotiated, "the capability does not depend on permission");
    check(session.send(open_camera()) == GM_UNAUTHORIZED && session.open() && session.action.terminal == 0u,
          "an open without permission is refused and keeps the session");
    check(session.value.microphone.permitted != 0u, "the microphone's permission is separate");
    (void)gm_control_session_set_camera_permitted(&session.value, 1u);
    check(session.send(open_camera()) == GM_OK && session.send(start(1u)) == GM_OK, "permission works without a reconnect");
    (void)gm_control_session_set_camera_permitted(&session.value, 0u);
    check(session.value.camera.started == 0u, "revoking stops the camera at once");
    check(session.send(start(1u)) == GM_UNAUTHORIZED && session.open(), "and refuses the next start");
    check(session.send(on_stream("camera.keyframe", 1u)) == GM_STATE_CONFLICT, "and keyframes");
    check(session.send(on_stream("stream.stop", 1u)) == GM_OK, "a stop is still accepted");
    check(gm_control_session_set_camera_permitted(&session.value, 2u) == GM_BAD_ARGUMENT, "permission is a flag");
}

void test_stream() {
    Session session;
    check(session.send(on_stream("camera.keyframe", 1u)) == GM_STATE_CONFLICT && session.open(), "no keyframe before the open");
    check(session.send(open_camera()) == GM_OK && session.action.stream_id == 1u && session.action.key_epoch == 0u &&
              session.action.kind == GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT &&
              session.action.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN &&
              session.action.video_profile.width == 1280u, "it opens with no audio stream");
    check(session.send(open_camera()) == GM_OK && session.action.stream_id == 1u, "there is never a second one");
    check(session.send(open_camera(profile("h264", 1920, 1080))) == GM_STATE_CONFLICT && session.open(),
          "a new size needs a new stream");
    check(session.send(on_stream("camera.keyframe", 1u)) == GM_STATE_CONFLICT, "no keyframe before the start");
    check(session.validate(1u) == GM_STATE_CONFLICT, "it has no UDP path");
    check(session.send(start(1u)) == GM_OK && session.state_is("started") &&
              session.action.video_profile.codec == GM_VIDEO_CODEC_H264, "it starts without one");
    check(session.send(start(1u)) == GM_OK && session.value.streams_started == 1u, "a repeated start is for a new token");
    check(session.send(on_stream("camera.keyframe", 1u)) == GM_OK && session.state_is("requested") &&
              session.action.kind == GM_CONTROL_ACTION_SEND_CAMERA_KEYFRAME_RESULT, "it accepts a keyframe request");
    check(session.send(on_stream("camera.keyframe", 9u)) == GM_STATE_CONFLICT, "only for its own stream");
    check(session.send(on_stream("stream.rekey", 1u, ",\"key_epoch\":2")) == GM_STATE_CONFLICT && session.open(),
          "it has no media keys");
    check(session.send(on_stream("stream.start", 1u, ",\"first_media_timestamp\":\"0\"")) == GM_STATE_CONFLICT,
          "Windows cannot choose its timestamps");
    check(session.send(on_stream("stream.stop", 1u)) == GM_OK && session.state_is("stopped") &&
              session.value.camera.started == 0u, "it stops");
    check(session.send(on_stream("stream.close", 1u)) == GM_OK && session.send(on_stream("stream.close", 1u)) == GM_OK,
          "a repeated close is harmless");
    check(session.send(open_camera(profile("h264", 1920, 1080))) == GM_OK && session.action.stream_id == 2u &&
              session.action.video_profile.height == 1080u, "it reopens at another size with a new ID");
    check(session.send("\"session.close\"") == GM_OK && session.value.camera.stream_id == 0u, "a session close ends it");
}

void test_together() {
    Session session;
    check(session.send(kOpenSpeakers) == GM_OK && session.action.stream_id == 1u && session.send(open_camera()) == GM_OK &&
              session.action.stream_id == 2u && session.send(kOpenMicrophone) == GM_OK && session.action.stream_id == 3u,
          "all three streams have their own IDs");
    check(session.validate(1u) == GM_OK &&
              session.send(on_stream("stream.start", 1u, ",\"first_media_timestamp\":\"240\"")) == GM_OK, "speakers start");
    check(session.validate(3u) == GM_OK && session.send(start(3u)) == GM_OK && session.value.camera.started == 0u,
          "a microphone start is not a camera start");
    check(session.send(start(2u)) == GM_OK && session.value.camera.started != 0u, "the camera starts");
    check(session.send(on_stream("stream.close", 2u)) == GM_OK && session.value.microphone.started != 0u &&
              session.value.state == GM_CONTROL_SESSION_STATE_STREAMING, "closing the camera leaves the sound running");
    check(session.send(open_camera()) == GM_OK && session.action.stream_id == 4u && session.send(start(4u)) == GM_OK &&
              session.send(on_stream("stream.close", 3u)) == GM_OK && session.send(on_stream("stream.close", 1u)) == GM_OK &&
              session.value.camera.started != 0u, "closing the sound leaves the camera running");
}

void test_attach() {
    gm_video_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = 0x01020304u;
    for (size_t index = 0u; index < sizeof(attach.session_id); ++index) {
        attach.session_id[index] = static_cast<uint8_t>(index);
    }
    std::memset(attach.token, 0xa5, sizeof(attach.token));
    std::array<uint8_t, GM_VIDEO_ATTACH_BYTES> wire{};
    check(gm_video_encode_attach(&attach, gm_mut_bytes{wire.data(), wire.size()}) == GM_OK, "an attach encodes");
    check(std::memcmp(wire.data(), "GMV1", 4u) == 0 && wire[4] == 0u && wire[19] == 15u && wire[20] == 1u &&
              wire[23] == 4u && wire[24] == 0xa5u && wire[55] == 0xa5u, "its layout is fixed");
    gm_video_attach decoded{};
    decoded.struct_size = sizeof(decoded);
    check(gm_video_decode_attach(gm_bytes{wire.data(), wire.size()}, &decoded) == GM_OK &&
              decoded.stream_id == attach.stream_id &&
              std::memcmp(decoded.token, attach.token, sizeof(attach.token)) == 0 &&
              std::memcmp(decoded.session_id, attach.session_id, sizeof(attach.session_id)) == 0, "it decodes");
    check(gm_video_decode_attach(gm_bytes{wire.data(), wire.size() - 1u}, &decoded) == GM_BAD_MESSAGE, "a short one is rejected");
    auto wrong = wire;
    wrong[3] = '2';
    check(gm_video_decode_attach(gm_bytes{wrong.data(), wrong.size()}, &decoded) == GM_BAD_MESSAGE, "another magic is rejected");
    wrong = wire;
    std::memset(wrong.data() + 20u, 0, 4u);
    check(gm_video_decode_attach(gm_bytes{wrong.data(), wrong.size()}, &decoded) == GM_BAD_MESSAGE, "stream 0 is rejected");
    check(gm_video_encode_attach(&attach, gm_mut_bytes{wire.data(), 55u}) == GM_BUFFER_TOO_SMALL, "it needs its full size");
}

void test_frames() {
    gm_video_frame_header header{};
    header.struct_size = sizeof(header);
    header.abi_version = GM_ABI_VERSION;
    header.flags = GM_VIDEO_FRAME_KEYFRAME;
    header.payload_length = GM_VIDEO_MAX_FRAME_BYTES;
    header.capture_time_us = 0x0102030405060708u;
    std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> wire{};
    check(gm_video_encode_frame_header(&header, gm_mut_bytes{wire.data(), wire.size()}) == GM_OK, "a frame header encodes");
    check(std::memcmp(wire.data(), "GMVF", 4u) == 0 && wire[7] == 1u && wire[9] == 0x10u && wire[16] == 1u && wire[23] == 8u,
          "its layout is fixed");
    gm_video_frame_header decoded{};
    decoded.struct_size = sizeof(decoded);
    const auto decode = [&](const std::function<void(std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> &)> &change,
                            uint8_t keyframe_required) {
        auto copy = wire;
        change(copy);
        return gm_video_decode_frame_header(gm_bytes{copy.data(), copy.size()}, keyframe_required, &decoded);
    };
    check(decode([](auto &) {}, 1u) == GM_OK && decoded.flags == GM_VIDEO_FRAME_KEYFRAME &&
              decoded.payload_length == GM_VIDEO_MAX_FRAME_BYTES && decoded.capture_time_us == header.capture_time_us,
          "the largest frame decodes");
    check(decode([](auto &bytes) { bytes[7] = 0u; }, 0u) == GM_OK && decoded.flags == 0u, "an ordinary frame decodes");
    check(decode([](auto &bytes) { bytes[7] = 0u; }, 1u) == GM_BAD_MESSAGE, "the first frame must be a keyframe");
    check(decode([](auto &bytes) { bytes[11] = 1u; }, 0u) == GM_BAD_MESSAGE, "one byte too many is rejected");
    check(decode([](auto &bytes) { std::memset(bytes.data() + 8u, 0xff, 4u); }, 0u) == GM_BAD_MESSAGE, "a huge frame is rejected");
    check(decode([](auto &bytes) { std::memset(bytes.data() + 8u, 0, 4u); }, 0u) == GM_BAD_MESSAGE, "an empty frame is rejected");
    check(decode([](auto &bytes) { bytes[7] = 3u; }, 0u) == GM_BAD_MESSAGE, "an unknown flag is rejected");
    check(decode([](auto &bytes) { bytes[15] = 1u; }, 0u) == GM_BAD_MESSAGE, "the reserved field is zero");
    check(decode([](auto &bytes) { bytes[3] = '1'; }, 0u) == GM_BAD_MESSAGE, "another magic is rejected");
    check(gm_video_decode_frame_header(gm_bytes{wire.data(), 23u}, 0u, &decoded) == GM_BAD_MESSAGE, "a short header is rejected");
    header.payload_length = 0u;
    check(gm_video_encode_frame_header(&header, gm_mut_bytes{wire.data(), wire.size()}) == GM_BAD_ARGUMENT,
          "an empty frame cannot be sent");
}

}

int main() {
    test_messages();
    test_negotiation_and_permission();
    test_stream();
    test_together();
    test_attach();
    test_frames();
    return failures == 0 ? 0 : 1;
}
