// The microphone stream: control messages, session rules and media headers.

#include <ghostmedia/gm_core.h>

#include <array>
#include <cstring>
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

constexpr char kMono[] = "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":1,"
                         "\"channel_layout\":\"mono\",\"frames_per_packet\":240}";
constexpr char kStereo[] = "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":2,"
                           "\"channel_layout\":\"stereo\",\"frames_per_packet\":240}";
const std::string kOpenMicrophone =
    std::string("\"stream.open\",\"kind\":\"audio\",\"direction\":\"apple_to_win\",\"profile\":") + kMono;
const std::string kOpenSpeakers =
    std::string("\"stream.open\",\"kind\":\"audio\",\"direction\":\"win_to_apple\",\"playout_target_ms\":30,\"profile\":") +
    kStereo;

gm_status parse(const std::string &json, gm_control_message_info *info = nullptr) {
    gm_control_message_info local{};
    gm_control_message_info &message = info == nullptr ? local : *info;
    message.struct_size = sizeof(message);
    return gm_control_parse_message(gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()}, &message);
}

std::string on_stream(const char *type, uint32_t stream, const std::string &more = "") {
    return std::string("\"") + type + "\",\"stream_id\":" + std::to_string(stream) + more;
}

// A microphone start.
std::string start(uint32_t stream) {
    return on_stream("stream.start", stream, ",\"direction\":\"apple_to_win\"");
}

class Session {
public:
    explicit Session(bool supported = true, const std::string &offer = ",\"microphone\":true", bool permitted = true) {
        gm_control_session_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        config.role = GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER;
        config.apple_udp_port = 51838u;
        config.max_audio_subscribers = 1u;
        config.playout_target_ms_min = 15u;
        config.playout_target_ms_max = 120u;
        config.output_available = 1u;
        config.microphone_supported = supported ? 1u : 0u;
        std::memcpy(config.server_id, "01234567-89ab-cdef-0123-456789abcdef", 37u);
        std::memcpy(config.boot_id, "11111111-2222-3333-4444-555555555555", 37u);
        std::memcpy(config.session_id, "00112233445566778899aabbccddeeff", 33u);
        value.struct_size = sizeof(value);
        check(gm_control_session_init(&config, &value) == GM_OK, "the session starts");
        check(gm_control_session_set_microphone_permitted(&value, permitted ? 1u : 0u) == GM_OK, "permission is set");
        check(send("\"session.hello\",\"role\":\"win-client\",\"client_name\":\"test\",\"versions\":[1],\"udp_port\":49152" +
                   offer) == GM_OK, "hello");
        hello_microphone = action.microphone != 0u;
        check(send("\"transport.bind\",\"session_id\":\"00112233445566778899aabbccddeeff\",\"udp_port\":49152") == GM_OK,
              "bind");
    }

    gm_status send(const std::string &request) {
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(++id_) + ",\"type\":" + request + "}";
        action.struct_size = sizeof(action);
        return gm_control_session_ingest(&value, gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()},
                                         1000u, &action);
    }

    gm_status validate(uint32_t stream, uint32_t epoch) {
        action.struct_size = sizeof(action);
        return gm_control_session_mark_path_validated(&value, stream, epoch, &action);
    }

    bool open() const { return value.state != GM_CONTROL_SESSION_STATE_CLOSED; }

    gm_control_session value{};
    gm_control_action action{};
    bool hello_microphone = false;

private:
    uint32_t id_ = 0u;
};

