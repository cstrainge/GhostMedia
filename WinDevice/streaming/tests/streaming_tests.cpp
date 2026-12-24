// Runs StreamSession against an in-process Apple output server on loopback. The
// server uses the shared control state machine, so lifecycle mistakes are caught.

#include "loopback_source.h"
#include "server_announcer.h"
#include "stream_session.h"
#include "stream_supervisor.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace ghostmedia::win;
using std::chrono::milliseconds;

constexpr char kServerId[] = "01234567-89ab-cdef-0123-456789abcdef";
constexpr char kBootId[] = "11111111-2222-3333-4444-555555555555";
constexpr char kSessionId[] = "00112233445566778899aabbccddeeff";
constexpr char kProfile[] =
    "{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":2,\"channel_layout\":\"stereo\","
    "\"frames_per_packet\":240}";

int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + ": " + gm_status_string(status) + ": " +
                                 gm_runtime_last_error());
    }
}

struct IdentityDeleter {
    void operator()(gm_runtime_identity *identity) const { gm_runtime_identity_destroy(identity); }
};
struct Identity {
    std::unique_ptr<gm_runtime_identity, IdentityDeleter> value;
    SpkiDigest digest{};

    Identity() {
        gm_runtime_identity *identity = nullptr;
        require(gm_runtime_identity_generate(&identity), "identity");
        value.reset(identity);
        require(gm_runtime_identity_spki_sha256(identity, gm_mut_bytes{digest.data(), digest.size()}), "digest");
    }
};

struct AudioPacket {
    uint64_t sequence = 0u;
    uint64_t timestamp = 0u;
    uint32_t epoch = 0u;
    size_t start_index = 0u;  // How many stream.start requests preceded it.
    std::vector<uint8_t> payload;
};

// A clipboard that is only a variable.
class TestClipboard final : public ClipboardEndpoint {
public:
    using Bytes = std::vector<uint8_t>;

    explicit TestClipboard(uint8_t key = 1u) : group_(ClipboardKey{key}) {}
    ClipboardGroup &group() override { return group_; }

    bool enabled() const override { return on; }
    void begin(std::shared_ptr<ClipboardExchange> exchange) override {
        const std::lock_guard lock(mutex_);
        exchange_ = std::move(exchange);
        ++begins;
    }
    void end(const std::shared_ptr<ClipboardExchange> &) override {
        const std::lock_guard lock(mutex_);
        if (exchange_) {
            exchange_->end();
            exchange_ = nullptr;
            ++ends;
        }
    }
    uint32_t read(uint64_t copy, uint32_t, Bytes &contents) override {
        const std::lock_guard lock(mutex_);
        contents = here_;
        return copy == copy_ ? 0u : GM_CLIPBOARD_REFUSED_CHANGED;
    }
    void offered(const ClipboardExchange &, uint32_t change, uint32_t, bool) override { promise = change; }

    void copy(Bytes contents, uint32_t format) {
        std::shared_ptr<ClipboardExchange> exchange;
        uint64_t copy = 0u;
        {
            const std::lock_guard lock(mutex_);
            here_ = std::move(contents);
            copy = ++copy_;
            exchange = exchange_;
        }
        promise = 0u;
        if (exchange) {
            group_.copied(copy, 1u << format);
            exchange->copied_here();
        }
    }
    // As an app would, so it blocks.
    std::shared_ptr<ClipboardPaste> paste(uint32_t format) {
        std::shared_ptr<ClipboardExchange> exchange;
        {
            const std::lock_guard lock(mutex_);
            exchange = exchange_;
        }
        if (!exchange) {
            return std::make_shared<ClipboardPaste>();
        }
        const auto result = exchange->paste(promise, format, std::chrono::steady_clock::now());
        exchange->wait(result);
        return result;
    }
    bool connected() const { return begins > ends; }

    std::atomic<bool> on{true};
    std::atomic<uint32_t> begins{0u};
    std::atomic<uint32_t> ends{0u};
    std::atomic<uint32_t> promise{0u};

private:
    ClipboardGroup group_;
    std::mutex mutex_;
    std::shared_ptr<ClipboardExchange> exchange_;
    Bytes here_;
    uint64_t copy_ = 0u;
};

class TestServer {
public:
    TestServer(const Identity &server, const Identity &client, uint16_t listen_port = 0u,
               uint32_t accept_ms = 5000u)
        : server_(server), client_(client), accept_ms_(accept_ms) {
        require(gm_runtime_tcp_listen_ipv4(listen_port, 5000u, &listener_), "listen");
        require(gm_runtime_tcp_local_port(listener_, &port), "listen port");
        require(gm_runtime_udp_bind_ipv4(0u, 100u, &udp_), "UDP bind");
        require(gm_runtime_udp_local_port(udp_, &udp_port_), "UDP port");
        control_ = std::thread([this] {
            try {
                serve();
            } catch (const std::exception &error) {
                failure = error.what();
            }
            closing_ = true;
        });
    }

    ~TestServer() {
        finish();
        gm_runtime_tls_session_destroy(tls_);
        gm_runtime_tcp_socket_destroy(connection_);
        gm_runtime_udp_socket_destroy(udp_);
        gm_runtime_tcp_socket_destroy(listener_);
    }

    void finish() {
        if (control_.joinable()) {
            control_.join();
        }
        if (media_.joinable()) {
            media_.join();
        }
        stop_video();
        stop_input();
        stop_clipboard();
    }

    uint16_t port = 0u;
    std::atomic<bool> answer_challenges{true};
    std::atomic<bool> vanish{false};  // Drops the connection at the next request.
    std::atomic<size_t> packets{0u};
    std::atomic<bool> permit_microphone{true};
    std::atomic<bool> announce_grants{false};    // Sends event.microphone.permitted.
    std::atomic<bool> withdraw_briefly{false};   // Withdraws and restores before one response.
    std::atomic<bool> repeat_grant{false};       // Announces a grant that changed nothing.
    std::atomic<bool> answer_microphone_challenges{true};
    std::atomic<int> conflicts{0};  // Microphone starts to refuse with STATE_CONFLICT.
    std::atomic<uint32_t> microphone_requests{0u};
    std::atomic<bool> permit_camera{true};
    std::atomic<bool> camera_available{true};
    std::atomic<bool> drop_video{false};       // Closes the next or current video connection once.
    std::atomic<bool> fail_capture{false};     // Also announces it, just before a later response.
    std::atomic<bool> silent_video{false};     // Sends no more frames on the current connection.
    std::atomic<bool> oversized_video{false};  // Announces a frame that is too large, once.
    std::atomic<uint32_t> camera_starts{0u};
    std::atomic<uint32_t> camera_requests{0u};
    std::atomic<uint32_t> camera_stops{0u};
    std::atomic<uint32_t> keyframe_requests{0u};
    std::atomic<uint32_t> attached{0u};
    std::atomic<bool> unknown_camera{false};   // Behaves like an app from before the camera.
    std::atomic<bool> unknown_clipboard{false};
    std::atomic<uint32_t> clipboard_starts{0u};
    std::atomic<uint32_t> clipboard_stops{0u};
    std::atomic<uint32_t> clipboard_attached{0u};
    std::atomic<bool> drop_clipboard{false};      // Closes the current clipboard connection once.
    std::atomic<bool> malformed_clipboard{false}; // Sends an unknown message once.
    std::atomic<bool> clipboard_wrong{false};
    TestClipboard clipboard{2u};
    std::atomic<bool> unknown_input{false};    // Behaves like 0.1.0.
    std::atomic<uint32_t> rejected_hellos{0u};
    std::atomic<uint32_t> input_starts{0u};
    std::atomic<uint32_t> input_stops{0u};
    std::atomic<uint32_t> input_attached{0u};
    std::atomic<bool> drop_input{false};      // Closes the current input connection once.
    std::atomic<bool> malformed_input{false}; // Sends an unknown message once.
    std::atomic<bool> skip_sequence{false};   // Leaves out a sequence number once.
    std::atomic<bool> split_input{false};     // Sends each message in two parts.
    std::atomic<uint32_t> input_moves{0u};
    std::atomic<uint32_t> input_clicks{0u};
    std::atomic<int32_t> input_total{0};
    std::atomic<bool> input_wrong{false};
    // Read these only after finish().
    std::string failure;
    bool closed_cleanly = false;
    uint32_t pings = 0u;
    uint32_t challenges = 0u;
    std::vector<uint64_t> starts;
    std::vector<AudioPacket> audio;
    bool microphone_offered = false;
    uint32_t microphone_starts = 0u;
    uint32_t microphone_stops = 0u;
    uint32_t microphone_opens = 0u;
    uint32_t microphone_rekeys = 0u;

private:
    void serve() {
        require(gm_runtime_tcp_accept(listener_, accept_ms_, &connection_), "accept");
        require(gm_runtime_tls_server_create(connection_, server_.value.get(),
                                             gm_bytes{client_.digest.data(), client_.digest.size()}, &tls_),
                "TLS setup");
        require(gm_runtime_tls_handshake(tls_), "TLS handshake");

        std::vector<uint8_t> first = receive();
        const auto unknown = [&] {
            const std::string text(first.begin(), first.end());
            return (unknown_camera && text.find("\"camera\"") != std::string::npos) ||
                   (unknown_input && text.find("\"input\"") != std::string::npos) ||
                   (unknown_clipboard && text.find("\"clipboard\"") != std::string::npos);
        };
        while (unknown()) {
            gm_runtime_tls_session_destroy(tls_);
            tls_ = nullptr;
            gm_runtime_tcp_socket_destroy(connection_);
            connection_ = nullptr;
            ++rejected_hellos;
            require(gm_runtime_tcp_accept(listener_, accept_ms_, &connection_), "another accept");
            require(gm_runtime_tls_server_create(connection_, server_.value.get(),
                                                 gm_bytes{client_.digest.data(), client_.digest.size()}, &tls_),
                    "TLS setup");
            require(gm_runtime_tls_handshake(tls_), "TLS handshake");
            first = receive();
        }

        gm_control_session_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        config.role = GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER;
        config.camera_supported = 1u;
        config.input_supported = 1u;
        config.clipboard_supported = 1u;
        config.apple_udp_port = udp_port_;
        config.max_audio_subscribers = 1u;
        config.playout_target_ms_min = 15u;
        config.playout_target_ms_max = 120u;
        config.output_available = 1u;
        config.microphone_supported = 1u;
        std::memcpy(config.server_id, kServerId, sizeof(kServerId));
        std::memcpy(config.boot_id, kBootId, sizeof(kBootId));
        std::memcpy(config.session_id, kSessionId, sizeof(kSessionId));
        gm_control_session session{};
        session.struct_size = sizeof(session);
        require(gm_control_session_init(&config, &session), "control session");

        while (session.state != GM_CONTROL_SESSION_STATE_CLOSED) {
            const std::vector<uint8_t> json = first.empty() ? receive() : std::exchange(first, {});
            if (vanish) {
                return;
            }
            gm_control_action action{};
            action.struct_size = sizeof(action);
            {
                std::lock_guard lock(mutex_);
                for (const auto &[stream, epoch] : answered_) {
                    (void)gm_control_session_mark_path_validated(&session, stream, epoch, &action);
                }
                answered_.clear();
            }
            if (withdraw_briefly.exchange(false)) {
                apply_permission(session, false);
            }
            apply_permission(session, permit_microphone);
            apply_camera(session);
            if (repeat_grant.exchange(false)) {
                send_frame(kPermitted);
            }
            action = gm_control_action{};
            action.struct_size = sizeof(action);
            const std::string text(json.begin(), json.end());
            const bool microphone_start =
                text.find("stream.start") != std::string::npos && text.find("apple_to_win") != std::string::npos;
            if (text.find("apple_to_win") != std::string::npos) {
                ++microphone_requests;
            }
            if (microphone_start && conflicts > 0) {
                --conflicts;
                gm_control_message_info info{};
                info.struct_size = sizeof(info);
                (void)gm_control_parse_message(gm_bytes{json.data(), json.size()}, &info);
                send_json(info.id, "error", "\"code\":\"STATE_CONFLICT\",\"message\":\"\",\"retryable\":true");
                continue;
            }
            if (session.camera.stream_id != 0u && text.find("stream.start") != std::string::npos &&
                text.find("\"stream_id\":" + std::to_string(session.camera.stream_id) + ",") != std::string::npos) {
                ++camera_requests;
                if (permit_camera && !camera_available) {
                    gm_control_message_info info{};
                    info.struct_size = sizeof(info);
                    (void)gm_control_parse_message(gm_bytes{json.data(), json.size()}, &info);
                    send_json(info.id, "error", "\"code\":\"DEVICE_UNAVAILABLE\",\"message\":\"\",\"retryable\":true");
                    continue;
                }
            }
            const gm_status status =
                gm_control_session_ingest(&session, gm_bytes{json.data(), json.size()}, 1u, &action);
            if (status == GM_UNAUTHORIZED) {
                send_json(action.response_id, "error", "\"code\":\"FORBIDDEN\",\"message\":\"\",\"retryable\":false");
                continue;
            }
            require(status, ("control request " + text).c_str());
            microphone_offered = microphone_offered || action.microphone != 0u;
            respond(action);
        }
        closed_cleanly = true;
    }