void test_messages() {
    const std::string request = "{\"v\":1,\"id\":3,\"type\":";
    gm_control_message_info info{};
    check(parse(request + kOpenMicrophone + "}", &info) == GM_OK && info.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN &&
              info.profile.channels == 1u && info.profile.payload_bytes == GM_MICROPHONE_PAYLOAD_BYTES,
          "a microphone open is accepted");
    check(parse(request + kOpenSpeakers + "}", &info) == GM_OK && info.direction == GM_MEDIA_DIRECTION_WIN_TO_APPLE,
          "a speaker open is accepted");
    check(parse(request + kOpenMicrophone + ",\"playout_target_ms\":30}") == GM_BAD_MESSAGE,
          "a microphone open has no playout target");

    const auto open = [&](const char *direction, const std::string &profile, const char *more) {
        return parse(request + "\"stream.open\",\"kind\":\"audio\",\"direction\":\"" + direction + "\",\"profile\":" + profile +
                     more + "}");
    };
    check(open("apple_to_win", kStereo, "") == GM_BAD_MESSAGE, "the microphone cannot be stereo");
    check(open("win_to_apple", kMono, ",\"playout_target_ms\":30") == GM_BAD_MESSAGE, "the speakers cannot be mono");
    check(open("both", kMono, "") == GM_BAD_MESSAGE, "an unknown direction is rejected");
    check(open("apple_to_win",
               "{\"codec\":\"opus\",\"sample_rate_hz\":48000,\"channels\":1,\"channel_layout\":\"mono\",\"frames_per_packet\":480}",
               "") == GM_BAD_MESSAGE, "the microphone cannot use Opus");
    check(open("apple_to_win",
               "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":44100,\"channels\":1,\"channel_layout\":\"mono\",\"frames_per_packet\":240}",
               "") == GM_BAD_MESSAGE, "the microphone runs at 48 kHz");
    check(open("apple_to_win",
               "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":2,\"channel_layout\":\"mono\",\"frames_per_packet\":240}",
               "") == GM_BAD_MESSAGE, "mono has one channel");

    check(parse(request + start(2u) + "}", &info) == GM_OK && info.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN,
          "a microphone start is accepted");
    check(parse(request + on_stream("stream.start", 1u, ",\"direction\":\"win_to_apple\"") + "}") == GM_BAD_MESSAGE,
          "a speaker start needs its timestamp");
    check(parse(request + on_stream("stream.start", 1u,
                                    ",\"direction\":\"apple_to_win\",\"first_media_timestamp\":\"1\"") + "}") ==
              GM_BAD_MESSAGE, "a start cannot take both forms");

    const auto hello = [&](const char *more) {
        return parse(request + "\"session.hello\",\"role\":\"win-client\",\"client_name\":\"x\",\"versions\":[1],\"udp_port\":1" +
                     more + "}", &info);
    };
    check(hello("") == GM_OK && info.microphone == 0u, "a hello without an offer still works");
    check(hello(",\"microphone\":true") == GM_OK && info.microphone == 1u, "a hello can offer the microphone");
    check(hello(",\"microphone\":false") == GM_OK && info.microphone == 0u, "a hello can decline the microphone");
    check(hello(",\"microphone\":1") == GM_BAD_MESSAGE, "the offer is a boolean");
    check(hello(",\"screen\":true") == GM_BAD_MESSAGE, "other extra fields are still rejected");

    const auto result = [&](const std::string &body) {
        return parse("{\"v\":1,\"id\":3,\"type\":\"result\",\"result\":" + body + "}", &info);
    };
    const auto capabilities = [&](const char *microphone, const char *camera, const std::string &profile) {
        return result(std::string("{\"version\":1,\"role\":\"apple-output-server\","
                                  "\"server_id\":\"01234567-89ab-cdef-0123-456789abcdef\","
                                  "\"session_id\":\"00112233445566778899aabbccddeeff\","
                                  "\"boot_id\":\"11111111-2222-3333-4444-555555555555\",\"udp_port\":51838,"
                                  "\"capabilities\":{\"audio_send\":false,\"audio_receive\":true,\"microphone\":") +
                      microphone + ",\"camera\":" + camera + ",\"audio_profiles\":[" + profile +
                      "]},\"limits\":{\"max_audio_subscribers\":1,\"playout_target_ms_min\":15,\"playout_target_ms_max\":120}}");
    };
    check(capabilities("true", "false", kStereo) == GM_OK && info.microphone == 1u, "the capability is reported");
    check(capabilities("false", "false", kStereo) == GM_OK && info.microphone == 0u, "its absence is reported");
    check(capabilities("true", "true", kStereo) == GM_OK && info.camera == 1u, "a camera is reported separately");
    check(capabilities("true", "false", kMono) == GM_BAD_MESSAGE, "speaker profiles stay stereo");
    check(result("{\"state\":\"started\",\"first_media_timestamp\":\"4800\"}") == GM_OK &&
              std::strcmp(info.first_media_timestamp, "4800") == 0, "a microphone start returns its timestamp");
    check(result("{\"state\":\"started\",\"first_media_timestamp\":\"-1\"}") == GM_BAD_MESSAGE, "the timestamp is checked");
    check(result("{\"state\":\"stopped\",\"first_media_timestamp\":\"1\"}") == GM_BAD_MESSAGE, "only a start has one");
}

void test_negotiation() {
    check(Session().hello_microphone, "a supported and offered microphone is negotiated");
    for (const bool supported : {true, false}) {
        Session session(supported, supported ? "" : ",\"microphone\":true");
        check(!session.hello_microphone, "it takes both sides");
        check(session.send(kOpenMicrophone) == GM_STATE_CONFLICT && session.open(), "an unnegotiated open is refused");
    }
    Session denied(true, ",\"microphone\":true", false);
    check(denied.hello_microphone, "the capability does not depend on permission");
}

void test_permission() {
    Session session(true, ",\"microphone\":true", false);
    check(session.send(kOpenMicrophone) == GM_UNAUTHORIZED && session.open(), "an open without permission is refused");
    check(session.action.kind == GM_CONTROL_ACTION_SEND_ERROR_RESULT && session.action.terminal == 0u,
          "the refusal keeps the session");
    check(session.send(kOpenSpeakers) == GM_OK && session.action.stream_id == 1u, "the speakers do not need it");
    (void)gm_control_session_set_microphone_permitted(&session.value, 1u);
    check(session.send(kOpenMicrophone) == GM_OK && session.action.stream_id == 2u, "permission works without a reconnect");
    check(session.validate(2u, 1u) == GM_OK && session.send(start(2u)) == GM_OK, "it starts");
    (void)gm_control_session_set_microphone_permitted(&session.value, 0u);
    check(session.value.microphone.started == 0u, "revoking stops the microphone at once");
    check(session.send(start(2u)) == GM_UNAUTHORIZED && session.open(), "and refuses the next start");
    check(session.send(on_stream("stream.stop", 2u)) == GM_OK, "a stop is still accepted");
    check(gm_control_session_set_microphone_permitted(&session.value, 2u) == GM_BAD_ARGUMENT, "permission is a flag");
}

void test_alone() {
    Session session;
    check(session.send(start(1u)) == GM_STATE_CONFLICT && session.open(), "a start before the open is refused");
    Session microphone;
    check(microphone.send(kOpenMicrophone) == GM_OK && microphone.action.stream_id == 1u &&
              microphone.action.key_epoch == 1u && microphone.action.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN &&
              microphone.action.profile.channels == 1u && microphone.action.packet_interval_us == 5000u &&
              std::strcmp(microphone.action.path_state, "probing") == 0, "it opens with no speaker stream");
    check(microphone.send(kOpenMicrophone) == GM_OK && microphone.action.stream_id == 1u, "there is never a second one");
    check(microphone.send(start(1u)) == GM_STATE_CONFLICT, "it needs a validated path");
    check(microphone.validate(1u, 1u) == GM_OK && microphone.action.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN, "path");
    for (int repeat = 0; repeat < 3; ++repeat) {
        check(microphone.send(start(1u)) == GM_OK && microphone.action.first_media_timestamp[0] == '\0' &&
                  std::strcmp(microphone.action.state, "started") == 0, "it starts");
        check(microphone.send(start(1u)) == GM_OK, "a repeated start is harmless");
        check(microphone.send(on_stream("stream.stop", 1u)) == GM_OK && microphone.value.microphone.path_validated != 0u,
              "a stop keeps the path for a quick restart");
    }
    check(microphone.value.streams_started == 3u && microphone.value.streams_stopped == 3u, "starts and stops are counted");
    check(microphone.value.state == GM_CONTROL_SESSION_STATE_BOUND, "the speaker state is untouched");
    check(microphone.send(kOpenSpeakers) == GM_OK && microphone.action.stream_id == 2u, "speakers can join later");
    check(microphone.send(on_stream("stream.close", 1u)) == GM_OK && microphone.action.stream_id == 1u, "it closes");
    check(microphone.send(on_stream("stream.close", 1u)) == GM_OK, "a repeated close is harmless");
    check(microphone.send(kOpenMicrophone) == GM_OK && microphone.action.stream_id == 3u, "stream IDs are not reused");
    check(microphone.send("\"session.close\"") == GM_OK && microphone.value.microphone.stream_id == 0u, "a session close ends it");

    Session timestamped;
    check(timestamped.send(kOpenMicrophone) == GM_OK && timestamped.validate(1u, 1u) == GM_OK &&
              timestamped.send(on_stream("stream.start", 1u, ",\"first_media_timestamp\":\"0\"")) == GM_STATE_CONFLICT,
          "Windows cannot choose the microphone's timestamps");
}