    std::vector<uint8_t> receive() {
        std::vector<uint8_t> frame(GM_CONTROL_FRAME_HEADER_BYTES);
        require(gm_runtime_tls_receive_exact(tls_, gm_mut_bytes{frame.data(), frame.size()}), "receive");
        gm_control_frame_info info{};
        info.struct_size = sizeof(info);
        (void)gm_control_peek_frame(gm_bytes{frame.data(), frame.size()}, &info);
        std::vector<uint8_t> json(info.payload_length);
        require(gm_runtime_tls_receive_exact(tls_, gm_mut_bytes{json.data(), json.size()}), "receive");
        return json;
    }

    // Answers the microphone's stream requests.
    std::string microphone_result(const gm_control_action &action) {
        const std::string stream = "\"stream_id\":" + std::to_string(action.stream_id);
        const std::string epoch = ",\"key_epoch\":" + std::to_string(action.key_epoch);
        std::lock_guard lock(mutex_);
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT:
            ++microphone_opens;
            add_epoch(action.stream_id, action.key_epoch);
            microphone_ = {action.stream_id, action.key_epoch};
            return stream + epoch +
                   ",\"profile\":{\"codec\":\"pcm_s16le\",\"sample_rate_hz\":48000,\"channels\":1,"
                   "\"channel_layout\":\"mono\",\"frames_per_packet\":240},"
                   "\"packet_interval_us\":5000,\"path_state\":\"probing\"";
        case GM_CONTROL_ACTION_SEND_STREAM_START_RESULT:
            ++microphone_starts;
            capturing_ = true;
            microphone_timestamp_ += 48'000u;
            stale_packets_ = 3;  // Some audio from before the start arrives after it.
            return "\"state\":\"started\",\"first_media_timestamp\":\"" + std::to_string(microphone_timestamp_) + "\"";
        case GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT:
            ++microphone_stops;
            capturing_ = false;
            return stream + ",\"state\":\"stopped\"";
        case GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT:
            capturing_ = false;
            return stream + ",\"state\":\"closed\"";
        case GM_CONTROL_ACTION_SEND_STREAM_REKEY_RESULT:
            ++microphone_rekeys;
            add_epoch(action.stream_id, action.key_epoch);
            return stream + epoch + ",\"state\":\"rekeying\"";
        default:
            throw std::runtime_error("unexpected microphone action");
        }
    }

    // Sends the next microphone packet to the last validated path. Every sample holds the
    // packet's number, so the receiver can check it.
    void send_microphone() {
        std::lock_guard lock(mutex_);
        if (!capturing_ || microphone_port_ == 0u) {
            return;
        }
        uint64_t timestamp = 0u;
        if (stale_packets_ > 0) {
            timestamp = microphone_timestamp_ - 240u * static_cast<uint64_t>(stale_packets_--);
        } else {
            timestamp = microphone_timestamp_;
            microphone_timestamp_ += 240u;
        }
        std::vector<uint8_t> payload(GM_MICROPHONE_PAYLOAD_BYTES);
        const uint64_t number = timestamp / 240u;
        for (size_t index = 0u; index < payload.size(); index += 2u) {
            payload[index] = static_cast<uint8_t>(number & 0xffu);
            payload[index + 1u] = static_cast<uint8_t>((number >> 8u) & 0x7fu);
        }
        send("127.0.0.1", microphone_port_, GM_MEDIA_KIND_AUDIO, payload, microphone_.first, microphone_.second,
             epochs_.at(microphone_).reverse.media_key, timestamp);
    }

    void respond(const gm_control_action &action) {
        std::string result;
        if (action.clipboard_stream != 0u) {
            send_json(action.response_id, "result", clipboard_result(action));
            return;
        }
        if (action.input_stream != 0u) {
            send_json(action.response_id, "result", input_result(action));
            return;
        }
        if (action.video_profile.codec != GM_VIDEO_CODEC_UNKNOWN) {
            send_json(action.response_id, "result", camera_result(action));
            return;
        }
        if (action.direction == GM_MEDIA_DIRECTION_APPLE_TO_WIN) {
            send_json(action.response_id, "result", microphone_result(action));
            return;
        }
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_SESSION_HELLO_RESULT:
            result = std::string("\"version\":1,\"role\":\"apple-output-server\",\"server_id\":\"") + kServerId +
                     "\",\"session_id\":\"" + kSessionId + "\",\"boot_id\":\"" + kBootId +
                     "\",\"udp_port\":" + std::to_string(udp_port_) +
                     ",\"capabilities\":{\"audio_send\":false,\"audio_receive\":true,\"microphone\":" +
                     (action.microphone != 0u ? "true" : "false") + ","
                     "\"camera\":" + (action.camera != 0u && !unknown_camera ? "true" : "false") +
                     (action.input_offered != 0u ? ",\"input\":true" : "") +
                     (action.clipboard_offered != 0u ? ",\"clipboard\":true" : "") + ",\"audio_profiles\":[" + kProfile +
                     "]},\"limits\":{\"max_audio_subscribers\":1,\"playout_target_ms_min\":15,"
                     "\"playout_target_ms_max\":120}";
            break;
        case GM_CONTROL_ACTION_SEND_TRANSPORT_BIND_RESULT:
            result = "\"udp_port\":" + std::to_string(udp_port_) + ",\"path_state\":\"bound\"";
            break;
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT: {
            {
                std::lock_guard lock(mutex_);
                add_epoch(1u, 1u);
            }
            media_ = std::thread([this] { receive_media(); });
            result = std::string("\"stream_id\":1,\"key_epoch\":1,\"profile\":") + kProfile +
                     ",\"packet_interval_us\":5000,\"path_state\":\"probing\"";
            break;
        }
        case GM_CONTROL_ACTION_SEND_STREAM_START_RESULT: {
            std::lock_guard lock(mutex_);
            starts.push_back(std::stoull(action.first_media_timestamp));
            result = "\"state\":\"started\"";
            break;
        }
        case GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT:
            result = "\"stream_id\":1,\"state\":\"stopped\"";
            break;
        case GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT:
            result = "\"stream_id\":1,\"state\":\"closed\"";
            break;
        case GM_CONTROL_ACTION_SEND_STREAM_REKEY_RESULT:
            {
                std::lock_guard lock(mutex_);
                add_epoch(1u, action.key_epoch);
            }
            result = "\"stream_id\":1,\"key_epoch\":" + std::to_string(action.key_epoch) + ",\"state\":\"rekeying\"";
            break;
        case GM_CONTROL_ACTION_SEND_PING_RESULT:
            ++pings;
            result = std::string("\"token\":\"") + action.token + "\",\"monotonic_ns\":\"1\"";
            break;
        case GM_CONTROL_ACTION_SEND_SESSION_CLOSE_RESULT:
            result = "\"state\":\"closed\"";
            break;
        default:
            throw std::runtime_error("unexpected control action");
        }
        send_json(action.response_id, "result", result);
    }

    // Control thread, before each response. The video connection has closed long before.
    void apply_camera(gm_control_session &session) {
        const bool permitted = permit_camera;
        const bool ended = capture_ended_.exchange(false);
        if (session.camera.started != 0u && (ended || !permitted)) {
            stop_video();
            session.camera.started = 0u;
            send_frame("{\"v\":1,\"type\":\"event.stream.stopped\",\"stream_id\":" + std::to_string(session.camera.stream_id) +
                       ",\"reason\":\"" + (permitted ? "capture_ended" : "permission_withdrawn") + "\"}");
        }
        (void)gm_control_session_set_camera_permitted(&session, permitted ? 1u : 0u);
        if (permitted && !camera_was_permitted_) {
            send_frame("{\"v\":1,\"type\":\"event.camera.permitted\"}");
        }
        camera_was_permitted_ = permitted;
    }

    std::string camera_result(const gm_control_action &action) {
        const std::string stream = "\"stream_id\":" + std::to_string(action.stream_id);
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT:
            return stream + ",\"profile\":{\"codec\":\"h264\",\"width\":1280,\"height\":720,\"frames_per_second\":30}";
        case GM_CONTROL_ACTION_SEND_STREAM_START_RESULT: {
            stop_video();
            const uint8_t token = static_cast<uint8_t>(++camera_starts);
            stopping_video_ = false;
            video_ = std::thread([this, token, id = action.stream_id] {
                try {
                    send_video(token, id);
                } catch (const std::exception &error) {
                    if (!stopping_video_) {
                        std::cout << "test video ended: " << error.what() << '\n';
                    }
                }
            });
            std::string text;
            for (size_t index = 0u; index < GM_VIDEO_TOKEN_BYTES; ++index) {
                text += "0123456789abcdef"[token >> 4u];
                text += "0123456789abcdef"[token & 15u];
            }
            return "\"state\":\"started\",\"attach_token\":\"" + text + "\"";
        }
        case GM_CONTROL_ACTION_SEND_CAMERA_KEYFRAME_RESULT:
            ++keyframe_requests;
            keyframe_due_ = true;
            return stream + ",\"state\":\"requested\"";
        case GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT:
            ++camera_stops;
            stop_video();
            return stream + ",\"state\":\"stopped\"";
        case GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT:
            stop_video();
            return stream + ",\"state\":\"closed\"";
        default:
            throw std::runtime_error("unexpected camera action");
        }
    }

    void stop_video() {
        stopping_video_ = true;
        if (video_.joinable()) {
            video_.join();
        }
    }

    // One video connection. Each frame's payload is its keyframe flag and its number.
    void send_video(uint8_t token, uint32_t stream) {
        gm_runtime_tcp_socket *tcp = nullptr;
        require(gm_runtime_tcp_accept(listener_, accept_ms_, &tcp), "video accept");
        gm_runtime_tls_session *tls = nullptr;
        struct Cleanup {
            gm_runtime_tcp_socket *&tcp;
            gm_runtime_tls_session *&tls;
            ~Cleanup() {
                gm_runtime_tls_session_destroy(tls);
                gm_runtime_tcp_socket_destroy(tcp);
            }
        } cleanup{tcp, tls};
        require(gm_runtime_tls_server_create(tcp, server_.value.get(),
                                             gm_bytes{client_.digest.data(), client_.digest.size()}, &tls), "video TLS");
        require(gm_runtime_tls_handshake(tls), "video handshake");
        std::array<uint8_t, GM_VIDEO_ATTACH_BYTES> bytes{};
        require(gm_runtime_tls_receive_exact(tls, gm_mut_bytes{bytes.data(), bytes.size()}), "attach");
        gm_video_attach attach{};
        attach.struct_size = sizeof(attach);
        require(gm_video_decode_attach(gm_bytes{bytes.data(), bytes.size()}, &attach), "attach");
        const SessionId session = decode_session_id(kSessionId);
        if (attach.stream_id != stream || std::memcmp(attach.session_id, session.data(), session.size()) != 0 ||
            std::any_of(std::begin(attach.token), std::end(attach.token), [&](uint8_t byte) { return byte != token; })) {
            throw std::runtime_error("the attach does not match");
        }
        ++attached;
        keyframe_due_ = true;
        for (uint32_t number = 1u; !stopping_video_; ++number) {
            std::this_thread::sleep_for(milliseconds(10));
            if (drop_video.exchange(false)) {
                return;
            }
            if (fail_capture.exchange(false)) {
                capture_ended_ = true;
                return;
            }
            if (silent_video) {
                continue;
            }
            const bool key = keyframe_due_.exchange(false);
            std::vector<uint8_t> payload(1u + number % 5'000u, static_cast<uint8_t>(number));
            payload[0] = key ? 1u : 0u;
            gm_video_frame_header header{};
            header.struct_size = sizeof(header);
            header.abi_version = GM_ABI_VERSION;
            header.flags = key ? GM_VIDEO_FRAME_KEYFRAME : 0u;
            header.payload_length = static_cast<uint32_t>(payload.size());
            header.capture_time_us = number * 10'000ull;
            std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> wire{};
            require(gm_video_encode_frame_header(&header, gm_mut_bytes{wire.data(), wire.size()}), "frame header");
            if (number > 5u && oversized_video.exchange(false)) {
                wire[8] = 0x7fu;
            }
            require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), wire.size()}), "video send");
            require(gm_runtime_tls_send_all(tls, gm_bytes{payload.data(), payload.size()}), "video send");
        }
    }

    std::string input_result(const gm_control_action &action) {
        const std::string stream = "\"stream_id\":" + std::to_string(action.stream_id);
        stop_input();
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT:
            return stream + ",\"state\":\"open\"";
        case GM_CONTROL_ACTION_SEND_STREAM_START_RESULT:
            ++input_starts;
            stopping_input_ = false;
            input_ = std::thread([this, id = action.stream_id] {
                try {
                    serve_input(id);
                } catch (const std::exception &error) {
                    std::cout << "test input ended: " << error.what() << '\n';
                }
            });
            return "\"state\":\"started\",\"attach_token\":\"" + std::string(62u, 'c') + "5a\"";
        case GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT:
            ++input_stops;
            return stream + ",\"state\":\"stopped\"";
        case GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT:
            return stream + ",\"state\":\"closed\"";
        default:
            throw std::runtime_error("unexpected input action");
        }
    }

    void stop_input() {
        stopping_input_ = true;
        if (input_.joinable()) {
            input_.join();
        }
    }

    // One input connection that accepts every control and answers every alive.
    void serve_input(uint32_t stream) {
        gm_runtime_tcp_socket *tcp = nullptr;
        gm_runtime_tls_session *tls = nullptr;
        struct Cleanup {
            gm_runtime_tcp_socket *&tcp;
            gm_runtime_tls_session *&tls;
            ~Cleanup() {
                gm_runtime_tls_session_destroy(tls);
                gm_runtime_tcp_socket_destroy(tcp);
            }
        } cleanup{tcp, tls};
        require(gm_runtime_tcp_accept(listener_, accept_ms_, &tcp), "input accept");
        require(gm_runtime_tls_server_create(tcp, server_.value.get(),
                                             gm_bytes{client_.digest.data(), client_.digest.size()}, &tls), "input TLS");
        require(gm_runtime_tls_handshake(tls), "input handshake");
        std::array<uint8_t, GM_INPUT_ATTACH_BYTES> bytes{};
        require(gm_runtime_tls_receive_exact(tls, gm_mut_bytes{bytes.data(), bytes.size()}), "input attach");
        gm_input_attach attach{};
        attach.struct_size = sizeof(attach);
        require(gm_input_decode_attach(gm_bytes{bytes.data(), bytes.size()}, &attach), "input attach");
        const SessionId session = decode_session_id(kSessionId);
        if (attach.stream_id != stream || std::memcmp(attach.session_id, session.data(), session.size()) != 0 ||
            attach.token[0] != 0xccu || attach.token[31] != 0x5au) {
            input_wrong = true;
        }
        ++input_attached;
        uint32_t expected = 0u;
        uint32_t sent = 0u;
        const auto reply = [&](uint32_t kind, uint32_t control, uint64_t time) {
            gm_input_message message{};
            message.struct_size = sizeof(message);
            message.abi_version = GM_ABI_VERSION;
            message.kind = kind;
            message.control = control;
            sent += skip_sequence.exchange(false) ? 2u : 1u;
            message.sequence = sent;
            message.time_us = time;
            std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> wire{};
            require(gm_input_encode_message(&message, gm_mut_bytes{wire.data(), wire.size()}), "input encode");
            if (malformed_input.exchange(false)) {
                wire[0] = 99u;
            }
            const size_t part = split_input ? 9u : wire.size();
            require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), part}), "input send");
            if (part < wire.size()) {
                std::this_thread::sleep_for(milliseconds(30));
                require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data() + part, wire.size() - part}), "input send");
            }
        };
        std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> wire{};
        size_t collected = 0u;
        while (!stopping_input_ && !drop_input.exchange(false)) {
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(tls, 10u, gm_mut_bytes{wire.data() + collected, wire.size() - collected}, &count),
                    "input receive");
            collected += count;
            if (collected < wire.size()) {
                continue;
            }
            collected = 0u;
            if (wire[0] == GM_INPUT_PLACE) { // Returned as the other side sees it.
                gm_desk_message desk{};
                desk.struct_size = sizeof(desk);
                require(gm_desk_decode_message(gm_bytes{wire.data(), wire.size()}, &desk), "desk decode");
                if (desk.sequence != ++expected) {
                    input_wrong = true;
                }
                const gm_desk_place received = desk.place;
                require(gm_desk_flip_place(&received, &desk.place), "desk flip");
                desk.sequence = ++sent;
                require(gm_desk_encode_message(&desk, gm_mut_bytes{wire.data(), wire.size()}), "desk encode");
                require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), wire.size()}), "desk send");
                continue;
            }
            gm_input_message message{};
            message.struct_size = sizeof(message);
            require(gm_input_decode_message(gm_bytes{wire.data(), wire.size()}, &message), "input decode");
            if (message.sequence != ++expected) {
                input_wrong = true;
            }
            if (message.kind == GM_INPUT_ENTER) {
                reply(GM_INPUT_ACCEPT, message.control, 0u);
            } else if (message.kind == GM_INPUT_ALIVE) {
                reply(GM_INPUT_ALIVE_REPLY, message.control, message.time_us);
            } else if (message.kind == GM_INPUT_MOVE) {
                ++input_moves;
                input_total = message.total_x;
            } else if (message.kind == GM_INPUT_BUTTON) {
                // Each click names the movement that must have come before it.
                if (message.total_x != static_cast<int32_t>(message.code) * 1'000) {
                    input_wrong = true;
                }
                ++input_clicks;
            }
        }
    }

    std::string clipboard_result(const gm_control_action &action) {
        const std::string stream = "\"stream_id\":" + std::to_string(action.stream_id);
        stop_clipboard();
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT:
            return stream + ",\"state\":\"open\"";
        case GM_CONTROL_ACTION_SEND_STREAM_START_RESULT:
            ++clipboard_starts;
            stopping_clipboard_ = false;
            clipboard_ = std::thread([this, id = action.stream_id] {
                try {
                    serve_clipboard(id);
                } catch (const std::exception &error) {
                    std::cout << "test clipboard ended: " << error.what() << '\n';
                }
                clipboard.end(nullptr);
            });
            return "\"state\":\"started\",\"attach_token\":\"" + std::string(62u, 'd') + "a5\"";
        case GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT:
            ++clipboard_stops;
            return stream + ",\"state\":\"stopped\"";
        case GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT:
            return stream + ",\"state\":\"closed\"";
        default:
            throw std::runtime_error("unexpected clipboard action");
        }
    }

    void stop_clipboard() {
        stopping_clipboard_ = true;
        if (clipboard_.joinable()) {
            clipboard_.join();
        }
    }

    // One clipboard connection, by the same rules from the server's side.
    void serve_clipboard(uint32_t stream) {
        gm_runtime_tcp_socket *tcp = nullptr;
        gm_runtime_tls_session *tls = nullptr;
        struct Cleanup {
            gm_runtime_tcp_socket *&tcp;
            gm_runtime_tls_session *&tls;
            ~Cleanup() {
                gm_runtime_tls_session_destroy(tls);
                gm_runtime_tcp_socket_destroy(tcp);
            }
        } cleanup{tcp, tls};
        require(gm_runtime_tcp_accept(listener_, accept_ms_, &tcp), "clipboard accept");
        require(gm_runtime_tls_server_create(tcp, server_.value.get(),
                                             gm_bytes{client_.digest.data(), client_.digest.size()}, &tls), "clipboard TLS");
        require(gm_runtime_tls_handshake(tls), "clipboard handshake");
        std::array<uint8_t, GM_CLIPBOARD_ATTACH_BYTES> bytes{};
        require(gm_runtime_tls_receive_exact(tls, gm_mut_bytes{bytes.data(), bytes.size()}), "clipboard attach");
        gm_clipboard_attach attach{};
        attach.struct_size = sizeof(attach);
        require(gm_clipboard_decode_attach(gm_bytes{bytes.data(), bytes.size()}, &attach), "clipboard attach");
        const SessionId session = decode_session_id(kSessionId);
        if (attach.stream_id != stream || std::memcmp(attach.session_id, session.data(), session.size()) != 0 ||
            attach.token[0] != 0xddu || attach.token[31] != 0xa5u) {
            clipboard_wrong = true;
        }
        const auto exchange = std::make_shared<ClipboardExchange>(clipboard, clipboard.group(), ClipboardKey{1u});
        clipboard.begin(exchange);
        ++clipboard_attached;
        while (!stopping_clipboard_ && !drop_clipboard.exchange(false)) {
            const auto now = std::chrono::steady_clock::now();
            exchange->work();
            std::vector<uint8_t> wire = exchange->next(now);
            if (malformed_clipboard.exchange(false)) {
                wire.assign(GM_CLIPBOARD_HEADER_BYTES, 99u);
            }
            if (!wire.empty()) {
                require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), wire.size()}), "clipboard send");
            }
            std::array<uint8_t, GM_CLIPBOARD_HEADER_BYTES> head{};
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(tls, wire.empty() ? 5u : 0u, gm_mut_bytes{head.data(), 1u}, &count), "clipboard receive");
            if (count == 0u) {
                continue;
            }
            require(gm_runtime_tls_receive_exact(tls, gm_mut_bytes{head.data() + 1, head.size() - 1u}), "clipboard receive");
            gm_clipboard_header header{};
            header.struct_size = sizeof(header);
            require(gm_clipboard_decode_header(gm_bytes{head.data(), head.size()}, &header), "clipboard decode");
            std::vector<uint8_t> payload(header.length);
            if (!payload.empty()) {
                require(gm_runtime_tls_receive_exact(tls, gm_mut_bytes{payload.data(), payload.size()}), "clipboard receive");
            }
            exchange->received(header, std::move(payload), now);
        }
    }

    void apply_permission(gm_control_session &session, bool permitted) {
        (void)gm_control_session_set_microphone_permitted(&session, permitted ? 1u : 0u);
        if (!permitted && stop_capture()) {
            send_frame("{\"v\":1,\"type\":\"event.stream.stopped\",\"stream_id\":2,"
                       "\"reason\":\"permission_withdrawn\"}");
        }
        if (permitted && !was_permitted_ && microphone_offered && announce_grants) {
            send_frame(kPermitted);
        }
        was_permitted_ = permitted;
    }

    bool stop_capture() {
        std::lock_guard lock(mutex_);
        return std::exchange(capturing_, false);
    }

    // kind is "result" or "error".
    void send_json(uint32_t id, const std::string &kind, const std::string &body) {
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(id) + ",\"type\":\"" + kind + "\",\"" + kind +
                                 "\":{" + body + "}}";
        send_frame(json);
    }

    void send_frame(const std::string &json) {
        std::vector<uint8_t> frame(json.size() + GM_CONTROL_FRAME_HEADER_BYTES);
        size_t written = 0u;
        require(gm_control_encode_frame(gm_bytes{reinterpret_cast<const uint8_t *>(json.data()), json.size()},
                                        gm_mut_bytes{frame.data(), frame.size()}, &written),
                "encode response");
        require(gm_runtime_tls_send_all(tls_, gm_bytes{frame.data(), written}), "send response");
    }

    struct EpochKeys {
        gm_directional_keys forward{};
        gm_directional_keys reverse{};
    };

    // Call with mutex_ held.
    void add_epoch(uint32_t stream, uint32_t epoch) {
        const SessionId id = decode_session_id(kSessionId);
        EpochKeys keys;
        keys.forward = derive_stream_keys(tls_, id, stream, GM_MEDIA_DIRECTION_WIN_TO_APPLE, epoch, client_.digest,
                                          server_.digest);
        keys.reverse = derive_stream_keys(tls_, id, stream, GM_MEDIA_DIRECTION_APPLE_TO_WIN, epoch, server_.digest,
                                          client_.digest);
        epochs_[{stream, epoch}] = keys;
    }

    void send(const char *host, uint16_t port_number, uint32_t kind, const std::vector<uint8_t> &payload,
              uint32_t stream, uint32_t epoch, const uint8_t *key, uint64_t timestamp = 0u) {
        gm_media_header header{};
        header.kind = kind;
        header.direction = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
        const SessionId id = decode_session_id(kSessionId);
        std::memcpy(header.session_id, id.data(), id.size());
        header.stream_id = stream;
        header.key_epoch = epoch;
        header.media_timestamp = timestamp;
        header.sequence = reverse_sequence_++;
        const auto datagram = seal_datagram(header, gm_bytes{payload.data(), payload.size()}, key);
        (void)gm_runtime_udp_send_to(udp_, host, port_number, gm_bytes{datagram.data(), datagram.size()});
    }

    void receive_media() {
        std::array<uint8_t, GM_MEDIA_MAX_DATAGRAM_BYTES> buffer{};
        std::vector<uint8_t> payload;
        while (!closing_) {
            // One microphone packet for each speaker packet keeps real time without a timer.
            if (std::exchange(microphone_due_, false)) {
                send_microphone();
            }
            size_t size = 0u;
            char host[64]{};
            uint16_t source_port = 0u;
            if (gm_runtime_udp_receive_from(udp_, gm_mut_bytes{buffer.data(), buffer.size()}, &size, host,
                                            sizeof(host), &source_port) != GM_OK) {
                continue;
            }
            const gm_bytes datagram{buffer.data(), size};
            gm_media_header header{};
            header.struct_size = sizeof(header);
            if (gm_media_decode_header(datagram, &header) != GM_OK) {
                continue;
            }
            const bool is_challenge = header.kind == GM_MEDIA_KIND_PATH_CHALLENGE;
            EpochKeys keys;
            {
                std::lock_guard lock(mutex_);
                const auto known = epochs_.find({header.stream_id, header.key_epoch});
                if (known == epochs_.end()) {
                    continue;
                }
                keys = known->second;
            }
            if (!open_datagram(datagram, header, is_challenge ? keys.forward.path_key : keys.forward.media_key,
                               payload)) {
                continue;
            }
            if (is_challenge) {
                ++challenges;
                std::lock_guard lock(mutex_);
                const bool microphone = header.stream_id != 1u;
                if (microphone ? answer_microphone_challenges : answer_challenges) {
                    answered_.insert({header.stream_id, header.key_epoch});
                    if (microphone) {
                        microphone_port_ = source_port;
                        microphone_ = {header.stream_id, header.key_epoch};
                    }
                    send(host, source_port, GM_MEDIA_KIND_PATH_RESPONSE, payload, header.stream_id, header.key_epoch,
                         keys.reverse.path_key);
                }
                continue;
            }
            std::lock_guard lock(mutex_);
            if (header.stream_id != 1u) {
                continue;
            }
            audio.push_back({header.sequence, header.media_timestamp, header.key_epoch, starts.size(), payload});
            ++packets;
            microphone_due_ = true;
            if (audio.size() % 100u == 0u) {
                std::vector<uint8_t> feedback(GM_FEEDBACK_PAYLOAD_BYTES);
                feedback[3] = 1u;
                feedback[7] = static_cast<uint8_t>(header.key_epoch);
                send(host, source_port, GM_MEDIA_KIND_FEEDBACK, feedback, 1u, header.key_epoch, keys.reverse.media_key);
            }
        }
    }

    const Identity &server_;
    const Identity &client_;
    const uint32_t accept_ms_;
    gm_runtime_tcp_socket *listener_ = nullptr;
    gm_runtime_tcp_socket *connection_ = nullptr;
    gm_runtime_tls_session *tls_ = nullptr;
    gm_runtime_udp_socket *udp_ = nullptr;
    uint16_t udp_port_ = 0u;
    static constexpr char kPermitted[] = "{\"v\":1,\"type\":\"event.microphone.permitted\"}";
    bool was_permitted_ = true;  // Control thread only.
    bool camera_was_permitted_ = true;  // Control thread only.
    std::atomic<bool> capture_ended_{false};
    std::atomic<bool> stopping_video_{false};
    std::atomic<bool> keyframe_due_{false};
    std::thread video_;
    std::atomic<bool> stopping_input_{false};
    std::thread input_;
    std::atomic<bool> stopping_clipboard_{false};
    std::thread clipboard_;

    // Streams and epochs.
    using KeyId = std::pair<uint32_t, uint32_t>;
    std::map<KeyId, EpochKeys> epochs_;
    std::set<KeyId> answered_;
    KeyId microphone_{};
    bool capturing_ = false;
    uint16_t microphone_port_ = 0u;
    uint64_t microphone_timestamp_ = 0u;
    int stale_packets_ = 0;
    bool microphone_due_ = false;  // Media thread only.
    uint64_t reverse_sequence_ = 77u;
    std::atomic<bool> closing_{false};
    std::mutex mutex_;
    std::thread control_;
    std::thread media_;
};

StreamConfig make_config(const TestServer &server, const Identity &server_identity, const Identity &client) {
    StreamConfig config;
    config.host = "127.0.0.1";
    config.port = server.port;
    config.expected_server_id = kServerId;
    config.identity = client.value.get();
    config.server_digest = server_identity.digest;
    config.path_refresh_interval = milliseconds(500);
    config.path_retry_interval = milliseconds(100);
    config.path_deadline = milliseconds(400);
    config.ping_interval = milliseconds(300);
    return config;
}

void log_line(const std::string &message) {
    std::cout << message << '\n';
}

void check_audio(const TestServer &server) {
    ToneSource tone;
    PcmPacket expected{};
    for (size_t index = 0u; index < server.audio.size(); ++index) {
        const AudioPacket &packet = server.audio[index];
        const bool aligned = packet.timestamp % kFramesPerPacket == server.starts.front() % kFramesPerPacket;
        const bool forward = index == 0u || ((packet.sequence > server.audio[index - 1u].sequence ||
                                              packet.epoch > server.audio[index - 1u].epoch) &&
                                             packet.timestamp > server.audio[index - 1u].timestamp);
        tone.render(packet.timestamp, expected);
        // Both supported hosts are little-endian, like the wire format.
        const bool same = packet.payload.size() == sizeof(expected) &&
                          std::memcmp(packet.payload.data(), expected.data(), sizeof(expected)) == 0;
        if (!aligned || !forward || !same) {
            check(false, "packet " + std::to_string(index) + " has the wrong timestamp, order, or samples");
            return;
        }
    }
}