void test_together() {
    Session session;
    const std::string first = ",\"first_media_timestamp\":\"240\"";
    check(session.send(kOpenSpeakers) == GM_OK && session.send(kOpenMicrophone) == GM_OK, "both open");
    check(session.validate(1u, 1u) == GM_OK && session.send(on_stream("stream.start", 1u, first)) == GM_OK, "speakers start");
    check(session.send(start(2u)) == GM_STATE_CONFLICT, "one path does not validate the other stream");
    check(session.validate(2u, 1u) == GM_OK && session.send(start(2u)) == GM_OK, "microphone starts");

    check(session.send(on_stream("stream.rekey", 2u, ",\"key_epoch\":2")) == GM_OK && session.action.key_epoch == 2u &&
              session.action.stream_id == 2u, "the microphone changes keys");
    check(session.value.key_epoch == 1u && session.value.path_validated != 0u &&
              session.value.state == GM_CONTROL_SESSION_STATE_STREAMING, "without touching the speakers");
    check(session.value.microphone.started != 0u, "and keeps running");
    check(session.validate(2u, 1u) == GM_STATE_CONFLICT && session.validate(2u, 2u) == GM_OK, "only new keys validate it");
    check(session.send(on_stream("stream.rekey", 2u, ",\"key_epoch\":2")) == GM_OK, "a repeated rekey is harmless");
    check(session.send(on_stream("stream.rekey", 2u, ",\"key_epoch\":4")) == GM_STATE_CONFLICT, "epochs cannot be skipped");
    check(session.send(on_stream("stream.rekey", 1u, ",\"key_epoch\":2")) == GM_OK &&
              session.value.microphone.path_validated != 0u, "the speakers change keys without touching the microphone");

    check(session.send(on_stream("stream.close", 1u)) == GM_OK && session.value.microphone.started != 0u,
          "closing the speakers leaves the microphone running");
    check(session.send(kOpenSpeakers) == GM_OK && session.action.stream_id == 3u, "speakers reopen with a new ID");
    check(session.send(on_stream("stream.stop", 9u)) == GM_STATE_CONFLICT && session.open(), "an unknown stream is refused");
    check(session.send(start(3u)) == GM_STATE_CONFLICT && session.open(),
          "a microphone start does not start the speakers");
    check(session.send(on_stream("stream.start", 3u)) == GM_BAD_MESSAGE && !session.open(),
          "a start with neither a timestamp nor a direction is malformed");
}