void test_steady() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamSession session(make_config(server, server_identity, client), log_line);
    session.connect();
    ToneSource tone;
    const std::atomic<bool> stop{false};
    session.run(tone, stop, milliseconds(3000));
    server.finish();

    const StreamStats stats = session.stats();
    std::cout << "sent " << stats.packets_sent << ", max late " << stats.max_late_us << " us, over 2 ms "
              << stats.late_over_2ms << '\n';
    check(server.failure.empty(), "server: " + server.failure);
    check(server.closed_cleanly, "session closes cleanly");
    check(server.starts.size() == 1u && !server.audio.empty() &&
              server.audio.front().timestamp == server.starts.front(),
          "audio begins at the declared start timestamp");
    check(server.audio.size() == stats.packets_sent, "every sent packet arrives and authenticates");
    // 3 s at 200 packets/s. A coarse timer would fall far short or skip packets.
    check(stats.packets_sent + stats.packets_skipped >= 590u && stats.packets_sent + stats.packets_skipped <= 610u,
          "the timeline advances 200 packets per second");
    check(stats.packets_skipped < 30u, "few packets are skipped on an idle path");
    check(stats.paths_validated >= 4u, "the path is refreshed while audio plays");
    check(stats.feedback_received >= 3u, "feedback is accepted");
    check(server.pings >= 5u, "pings continue while audio plays");
    check_audio(server);
}

class StallingSource final : public AudioSource {
public:
    void render(uint64_t first_frame, PcmPacket &packet) override {
        ++calls_;
        if (calls_ == 50u) {
            std::this_thread::sleep_for(milliseconds(50));
        } else if (calls_ == 150u) {
            std::this_thread::sleep_for(milliseconds(200));
        }
        tone_.render(first_frame, packet);
    }

private:
    ToneSource tone_;
    uint32_t calls_ = 0u;
};

void test_stall() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamSession session(make_config(server, server_identity, client), log_line);
    session.connect();
    StallingSource source;
    const std::atomic<bool> stop{false};
    session.run(source, stop, milliseconds(2000));
    server.finish();

    const StreamStats stats = session.stats();
    check(server.failure.empty(), "server: " + server.failure);
    check(server.closed_cleanly, "session closes cleanly");
    check(stats.packets_skipped >= 48u, "stale packets are skipped, not sent late");
    check(stats.restarts >= 1u && server.starts.size() == stats.restarts + 1u,
          "dropping 120 ms restarts the stream once per discontinuity");
    size_t start_index = 0u;
    for (const AudioPacket &packet : server.audio) {
        if (packet.start_index != start_index) {
            start_index = packet.start_index;
            check(packet.timestamp == server.starts[start_index - 1u],
                  "each start is followed by audio at its declared timestamp");
        }
    }
    check(start_index == server.starts.size(), "audio resumes after the restart");
    check_audio(server);
}

void test_server_id() {
    for (const bool accept : {true, false}) {
        const Identity server_identity;
        const Identity client;
        TestServer server(server_identity, client);
        StreamConfig config = make_config(server, server_identity, client);
        config.expected_server_id.clear();
        std::string seen;
        config.accept_server_id = [&](const std::string &id) {
            seen = id;
            return accept;
        };
        bool connected = false;
        {
            StreamSession session(config, log_line);
            try {
                session.connect();
                connected = true;
            } catch (const std::exception &error) {
                check(std::string(error.what()).find("unexpected server") != std::string::npos, error.what());
            }
        }
        server.finish();
        check(seen == kServerId, "the server ID is offered for checking");
        check(connected == accept, "the check decides whether to connect");
        check(server.audio.empty(), "no audio is sent while connecting");
    }
}

void test_rekey() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamConfig config = make_config(server, server_identity, client);
    config.path_refresh_interval = std::chrono::seconds(20);  // Leaves the challenge allowance to rekeys.
    config.rekey_interval = milliseconds(800);
    StreamSession session(config, log_line);
    session.connect();
    ToneSource tone;
    const std::atomic<bool> stop{false};
    session.run(tone, stop, milliseconds(3000));
    server.finish();

    const StreamStats stats = session.stats();
    check(server.failure.empty() && server.closed_cleanly, "the session survives rekeys: " + server.failure);
    check(stats.rekeys == 3u, "keys are replaced on schedule");
    check(stats.restarts == 0u && server.starts.size() == 1u, "a rekey does not restart the stream");
    check(server.audio.size() == stats.packets_sent, "no packet is lost across a rekey");
    check(!server.audio.empty() && server.audio.back().epoch == 4u, "audio moves to the newest keys");
    check(stats.feedback_received >= 4u, "feedback is accepted under the new keys");
    for (size_t index = 1u; index < server.audio.size(); ++index) {
        const AudioPacket &before = server.audio[index - 1u];
        const AudioPacket &after = server.audio[index];
        if (after.epoch != before.epoch) {
            check(after.epoch == before.epoch + 1u && after.timestamp == before.timestamp + kFramesPerPacket,
                  "the timeline is continuous where the keys change");
        }
    }
    check_audio(server);
}

// The server agrees to new keys, but nothing answers under them.
void test_rekey_failure() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamConfig config = make_config(server, server_identity, client);
    config.path_refresh_interval = std::chrono::seconds(20);
    config.rekey_interval = milliseconds(500);
    StreamSession session(config, log_line);
    session.connect();
    server.answer_challenges = false;
    ToneSource tone;
    const std::atomic<bool> stop{false};
    bool failed = false;
    try {
        session.run(tone, stop, milliseconds(3000));
    } catch (const std::exception &error) {
        failed = std::string(error.what()).find("UDP path") != std::string::npos;
    }
    server.finish();
    check(failed, "an unproven path under new keys stops the stream");
    check(session.stats().rekeys == 0u && !server.audio.empty() && server.audio.back().epoch == 1u,
          "audio never uses unproven keys");
}

// Stands in for the Windows microphone.
class TestMicrophone final : public MicrophoneSink {
public:
    uint64_t recording() const override { return current; }
    void begin(uint64_t first_timestamp) override {
        const std::lock_guard lock(mutex_);
        first_ = first_timestamp;
        ++begins;
        fresh_ = 0u;
    }
    void end() override {
        const std::lock_guard lock(mutex_);
        first_.reset();
    }
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override {
        const std::lock_guard lock(mutex_);
        const uint64_t number = timestamp / 240u;
        if (payload.size() != GM_MICROPHONE_PAYLOAD_BYTES || payload[0] != static_cast<uint8_t>(number & 0xffu) ||
            payload[1] != static_cast<uint8_t>((number >> 8u) & 0x7fu)) {
            ++damaged;
        } else if (first_ && timestamp >= *first_) {
            ++fresh_;
        }
    }
    bool active() const {
        const std::lock_guard lock(mutex_);
        return first_.has_value();
    }
    size_t fresh() const {
        const std::lock_guard lock(mutex_);
        return fresh_;
    }

    std::atomic<uint64_t> current{0u};
    std::atomic<uint32_t> begins{0u};
    std::atomic<uint32_t> damaged{0u};

private:
    mutable std::mutex mutex_;
    std::optional<uint64_t> first_;
    size_t fresh_ = 0u;
};

// Streams speakers and a microphone while actions runs on another thread.
void with_microphone(TestServer &server, StreamConfig config, TestMicrophone &microphone, milliseconds length,
                     const std::function<void()> &actions) {
    config.microphone = &microphone;
    StreamSession session(config, log_line);
    session.connect();
    ToneSource tone;
    const std::atomic<bool> stop{false};
    std::thread thread(actions);
    try {
        session.run(tone, stop, length);
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    thread.join();
    server.finish();
    check(server.failure.empty() && server.closed_cleanly, "the session ends cleanly: " + server.failure);
    check(server.audio.size() == session.stats().packets_sent && session.stats().restarts == 0u,
          "the speakers are not disturbed");
    check_audio(server);
    check(microphone.damaged == 0u, "microphone audio arrives intact");
}

void test_microphone() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestMicrophone microphone;
    size_t first = 0u;
    size_t idle = 0u;
    size_t second = 0u;
    with_microphone(server, make_config(server, server_identity, client), microphone, milliseconds(2500), [&] {
        std::this_thread::sleep_for(milliseconds(300));
        idle = microphone.fresh();
        server.conflicts = 1;
        microphone.current = 1u;
        std::this_thread::sleep_for(milliseconds(900));
        first = microphone.fresh();
        microphone.current = 0u;
        std::this_thread::sleep_for(milliseconds(300));
        microphone.current = 2u;
        std::this_thread::sleep_for(milliseconds(600));
        second = microphone.fresh();
        microphone.current = 0u;
        std::this_thread::sleep_for(milliseconds(200));
    });
    check(server.microphone_offered && server.microphone_opens == 1u, "the microphone is negotiated and opened once");
    check(idle == 0u, "nothing is captured before a recording");
    check(first > 80u, "a conflict is retried within the same recording");
    check(second > 80u, "a second recording works");
    check(server.microphone_starts == 2u && server.microphone_stops == 2u, "capture follows the recordings");
}

void test_microphone_permission() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.permit_microphone = false;
    TestMicrophone microphone;
    uint32_t after_open = 0u;
    uint32_t after_recording = 0u;
    size_t granted = 0u;
    uint32_t before_refusal = 0u;
    uint32_t after_refusal = 0u;
    with_microphone(server, make_config(server, server_identity, client), microphone, milliseconds(2800), [&] {
        std::this_thread::sleep_for(milliseconds(300));
        after_open = server.microphone_requests;
        microphone.current = 1u;
        std::this_thread::sleep_for(milliseconds(600));
        after_recording = server.microphone_requests;
        server.permit_microphone = true;  // Takes effect at the next recording.
        microphone.current = 2u;
        std::this_thread::sleep_for(milliseconds(600));
        granted = microphone.fresh();
        microphone.current = 0u;
        std::this_thread::sleep_for(milliseconds(200));
        server.permit_microphone = false;
        before_refusal = server.microphone_requests;
        microphone.current = 3u;
        std::this_thread::sleep_for(milliseconds(700));
        after_refusal = server.microphone_requests;
    });
    check(after_open == 1u, "one open is tried in advance");
    check(after_recording == 2u, "a refused recording asks only once");
    check(granted > 60u, "a new permission works without reconnecting");
    check(after_refusal == before_refusal + 1u, "a refused start is not repeated");
    check(microphone.begins == 1u, "nothing begins without permission");
}