void test_headers() {
    const auto check_stream = [](uint32_t kind, uint32_t direction, uint32_t length, uint32_t stream, uint32_t audio) {
        gm_media_header header{};
        header.struct_size = sizeof(header);
        header.abi_version = GM_ABI_VERSION;
        header.kind = kind;
        header.stream_id = stream;
        header.direction = direction;
        header.key_epoch = 1u;
        header.payload_length = length;
        return gm_media_header_check_stream(&header, 2u, audio);
    };
    constexpr uint32_t to_apple = GM_MEDIA_DIRECTION_WIN_TO_APPLE;
    constexpr uint32_t to_win = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
    // Between members only the way of the audio counts, whichever end sends it.
    for (const uint32_t audio : {uint32_t{to_apple}, uint32_t{to_win}}) {
        const uint32_t back = audio == to_apple ? uint32_t{to_win} : uint32_t{to_apple};
        const auto member = [&](uint32_t kind, uint32_t direction, uint32_t length, uint32_t stream_kind) {
            gm_media_header header{};
            header.struct_size = sizeof(header);
            header.abi_version = GM_ABI_VERSION;
            header.kind = kind;
            header.direction = direction;
            header.stream_id = 2u;
            header.key_epoch = 1u;
            header.payload_length = length;
            check(gm_member_media_check(&header, 4u, stream_kind, audio) == GM_BAD_MESSAGE, "another member stream's packet");
            return gm_member_media_check(&header, 2u, stream_kind, audio) == GM_OK;
        };
        check(member(GM_MEDIA_KIND_AUDIO, audio, 960u, GM_GROUP_SOUND) && !member(GM_MEDIA_KIND_AUDIO, back, 960u, GM_GROUP_SOUND), "sound goes one way");
        check(member(GM_MEDIA_KIND_AUDIO, audio, 480u, GM_GROUP_MICROPHONE) && !member(GM_MEDIA_KIND_AUDIO, audio, 960u, GM_GROUP_MICROPHONE),
              "a microphone has one length");
        for (const uint32_t kind : {uint32_t{GM_GROUP_SOUND}, uint32_t{GM_GROUP_MICROPHONE}}) {
            check(member(GM_MEDIA_KIND_PATH_CHALLENGE, audio, 12u, kind) && !member(GM_MEDIA_KIND_PATH_CHALLENGE, back, 12u, kind), "the sender challenges");
            check(member(GM_MEDIA_KIND_PATH_RESPONSE, back, 12u, kind) && !member(GM_MEDIA_KIND_PATH_RESPONSE, audio, 12u, kind), "the receiver answers");
        }
        check(member(GM_MEDIA_KIND_FEEDBACK, back, GM_FEEDBACK_PAYLOAD_BYTES, GM_GROUP_SOUND) &&
                  !member(GM_MEDIA_KIND_FEEDBACK, audio, GM_FEEDBACK_PAYLOAD_BYTES, GM_GROUP_SOUND) &&
                  !member(GM_MEDIA_KIND_FEEDBACK, back, GM_FEEDBACK_PAYLOAD_BYTES, GM_GROUP_MICROPHONE),
              "only sound has feedback");
    }
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_win, 480u, 2u, to_win) == GM_OK, "microphone audio fits its stream");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_apple, 960u, 2u, to_apple) == GM_OK, "speaker audio fits its stream");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_apple, 960u, 2u, to_win) == GM_BAD_MESSAGE, "speaker audio on the microphone");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_win, 480u, 2u, to_apple) == GM_BAD_MESSAGE, "microphone audio on the speakers");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_win, 960u, 2u, to_win) == GM_BAD_MESSAGE, "a wrong microphone length");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_win, 480u, 1u, to_win) == GM_BAD_MESSAGE, "another stream's packet");
    check(check_stream(GM_MEDIA_KIND_PATH_CHALLENGE, to_apple, 12u, 2u, to_win) == GM_OK, "Windows challenges either path");
    check(check_stream(GM_MEDIA_KIND_PATH_RESPONSE, to_win, 12u, 2u, to_win) == GM_OK, "the Mac answers either path");
    check(check_stream(GM_MEDIA_KIND_FEEDBACK, to_win, 32u, 2u, to_apple) == GM_OK, "the speakers have feedback");
    check(check_stream(GM_MEDIA_KIND_FEEDBACK, to_win, 32u, 2u, to_win) == GM_BAD_MESSAGE, "the microphone has none");
    check(check_stream(GM_MEDIA_KIND_AUDIO, to_win, 480u, 2u, 0u) == GM_BAD_ARGUMENT, "a stream has a direction");
}

}

void test_permitted_event() {
    gm_control_message_info info{};
    check(parse("{\"v\":1,\"type\":\"event.microphone.permitted\"}", &info) == GM_OK &&
              info.kind == GM_CONTROL_EVENT_MICROPHONE_PERMITTED,
          "the permitted event parses");
    check(parse("{\"v\":1,\"type\":\"event.microphone.permitted\",\"stream_id\":2}") == GM_BAD_MESSAGE,
          "the permitted event has no other fields");
}

int main() {
    test_permitted_event();
    test_messages();
    test_negotiation();
    test_permission();
    test_alone();
    test_together();
    test_headers();
    return failures == 0 ? 0 : 1;
}