void test_microphone_revoked() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestMicrophone microphone;
    size_t before = 0u;
    size_t regranted = 0u;
    uint32_t requests = 0u;
    uint32_t requests_later = 0u;
    bool ended = false;
    with_microphone(server, make_config(server, server_identity, client), microphone, milliseconds(2600), [&] {
        std::this_thread::sleep_for(milliseconds(200));
        microphone.current = 1u;
        std::this_thread::sleep_for(milliseconds(500));
        before = microphone.fresh();
        server.permit_microphone = false;
        std::this_thread::sleep_for(milliseconds(500));  // Longer than a ping.
        ended = !microphone.active();
        requests = server.microphone_requests;
        std::this_thread::sleep_for(milliseconds(500));
        requests_later = server.microphone_requests;
        server.permit_microphone = true;
        microphone.current = 2u;  // The next recording follows without a pause.
        std::this_thread::sleep_for(milliseconds(500));
        regranted = microphone.fresh();
    });
    check(before > 40u, "the first recording is heard");
    check(ended, "a revoked recording ends at once");
    check(requests == requests_later, "a revoked recording is not asked for again");
    check(microphone.begins == 2u && regranted > 40u, "the next recording works after a new grant");
}

// One recording keeps going while the owner changes their mind.
void test_microphone_regranted() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.announce_grants = true;
    server.permit_microphone = false;
    TestMicrophone microphone;
    uint32_t begins_refused = 0u;
    size_t first = 0u;
    size_t second = 0u;
    size_t third = 0u;
    bool ended = false;
    uint32_t begins_before_repeat = 0u;
    uint32_t begins_after_repeat = 0u;
    StreamConfig config = make_config(server, server_identity, client);
    // At 500 ms this long run would use up the 8 challenges that a stream may send in a minute.
    config.path_refresh_interval = milliseconds(800);
    with_microphone(server, config, microphone, milliseconds(4300), [&] {
        const auto wait = [] { std::this_thread::sleep_for(milliseconds(650)); };  // Two pings.
        microphone.current = 1u;
        wait();
        begins_refused = microphone.begins;
        server.permit_microphone = true;
        wait();
        first = microphone.fresh();
        server.permit_microphone = false;
        wait();
        ended = !microphone.active();
        server.permit_microphone = true;
        wait();
        second = microphone.fresh();
        server.withdraw_briefly = true;
        wait();
        third = microphone.fresh();
        begins_before_repeat = microphone.begins;
        server.repeat_grant = true;
        wait();
        begins_after_repeat = microphone.begins;
    });
    check(begins_refused == 0u, "nothing starts without permission");
    check(first > 20u, "a first grant reaches a recording already under way");
    check(ended, "withdrawing ends it");
    check(second > 20u, "a new grant resumes the same recording");
    check(begins_before_repeat == 3u && third > 20u, "withdrawing and granting between two pings resumes it too");
    check(begins_after_repeat == 3u, "a repeated event changes nothing");
}

void test_microphone_rekey() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamConfig config = make_config(server, server_identity, client);
    config.path_refresh_interval = std::chrono::seconds(20);
    config.rekey_interval = milliseconds(700);
    TestMicrophone microphone;
    uint32_t good = 0u;
    with_microphone(server, config, microphone, milliseconds(3000), [&] {
        // The recordings start at different points around the key changes.
        for (uint64_t id = 1u; id <= 6u; ++id) {
            microphone.current = id;
            std::this_thread::sleep_for(milliseconds(390));
            good += microphone.fresh() > 40u ? 1u : 0u;
            microphone.current = 0u;
            std::this_thread::sleep_for(milliseconds(65));
        }
    });
    check(server.microphone_rekeys >= 3u, "the microphone changes its own keys");
    check(good == 6u, "every recording is heard across key changes");
}

void test_microphone_path_loss() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.answer_microphone_challenges = false;
    TestMicrophone microphone;
    microphone.current = 1u;
    with_microphone(server, make_config(server, server_identity, client), microphone, milliseconds(1500), [] {});
    check(server.microphone_opens == 1u && microphone.begins == 0u, "an unproven microphone path is never used");
}

// The saved address is dead, one announcement is wrong, and the other is the server.
void test_moved_server() {
    const Identity server_identity;
    const Identity other_identity;
    const Identity client;
    TestServer impostor(other_identity, client, 0u, 30'000u); // The dead address can take 10 s.
    TestServer server(server_identity, client, 0u, 30'000u);
    StreamConfig config = make_config(server, server_identity, client);
    config.port = 9u;
    StreamSupervisor supervisor(config, log_line);
    std::atomic<int> searches{0};
    std::vector<ServerAddress> connected;
    supervisor.follow_server(
        [&](const std::atomic<bool> &) {
            ++searches;
            return std::vector<ServerAddress>{{"127.0.0.1", server.port}, {"127.0.0.1", impostor.port}};
        },
        [&](const ServerAddress &address) { connected.push_back(address); });
    std::atomic<bool> stop{false};
    std::thread stopper([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
        while (server.packets < 50u && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(milliseconds(20));
        }
        stop = true;
    });
    ToneSource tone;
    supervisor.run(tone, stop);
    stopper.join();
    server.finish();
    impostor.finish();
    check(server.closed_cleanly && server.packets >= 50u, "the moved server is found: " + server.failure);
    check(impostor.packets == 0u && !impostor.closed_cleanly, "a wrong server gets nothing");
    check(searches == 1, "one search is enough");
    check(connected == std::vector<ServerAddress>{{"127.0.0.1", server.port}}, "only the real address is reported");

    const auto address = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a << 24u | b << 16u | c << 8u | d; };
    check(is_local_network_address(address(192, 168, 8, 208)) && is_local_network_address(address(10, 1, 2, 3)) &&
              is_local_network_address(address(172, 16, 0, 1)) && is_local_network_address(address(172, 31, 255, 1)) &&
              is_local_network_address(address(169, 254, 1, 1)),
          "private addresses are local");
    check(!is_local_network_address(address(8, 8, 8, 8)) && !is_local_network_address(address(127, 0, 0, 1)) &&
              !is_local_network_address(address(172, 32, 0, 1)) && !is_local_network_address(address(224, 0, 0, 251)) &&
              !is_local_network_address(0u),
          "other addresses are not");
}

void test_path_loss() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamSession session(make_config(server, server_identity, client), log_line);
    session.connect();
    server.answer_challenges = false;
    ToneSource tone;
    const std::atomic<bool> stop{false};
    bool failed = false;
    const auto began = std::chrono::steady_clock::now();
    try {
        session.run(tone, stop, milliseconds(5000));
    } catch (const std::exception &error) {
        failed = std::string(error.what()).find("UDP path") != std::string::npos;
    }
    const auto elapsed = std::chrono::steady_clock::now() - began;
    server.finish();
    check(failed, "losing the UDP path stops the stream with a clear error");
    check(elapsed >= milliseconds(700) && elapsed < milliseconds(2500), "the path fails at its deadline");
    check(server.challenges == 4u, "one initial challenge and three refresh attempts are sent");
    check(server.failure.empty() && server.closed_cleanly, "the control session still closes cleanly");
}

void test_backoff() {
    ReconnectBackoff backoff;
    check(backoff.next(0.0) == milliseconds(0), "the first retry can be immediate");
    check(backoff.next(0.0) == milliseconds(375), "the delay grows by at least 1.5");
    check(backoff.next(1.0) == milliseconds(750), "the delay grows by at most 2");
    for (int count = 0; count < 20; ++count) {
        (void)backoff.next(1.0);
    }
    check(backoff.next(1.0) == milliseconds(10'000), "the delay is capped at 10 s");
    backoff.reset();
    check(backoff.next(1.0) == milliseconds(250), "a reset starts over");
}

bool wait_for_packets(const TestServer &server, size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (server.packets < count) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    return true;
}

class TestCamera final : public CameraSink {
public:
    uint64_t in_use() const override { return current; }
    void begin() override {
        ++begins;
        active = true;
        waiting_for_keyframe_ = true;
    }
    bool frame(std::span<const uint8_t> unit) override {
        const bool key = unit[0] == 1u;
        if (!active || (waiting_for_keyframe_ && !key)) {
            ++wrong;
        }
        waiting_for_keyframe_ = false;
        if (fail_next.exchange(false)) {
            waiting_for_keyframe_ = true;
            return false;
        }
        ++frames;
        return true;
    }
    void end() override { active = false; }

    std::atomic<uint64_t> current{0u};
    std::atomic<uint32_t> begins{0u};
    std::atomic<uint32_t> frames{0u};
    std::atomic<uint32_t> wrong{0u};
    std::atomic<bool> active{false};
    std::atomic<bool> fail_next{false};

private:
    bool waiting_for_keyframe_ = false;
};

bool eventually(const std::function<bool()> &condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds(5));
    }
    return true;
}

// Runs a session with a camera while steps() acts, and checks that the sound never notices.
void with_camera(TestServer &server, const Identity &server_identity, const Identity &client, TestCamera &camera,
                 const std::function<void()> &steps) {
    StreamConfig config = make_config(server, server_identity, client);
    config.camera = &camera;
    config.camera_retry = milliseconds(300);
    config.camera_failure_retry = milliseconds(900);
    config.camera_silence = milliseconds(500);
    config.keyframe_interval = milliseconds(200);
    StreamSession session(config, log_line);
    session.connect();
    ToneSource tone;
    std::atomic<bool> stop{false};
    std::string problem;
    std::thread runner([&] {
        try {
            session.run(tone, stop);
        } catch (const std::exception &error) {
            problem = error.what();
        }
    });
    steps();
    stop = true;
    runner.join();
    server.finish();
    check(problem.empty() && server.failure.empty() && server.closed_cleanly,
          "the session survives: " + problem + server.failure);
    check(session.stats().packets_skipped == 0u && server.audio.size() == session.stats().packets_sent &&
              server.starts.size() == 1u, "the sound does not notice");
    check(camera.wrong == 0u && !camera.active, "the frames arrive in order, starting with a keyframe");
}

void test_camera() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestCamera camera;
    with_camera(server, server_identity, client, camera, [&] {
        std::this_thread::sleep_for(milliseconds(400));
        check(server.camera_requests == 0u && server.attached == 0u, "nothing starts until an app uses the camera");
        camera.current = 1u;
        check(eventually([&] { return camera.frames > 30u; }), "video arrives");
        camera.fail_next = true;
        check(eventually([&] { return server.keyframe_requests == 1u; }), "a decoding error asks for a keyframe");
        const uint32_t before = camera.frames;
        check(eventually([&] { return camera.frames > before + 30u; }), "and the video goes on");
        check(server.camera_starts == 1u && server.keyframe_requests == 1u, "on the same connection");
        camera.current = 0u;
        check(eventually([&] { return server.camera_stops == 1u && !camera.active; }), "closing the camera stops it");
        camera.current = 2u;
        const uint32_t again = camera.frames;
        check(eventually([&] { return camera.frames > again + 10u; }), "it can be opened again");
        check(server.camera_starts == 2u && camera.begins == 2u, "once");
    });
}

void test_camera_permission() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.permit_camera = false;
    TestCamera camera;
    with_camera(server, server_identity, client, camera, [&] {
        camera.current = 1u;
        std::this_thread::sleep_for(milliseconds(1500));
        check(camera.begins == 0u && server.camera_starts == 0u, "nothing starts without permission");
        server.permit_camera = true;
        check(eventually([&] { return camera.frames > 10u; }), "a grant reaches an app that is already waiting");
        server.permit_camera = false;
        check(eventually([&] { return !camera.active; }), "withdrawing it ends the video");
        const uint32_t requests = server.camera_requests;
        std::this_thread::sleep_for(milliseconds(1500));
        check(server.camera_requests <= requests + 1u && !camera.active, "and is not asked about on a timer");
        server.permit_camera = true;
        const uint32_t before = camera.frames;
        check(eventually([&] { return camera.frames > before + 10u; }), "a new grant resumes it");
    });
}

void test_camera_failure() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.camera_available = false;
    TestCamera camera;
    with_camera(server, server_identity, client, camera, [&] {
        const auto resumes = [&](const char *what) {
            const uint32_t before = camera.frames;
            check(eventually([&] { return camera.active && camera.frames > before + 10u; }), what);
        };
        camera.current = 1u;
        check(eventually([&] { return server.camera_requests == 1u; }), "it asks once");
        std::this_thread::sleep_for(milliseconds(600));
        check(server.camera_requests == 1u, "a missing camera is retried slowly");
        server.camera_available = true;
        resumes("and then works");

        server.drop_video = true;
        check(eventually([&] { return !camera.active; }), "a lost connection ends the video");
        resumes("which comes back by itself");
        server.oversized_video = true;
        check(eventually([&] { return !camera.active; }), "a frame that is too large closes the connection");
        resumes("which comes back too");
        server.silent_video = true;
        check(eventually([&] { return !camera.active; }), "silence closes the connection");
        server.silent_video = false;
        resumes("and that comes back");

        // The connection closes first. The event can arrive with the answer to the retry.
        server.camera_available = false;
        server.fail_capture = true;
        check(eventually([&] { return !camera.active; }), "a failed capture ends the video");
        std::this_thread::sleep_for(milliseconds(600));
        const uint32_t requests = server.camera_requests;
        std::this_thread::sleep_for(milliseconds(250));
        check(server.camera_requests == requests, "after its event, retries are slow");
        server.camera_available = true;
        resumes("and it recovers");
    });
}

void test_camera_old_server() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.unknown_camera = true;
    TestCamera camera;
    with_camera(server, server_identity, client, camera, [&] {
        camera.current = 1u;
        std::this_thread::sleep_for(milliseconds(1000));
        check(server.camera_starts == 0u && camera.begins == 0u, "an older Mac app keeps its sound, without a camera");
    });
}

class TestInput final : public InputEndpoint {
public:
    bool enabled() const override { return on; }
    void begin(const InputPeer &, Send send) override {
        const std::lock_guard lock(mutex_);
        send_ = std::move(send);
        ++begins;
    }
    void received(const InputItem &item) override {
        if (const auto *desk = std::get_if<gm_desk_message>(&item)) {
            places += desk->kind == GM_INPUT_PLACE && desk->place.offset == -5 ? 1u : 0u;
            return;
        }
        const auto &message = std::get<gm_input_message>(item);
        if (message.kind == GM_INPUT_ACCEPT) {
            ++accepted;
        } else if (message.kind == GM_INPUT_ALIVE_REPLY) {
            echoed_us = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch() /
                                              std::chrono::microseconds(1)) - message.time_us;
            ++echoes;
        }
    }
    bool failed() const override { return broken; }
    void end() override {
        const std::lock_guard lock(mutex_);
        send_ = nullptr;
        ++ends;
        broken = false;
    }

    bool connected() const { return begins > ends; }
    void send(uint32_t kind, int32_t total = 0, uint32_t button = 0u) {
        gm_input_message message{};
        message.struct_size = sizeof(message);
        message.abi_version = GM_ABI_VERSION;
        message.kind = kind;
        message.control = 1u;
        message.total_x = total;
        message.code = button;
        if (kind == GM_INPUT_BUTTON || kind == GM_INPUT_ENTER) {
            message.state = 1u;
        }
        if (kind == GM_INPUT_ENTER) {
            message.monitor = 1u;
        }
        if (kind == GM_INPUT_ALIVE) {
            message.time_us = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch() /
                                                    std::chrono::microseconds(1));
        }
        const std::lock_guard lock(mutex_);
        if (send_) {
            send_(message);
        }
    }

    void send_place() {
        gm_desk_message message{};
        message.struct_size = sizeof(message);
        message.abi_version = GM_ABI_VERSION;
        message.kind = GM_INPUT_PLACE;
        message.place = gm_desk_place{1u, GM_INPUT_EDGE_RIGHT, 1u, 101u, 5};
        const std::lock_guard lock(mutex_);
        if (send_) {
            send_(message);
        }
    }

    std::atomic<uint32_t> places{0u};
    std::atomic<bool> on{true};
    std::atomic<bool> broken{false};
    std::atomic<uint32_t> begins{0u};
    std::atomic<uint32_t> ends{0u};
    std::atomic<uint32_t> accepted{0u};
    std::atomic<uint32_t> echoes{0u};
    std::atomic<uint64_t> echoed_us{0u};

private:
    std::mutex mutex_;
    Send send_;
};

// Like with_camera, for the mouse.
void with_input(TestServer &server, const Identity &server_identity, const Identity &client, TestInput &input,
                CameraSink *camera, const std::function<void()> &steps) {
    StreamConfig config = make_config(server, server_identity, client);
    config.input = &input;
    config.camera = camera;
    config.input_retry = milliseconds(300);
    config.input_silence = milliseconds(500);
    StreamSession session(config, log_line);
    session.connect();
    ToneSource tone;
    std::atomic<bool> stop{false};
    std::string problem;
    std::thread runner([&] {
        try {
            session.run(tone, stop);
        } catch (const std::exception &error) {
            problem = error.what();
        }
    });
    steps();
    stop = true;
    runner.join();
    server.finish();
    check(problem.empty() && server.failure.empty() && server.closed_cleanly,
          "the session survives: " + problem + server.failure);
    check(session.stats().packets_skipped == 0u && server.audio.size() == session.stats().packets_sent &&
              server.starts.size() == 1u, "the sound does not notice the mouse");
    check(!input.connected() && !server.input_wrong, "every message arrived in order, and the connection is closed");
}

void test_input() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestInput input;
    input.on = false;
    with_input(server, server_identity, client, input, nullptr, [&] {
        std::this_thread::sleep_for(milliseconds(300));
        check(server.input_starts == 0u, "nothing starts until the mouse is shared");
        input.on = true;
        check(eventually([&] { return input.connected() && server.input_attached == 1u; }), "sharing connects");
        input.send(GM_INPUT_ENTER);
        check(eventually([&] { return input.accepted == 1u; }), "accept arrives");
        input.send_place();
        check(eventually([&] { return input.places == 1u; }), "the desk goes both ways, in the same order as the rest");
        for (uint32_t button = 1u; button <= 5u; ++button) {
            for (int32_t step = 1; step <= 200; ++step) {
                input.send(GM_INPUT_MOVE, static_cast<int32_t>(button - 1u) * 1'000 + step * 5);
            }
            input.send(GM_INPUT_BUTTON, static_cast<int32_t>(button) * 1'000, button);
        }
        check(eventually([&] { return server.input_clicks == 5u; }) && server.input_total == 5'000, "movement and clicks arrive");
        std::cout << "1000 movements were sent as " << server.input_moves << " messages\n";
        server.split_input = true;
        std::vector<uint64_t> delays;
        for (uint32_t index = 1u; index <= 10u; ++index) {
            server.split_input = index <= 2u;
            input.send(GM_INPUT_ALIVE);
            check(eventually([&] { return input.echoes == index; }), "an echo arrives, also in parts");
            delays.push_back(input.echoed_us);
        }
        std::sort(delays.begin() + 2, delays.end());
        std::cout << "there and back on this computer: median " << delays[6] / 1000.0 << " ms, longest " << delays[9] / 1000.0
                  << " ms\n";
        input.on = false;
        check(eventually([&] { return !input.connected() && server.input_stops == 1u; }), "switching it off disconnects");
        input.on = true;
        check(eventually([&] { return input.connected() && server.input_attached == 2u; }), "and on again reconnects");
    });
}

void test_input_failure() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestInput input;
    with_input(server, server_identity, client, input, nullptr, [&] {
        uint32_t ended = 0u;
        const auto recovers = [&](const std::string &what) {
            ++ended;
            check(eventually([&] { return input.ends == ended; }), what + " closes the connection");
            check(eventually([&] { return input.connected() && server.input_attached == ended + 1u; }), what + ": it reconnects");
        };
        check(eventually([&] { return input.connected() && server.input_attached == 1u; }), "sharing connects");
        server.drop_input = true;
        recovers("a lost connection");
        server.malformed_input = true;
        input.send(GM_INPUT_ENTER);
        recovers("an unknown message");
        server.skip_sequence = true;
        input.send(GM_INPUT_ENTER);
        recovers("a missing message");
        input.broken = true;
        recovers("a broken rule");
        check(input.accepted == 0u, "nothing invalid was delivered");
    });
}

void test_input_old_server() {
    for (const bool without_camera : {false, true}) {
        const Identity server_identity;
        const Identity client;
        TestServer server(server_identity, client);
        server.unknown_input = true;
        server.unknown_camera = without_camera;
        TestInput input;
        TestCamera camera;
        with_input(server, server_identity, client, input, &camera, [&] {
            camera.current = 1u;
            if (without_camera) {
                std::this_thread::sleep_for(milliseconds(500));
                check(camera.begins == 0u && server.rejected_hellos == 2u, "an app from before the camera keeps its sound");
            } else {
                check(eventually([&] { return camera.frames > 10u; }) && server.rejected_hellos == 1u, "0.1.0 keeps its camera");
            }
            check(input.begins == 0u && server.input_starts == 0u, "without the mouse");
        });
    }
}

// Like with_input, for the clipboard.
void with_clipboard(TestServer &server, const Identity &server_identity, const Identity &client, TestClipboard &clipboard,
                    InputEndpoint *input, const std::function<void()> &steps) {
    StreamConfig config = make_config(server, server_identity, client);
    config.clipboard = &clipboard;
    config.input = input;
    config.input_retry = milliseconds(300);
    config.input_silence = milliseconds(500);
    StreamSession session(config, log_line);
    session.connect();
    ToneSource tone;
    std::atomic<bool> stop{false};
    std::string problem;
    std::thread runner([&] {
        try {
            session.run(tone, stop);
        } catch (const std::exception &error) {
            problem = error.what();
        }
    });
    steps();
    stop = true;
    runner.join();
    server.finish();
    check(problem.empty() && server.failure.empty() && server.closed_cleanly, "the session survives: " + problem + server.failure);
    check(session.stats().packets_skipped == 0u && server.audio.size() == session.stats().packets_sent && server.starts.size() == 1u,
          "the sound does not notice the clipboard");
    check(!clipboard.connected() && !server.clipboard_wrong, "the attach was right, and the connection is closed");
}

TestClipboard::Bytes large_image() {
    TestClipboard::Bytes bytes{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 9, 0, 0, 0, 9};
    bytes.resize(8'000'000u);
    for (size_t index = 24u; index < bytes.size(); ++index) {
        bytes[index] = static_cast<uint8_t>(index * 31u >> 5u);
    }
    return bytes;
}

void test_clipboard() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestClipboard here;
    here.on = false;
    with_clipboard(server, server_identity, client, here, nullptr, [&] {
        std::this_thread::sleep_for(milliseconds(300));
        check(server.clipboard_starts == 0u, "nothing starts until the clipboard is shared");
        here.on = true;
        check(eventually([&] { return here.connected() && server.clipboard_attached == 1u; }), "sharing connects");
        TestClipboard &there = server.clipboard;
        const TestClipboard::Bytes image = large_image();
        for (const bool outward : {true, false}) {
            TestClipboard &from = outward ? here : there, &to = outward ? there : here;
            from.copy({'h', 'i'}, GM_CLIPBOARD_TEXT);
            check(eventually([&] { return to.promise != 0u; }), "a copy is announced");
            check(to.paste(GM_CLIPBOARD_TEXT)->contents == TestClipboard::Bytes{'h', 'i'}, "text");
            const uint32_t before = to.promise;
            from.copy(image, GM_CLIPBOARD_PNG);
            check(eventually([&] { return to.promise > before; }), "an image is announced");
            const auto began = std::chrono::steady_clock::now();
            const auto pasted = to.paste(GM_CLIPBOARD_PNG);
            std::cout << "8 MB on this computer took " << (std::chrono::steady_clock::now() - began) / milliseconds(1) << " ms\n";
            check(pasted->ok && pasted->contents == image, "an image");
        }
        here.on = false;
        check(eventually([&] { return !here.connected() && server.clipboard_stops == 1u; }), "switching it off disconnects");
        here.on = true;
        check(eventually([&] { return here.connected() && server.clipboard_attached == 2u; }), "and on again reconnects");
    });
}

void test_clipboard_failure() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    TestClipboard here;
    with_clipboard(server, server_identity, client, here, nullptr, [&] {
        check(eventually([&] { return here.connected() && server.clipboard_attached == 1u; }), "sharing connects");
        uint32_t ended = 0u;
        for (std::atomic<bool> *const fault : {&server.drop_clipboard, &server.malformed_clipboard}) {
            server.clipboard.copy(large_image(), GM_CLIPBOARD_PNG);
            check(eventually([&] { return here.promise != 0u; }), "an image is announced");
            std::shared_ptr<ClipboardPaste> pasted;
            std::thread app([&] { pasted = here.paste(GM_CLIPBOARD_PNG); });
            *fault = true;
            app.join();
            ++ended;
            check(pasted->done && !pasted->ok, "an app that pastes is let go");
            check(eventually([&] { return here.ends == ended && here.connected() && server.clipboard_attached == ended + 1u; }), "it reconnects");
            here.promise = 0u;
        }
        here.copy({'x'}, GM_CLIPBOARD_TEXT);
        check(eventually([&] { return server.clipboard.promise != 0u; }) && server.clipboard.paste(GM_CLIPBOARD_TEXT)->ok, "and works again");
    });
}

void test_clipboard_old_server() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    server.unknown_clipboard = true;
    TestClipboard here;
    TestInput input;
    with_clipboard(server, server_identity, client, here, &input, [&] {
        check(eventually([&] { return input.connected(); }) && server.rejected_hellos == 1u, "an app without the clipboard keeps the mouse");
        check(here.begins == 0u && server.clipboard_starts == 0u, "without the clipboard");
    });
}

// A new installation knows no address.
void test_first_server() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamConfig config = make_config(server, server_identity, client);
    config.host.clear();
    StreamSupervisor supervisor(config, log_line);
    int searches = 0;
    std::vector<ServerAddress> connected;
    supervisor.follow_server(
        [&](const std::atomic<bool> &) {
            return ++searches < 3 ? std::vector<ServerAddress>{} : std::vector<ServerAddress>{{"127.0.0.1", server.port}};
        },
        [&](const ServerAddress &address) { connected.push_back(address); });
    std::atomic<bool> stop{false};
    ToneSource tone;
    std::thread runner([&] { supervisor.run(tone, stop); });
    const bool found = wait_for_packets(server, 50u);
    stop = true;
    runner.join();
    server.finish();
    check(found && server.closed_cleanly, "the server is found without an address: " + server.failure);
    check(searches == 3, "it keeps searching until one is announced");
    check(connected == std::vector<ServerAddress>{{"127.0.0.1", server.port}}, "and its address is reported");
}

void test_reconnect() {
    test_backoff();
    const Identity server_identity;
    const Identity client;
    auto server = std::make_unique<TestServer>(server_identity, client);
    const uint16_t port = server->port;
    StreamSupervisor supervisor(make_config(*server, server_identity, client), log_line);
    ToneSource tone;
    std::atomic<bool> stop{false};
    std::thread runner([&] { supervisor.run(tone, stop); });

    check(wait_for_packets(*server, 100u), "audio flows on the first connection");
    server->vanish = true;
    server.reset();
    std::this_thread::sleep_for(milliseconds(500));  // Long enough for some retries to fail.
    server = std::make_unique<TestServer>(server_identity, client, port);
    check(wait_for_packets(*server, 100u), "audio flows again once the server is back");

    stop = true;
    runner.join();
    server->finish();
    check(server->failure.empty() && server->closed_cleanly, "stopping closes the new session cleanly");
    check(supervisor.sessions() == 2u, "one session is opened per connection");
    check(supervisor.stats().packets_sent >= 200u, "statistics cover both sessions");
    check(server->starts.size() == 1u && !server->audio.empty(), "the new session starts its own stream");
    check_audio(*server);
}

// Manual check: streams this PC's real audio through the whole sender for 25 s.
void test_system() {
    const Identity server_identity;
    const Identity client;
    TestServer server(server_identity, client);
    StreamConfig config = make_config(server, server_identity, client);
    const StreamConfig defaults;
    config.path_refresh_interval = defaults.path_refresh_interval;
    config.path_retry_interval = defaults.path_retry_interval;
    config.path_deadline = defaults.path_deadline;
    config.ping_interval = defaults.ping_interval;
    StreamSession session(config, log_line);
    session.connect();
    LoopbackSource source(log_line);
    const std::atomic<bool> stop{false};
    session.run(source, stop, milliseconds(25'000));
    const CaptureStats captured = source.stats();
    server.finish();
    const StreamStats sent = session.stats();
    std::cout << "sent " << sent.packets_sent << ", skipped " << sent.packets_skipped << ", max late "
              << sent.max_late_us << " us; capture gaps " << captured.gaps << ", silent packets "
              << captured.silent_packets << ", dropped " << captured.frames_dropped << ", drift corrections "
              << captured.adjusted_packets << '\n';
    check(server.failure.empty() && server.closed_cleanly, "session closes cleanly");
    check(captured.gaps == 0u, "capture keeps up while streaming");
}

}

int main(int argument_count, char **arguments) {
    const std::string_view scenario = argument_count >= 2 ? arguments[1] : "";
    try {
        if (scenario == "steady") {
            test_steady();
        } else if (scenario == "stall") {
            test_stall();
        } else if (scenario == "path_loss") {
            test_path_loss();
        } else if (scenario == "server_id") {
            test_server_id();
        } else if (scenario == "rekey") {
            test_rekey();
        } else if (scenario == "rekey_failure") {
            test_rekey_failure();
        } else if (scenario == "camera") {
            test_camera();
        } else if (scenario == "camera_permission") {
            test_camera_permission();
        } else if (scenario == "camera_failure") {
            test_camera_failure();
        } else if (scenario == "camera_old_server") {
            test_camera_old_server();
        } else if (scenario == "input") {
            test_input();
        } else if (scenario == "input_failure") {
            test_input_failure();
        } else if (scenario == "input_old_server") {
            test_input_old_server();
        } else if (scenario == "clipboard") {
            test_clipboard();
        } else if (scenario == "clipboard_failure") {
            test_clipboard_failure();
        } else if (scenario == "clipboard_old_server") {
            test_clipboard_old_server();
        } else if (scenario == "first_server") {
            test_first_server();
        } else if (scenario == "moved_server") {
            test_moved_server();
        } else if (scenario == "announce") { // By hand: it is seen by the whole network.
            const std::atomic<bool> stop{false};
            const auto seen = [&] {
                const auto all = find_members(milliseconds(2000), stop);
                return std::any_of(all.begin(), all.end(), [](const ServerAddress &each) { return each.port == 51899u; });
            };
            {
                const ServerAnnouncer announcer(51899u);
                check(seen(), "the announcement is found");
            }
            check(!seen(), "and is withdrawn");
        } else if (scenario == "members") {
            const std::atomic<bool> stop{false};
            for (const ServerAddress &found : find_members(milliseconds(3000), stop)) {
                std::cout << found.host << ':' << found.port << '\n';
            }
        } else if (scenario == "browse") {
            const std::atomic<bool> stop{false};
            for (const ServerAddress &found : find_servers(milliseconds(4000), stop)) {
                std::cout << found.host << ':' << found.port << '\n';
            }
        } else if (scenario == "microphone") {
            test_microphone();
        } else if (scenario == "microphone_permission") {
            test_microphone_permission();
        } else if (scenario == "microphone_revoked") {
            test_microphone_revoked();
        } else if (scenario == "microphone_regranted") {
            test_microphone_regranted();
        } else if (scenario == "microphone_rekey") {
            test_microphone_rekey();
        } else if (scenario == "microphone_path_loss") {
            test_microphone_path_loss();
        } else if (scenario == "reconnect") {
            test_reconnect();
        } else if (scenario == "system") {
            test_system();
        } else {
            std::cerr << "usage: GhostMediaWinStreamingTests steady|stall|path_loss|server_id|rekey|rekey_failure|reconnect|first_server|moved_server|browse|members|announce|camera|camera_permission|camera_failure|camera_old_server|system|"
                         "microphone|microphone_permission|microphone_revoked|microphone_regranted|microphone_rekey|microphone_path_loss\n";
            return 2;
        }
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    return failures == 0 ? 0 : 1;
}
