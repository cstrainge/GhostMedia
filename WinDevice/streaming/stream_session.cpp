#include "stream_session.h"

#include "camera_connection.h"
#include "input_connection.h"
#include "media_channel.h"
#include "packet_pacer.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

using Clock = PacketPacer::Clock;
using std::chrono::milliseconds;

// The server can take 6 s to notice that an earlier connection died, and only then
// answers the handshake.
constexpr uint32_t kIoTimeoutMs = 10'000u;
constexpr uint32_t kUdpPollMs = 200u;
constexpr auto kPacketInterval = milliseconds(5);
constexpr auto kSendFreshness = milliseconds(GM_SEND_FRESHNESS_MS);
constexpr uint64_t kDiscontinuityPackets = 120u / 5u;
constexpr uint32_t kMaxConsecutiveSendFailures = 200u;
// How soon to try the microphone again after a refusal that should be temporary, and
// after its UDP path stopped answering.
constexpr auto kMicrophoneRetry = milliseconds(250);
constexpr auto kMicrophoneReopen = std::chrono::seconds(10);

struct Destroy {
    void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
    void operator()(gm_runtime_udp_socket *value) const { gm_runtime_udp_socket_destroy(value); }
    void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
};

void require_runtime(gm_status status, const std::string &operation) {
    if (status != GM_OK) {
        throw std::runtime_error(operation + " failed: " + gm_status_string(status) + ": " +
                                 gm_runtime_last_error());
    }
}

std::string escape_json(std::string_view text) {
    constexpr char digits[] = "0123456789abcdef";
    std::string escaped;
    for (const char character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\') {
            escaped += '\\';
            escaped += character;
        } else if (byte < 0x20u) {
            escaped += "\\u00";
            escaped += digits[byte >> 4u];
            escaped += digits[byte & 0x0fu];
        } else {
            escaped += character;
        }
    }
    return escaped;
}

uint32_t read_u32_be(const uint8_t *bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24u) | (static_cast<uint32_t>(bytes[1]) << 16u) |
           (static_cast<uint32_t>(bytes[2]) << 8u) | bytes[3];
}

void raise_to(std::atomic<uint32_t> &target, uint32_t value) {
    uint32_t current = target.load(std::memory_order_relaxed);
    while (value > current && !target.compare_exchange_weak(current, value)) {
    }
}

}

struct StreamSession::Impl {
    enum class SegmentEnd { stopped, discontinuity, path_lost, send_failed };

    Impl(StreamConfig stream_config, Log stream_log)
        : config(std::move(stream_config)), log(std::move(stream_log)) {
        if (!log) {
            log = [](const std::string &) {};
        }
    }

    ~Impl() {
        stop_receiver();
        if (microphone_started) {
            config.microphone->end();
        }
    }

    // Control: used only by the thread calling connect() and run().

    void send_request(const std::string &fields) {
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(++last_request_id) + "," + fields + "}";
        const gm_bytes text{reinterpret_cast<const uint8_t *>(json.data()), json.size()};
        gm_control_message_info info{};
        info.struct_size = sizeof(info);
        gm_status status = gm_control_parse_message(text, &info);
        std::vector<uint8_t> frame(GM_CONTROL_FRAME_HEADER_BYTES + json.size());
        size_t written = 0u;
        if (status == GM_OK) {
            status = gm_control_encode_frame(text, gm_mut_bytes{frame.data(), frame.size()}, &written);
        }
        if (status != GM_OK) {
            throw std::runtime_error(std::string("control request rejected locally: ") +
                                     gm_status_string(status));
        }
        require_runtime(gm_runtime_tls_send_all(tls.get(), gm_bytes{frame.data(), written}), "control send");
    }

    gm_control_message_info receive_message() {
        std::vector<uint8_t> frame(GM_CONTROL_FRAME_HEADER_BYTES);
        require_runtime(gm_runtime_tls_receive_exact(tls.get(), gm_mut_bytes{frame.data(), frame.size()}),
                        "control receive");
        gm_control_frame_info frame_info{};
        frame_info.struct_size = sizeof(frame_info);
        gm_status status = gm_control_peek_frame(gm_bytes{frame.data(), frame.size()}, &frame_info);
        if (status != GM_OK && status != GM_NEED_MORE_DATA) {
            throw std::runtime_error("received an invalid control frame");
        }
        frame.resize(frame_info.frame_size);
        uint8_t *payload = frame.data() + GM_CONTROL_FRAME_HEADER_BYTES;
        const size_t payload_size = frame.size() - GM_CONTROL_FRAME_HEADER_BYTES;
        require_runtime(gm_runtime_tls_receive_exact(tls.get(), gm_mut_bytes{payload, payload_size}),
                        "control receive");
        gm_control_message_info info{};
        info.struct_size = sizeof(info);
        status = gm_control_parse_message(gm_bytes{payload, payload_size}, &info);
        if (status != GM_OK) {
            throw std::runtime_error(std::string("received an invalid control message: ") +
                                     gm_status_string(status));
        }
        return info;
    }

    gm_control_message_info request(const std::string &type, const std::string &fields) {
        const gm_control_message_info info = request_or_error(type, fields);
        if (info.kind == GM_CONTROL_RESPONSE_ERROR) {
            throw std::runtime_error("server refused " + type + ": " + info.error_code);
        }
        return info;
    }

    // Returns an error response to this request instead of throwing.
    gm_control_message_info request_or_error(const std::string &type, const std::string &fields) {
        send_request("\"type\":\"" + type + "\"" + (fields.empty() ? "" : "," + fields));
        for (int count = 0; count < 16; ++count) {
            const gm_control_message_info info = receive_message();
            if (info.kind == GM_CONTROL_RESPONSE_RESULT && info.id == last_request_id) {
                return info;
            }
            if (info.kind == GM_CONTROL_RESPONSE_ERROR) {
                if (info.id == last_request_id) {
                    return info;
                }
                throw std::runtime_error("server refused " + type + ": " + info.error_code);
            }
            if (info.kind == GM_CONTROL_EVENT_STREAM_STOPPED && camera_stream_id != 0u &&
                info.stream_id == camera_stream_id) {
                camera_stopped_by_server(info.reason);
                continue;
            }
            if (SharedStream *const shared = info.kind != GM_CONTROL_EVENT_STREAM_STOPPED || info.stream_id == 0u ? nullptr
                                             : info.stream_id == input.stream_id                                 ? &input
                                             : info.stream_id == clipboard.stream_id                             ? &clipboard
                                                                                                                 : nullptr) {
                shared->started = false;
                if (shared->connection) {
                    shared->connection->cancel();
                }
                shared->retry_at = Clock::now() + config.input_failure_retry;
                log(std::string("the Mac stopped sharing the ") + shared->name + ": " + info.reason);
                continue;
            }
            if (info.kind == GM_CONTROL_EVENT_CAMERA_PERMITTED) {
                camera_refused.reset();
                camera_retry_at = {};
                log("the Mac allows its camera");
                continue;
            }
            if (info.kind == GM_CONTROL_EVENT_STREAM_STOPPED) {
                if (!microphone || info.stream_id != microphone->stream_id()) {
                    throw std::runtime_error(std::string("server stopped the stream: ") + info.reason);
                }
                microphone_stopped_by_server(info.reason);
                continue;
            }
            if (info.kind == GM_CONTROL_EVENT_MICROPHONE_PERMITTED) {
                // Lets a recording that was refused or stopped ask once more.
                microphone_refused.reset();
                log("the Mac allows its microphone");
                continue;
            }
            if (info.kind < GM_CONTROL_EVENT_STREAM_STARTED) {
                throw std::runtime_error("unexpected response to " + type);
            }
            log(std::string("server event: ") + info.type);
        }
        throw std::runtime_error("too many events before the response to " + type);
    }

    // Agrees new keys with the server. The channel then proves the UDP path under them
    // before it uses them.
    void rekey_if_due(MediaChannel &channel) {
        if (Clock::now() - channel.keys_installed() < config.rekey_interval) {
            return;
        }
        const std::optional<uint32_t> epoch = channel.next_key_epoch();
        if (!epoch) {
            return; // Still switching to the last one.
        }
        const auto agreed = request("stream.rekey", "\"stream_id\":" + std::to_string(channel.stream_id()) +
                                                        ",\"key_epoch\":" + std::to_string(*epoch));
        if (std::strcmp(agreed.state, "rekeying") != 0 || agreed.key_epoch != *epoch) {
            throw std::runtime_error("server did not accept new media keys");
        }
        channel.install_keys(*epoch);
    }

    // The microphone. Nothing here may end the speaker stream unless the session itself
    // has failed.

    void open_microphone(uint64_t recording) {
        microphone_refused = recording;
        const auto opened = request_or_error(
            "stream.open", "\"kind\":\"audio\",\"direction\":\"apple_to_win\",\"profile\":{\"codec\":\"pcm_s16le\","
                           "\"sample_rate_hz\":48000,\"channels\":1,\"channel_layout\":\"mono\",\"frames_per_packet\":240}");
        if (opened.kind == GM_CONTROL_RESPONSE_ERROR) {
            report_microphone(std::string("the Mac did not open its microphone: ") + opened.error_code);
            return;
        }
        if (opened.stream_id == 0u || opened.stream_id == speakers->stream_id() || opened.key_epoch == 0u ||
            opened.profile.channels != 1u) {
            throw std::runtime_error("server opened an invalid microphone stream");
        }
        microphone_refused.reset();
        microphone = std::make_shared<MediaChannel>(link, opened.stream_id, GM_MEDIA_DIRECTION_APPLE_TO_WIN,
                                                    opened.key_epoch);
        const std::lock_guard lock(microphone_mutex);
        incoming_microphone = microphone;
    }

    void close_microphone() {
        if (!microphone) {
            return;
        }
        stop_microphone();
        (void)request_or_error("stream.close", "\"stream_id\":" + std::to_string(microphone->stream_id()));
        {
            const std::lock_guard lock(microphone_mutex);
            incoming_microphone.reset();
        }
        microphone.reset();
    }

    void start_microphone(uint64_t recording) {
        const auto asked = Clock::now();
        const auto started =
            request_or_error("stream.start", "\"stream_id\":" + std::to_string(microphone->stream_id()) +
                                                 ",\"direction\":\"apple_to_win\"");
        if (started.kind == GM_CONTROL_RESPONSE_ERROR) {
            // A conflict means that the server has not seen the validated path yet, so this
            // recording can still work. Any other refusal lasts until the next recording or grant.
            if (std::strcmp(started.error_code, "STATE_CONFLICT") == 0) {
                microphone_retry_at = Clock::now() + kMicrophoneRetry;
            } else {
                microphone_refused = recording;
                report_microphone(std::string("the Mac did not start its microphone: ") + started.error_code);
            }
            return;
        }
        if (std::strcmp(started.state, "started") != 0 || started.first_media_timestamp[0] == '\0') {
            throw std::runtime_error("server did not start the microphone correctly");
        }
        microphone_problem.clear();
        microphone_started = true;
        config.microphone->begin(std::stoull(started.first_media_timestamp));
        log("microphone started; the Mac answered in " +
            std::to_string(std::chrono::duration_cast<milliseconds>(Clock::now() - asked).count()) + " ms");
    }

    void stop_microphone() {
        if (!microphone_started) {
            return;
        }
        microphone_started = false;
        config.microphone->end();
        (void)request_or_error("stream.stop", "\"stream_id\":" + std::to_string(microphone->stream_id()));
        log("microphone stopped");
    }

    // Asks again only when the next recording starts or the Mac allows it again.
    void microphone_stopped_by_server(const char *reason) {
        if (microphone_started) {
            microphone_started = false;
            config.microphone->end();
            microphone_refused = config.microphone->recording();
        }
        log(std::string("the Mac stopped its microphone: ") + reason);
    }

    void report_microphone(const std::string &problem) {
        if (problem != microphone_problem) {
            log(problem);
            microphone_problem = problem;
        }
    }

    // Follows what local apps record. Called often by the control thread; every request
    // finishes before the next, so a rekey and a start never overlap.
    void drive_microphone() {
        if (!microphone_offered) {
            return;
        }
        const auto now = Clock::now();
        const uint64_t recording = config.microphone->recording();
        if (!microphone) {
            // Tries once in advance, then only after a grant or when another recording starts.
            const bool worth_trying = !microphone_refused || (recording != 0u && recording != *microphone_refused);
            if (now >= microphone_retry_at && worth_trying) {
                open_microphone(recording);
            }
            return;
        }
        if (!microphone->poll_path(now)) {
            report_microphone("the microphone's UDP path stopped answering; reopening it");
            close_microphone();
            microphone_retry_at = now + kMicrophoneReopen;
            return;
        }
        (void)microphone->adopt_keys();
        rekey_if_due(*microphone);
        if (microphone_started && recording == 0u) {
            stop_microphone();
        } else if (!microphone_started && recording != 0u && microphone_refused != recording &&
                   now >= microphone_retry_at && microphone->ready()) {
            start_microphone(recording);
        }
    }

    // The camera. Like the microphone, it may not end the sound. Its video arrives on a
    // connection and thread of its own, so nothing here waits for it.

    void camera_failed(const std::string &code) {
        if (code == "FORBIDDEN") {
            camera_refused = config.camera->in_use(); // Until the next use or a grant.
        } else {
            camera_retry_at = Clock::now() + config.camera_failure_retry;
        }
        report_camera("the Mac did not start its camera: " + code);
    }

    void report_camera(const std::string &problem) {
        if (problem != camera_problem) {
            log(problem);
            camera_problem = problem;
        }
    }

    // The event can arrive after the video connection has closed, and even while a new
    // start is being asked for. The answer to that start then follows.
    void camera_stopped_by_server(const std::string &reason) {
        camera_started = false;
        if (camera) {
            camera->cancel();
        }
        if (reason == "capture_ended") {
            camera_retry_at = Clock::now() + config.camera_failure_retry;
        } else {
            camera_refused = config.camera->in_use();
        }
        log("the Mac stopped its camera: " + reason);
    }

    void start_camera() {
        if (camera_stream_id == 0u) {
            const auto opened = request_or_error(
                "stream.open", "\"kind\":\"video\",\"direction\":\"apple_to_win\",\"profile\":{\"codec\":\"h264\","
                               "\"width\":1280,\"height\":720,\"frames_per_second\":30}");
            if (opened.kind == GM_CONTROL_RESPONSE_ERROR) {
                camera_failed(opened.error_code);
                return;
            }
            if (opened.stream_id == 0u || opened.stream_id == speakers->stream_id() ||
                (microphone && opened.stream_id == microphone->stream_id()) || opened.video_profile.width != 1280u ||
                opened.video_profile.height != 720u) {
                throw std::runtime_error("server opened an invalid camera stream");
            }
            camera_stream_id = opened.stream_id;
        }
        const auto started = request_or_error("stream.start", "\"stream_id\":" + std::to_string(camera_stream_id) +
                                                                  ",\"direction\":\"apple_to_win\"");
        if (started.kind == GM_CONTROL_RESPONSE_ERROR) {
            camera_failed(started.error_code);
            return;
        }
        if (started.attach_token[0] == '\0') {
            throw std::runtime_error("server did not start the camera correctly");
        }
        camera_started = true;
        camera_problem.clear();
        camera_retry_at = Clock::now() + config.camera_retry;
        log("camera started");
        AttachTarget target = attach_target(camera_stream_id, started.attach_token);
        target.silence_ms = static_cast<uint32_t>(config.camera_silence.count());
        camera = std::make_unique<CameraConnection>(std::move(target), *config.camera, log);
    }

    void stop_camera() {
        if (camera) {
            camera->cancel(); // It finishes by itself when the server closes the connection.
        }
        if (camera_started) {
            camera_started = false;
            (void)request_or_error("stream.stop", "\"stream_id\":" + std::to_string(camera_stream_id));
            log("camera stopped");
        }
    }

    // The mouse and the clipboard. Each connection stays open while the user shares it, so
    // that nothing has to wait for one. Like the camera, they may not end the sound.

    struct SharedStream {
        const char *kind;
        const char *name; // For the log.
        std::function<bool()> enabled;
        std::function<std::unique_ptr<StreamConnection>(AttachTarget)> connect;
        bool offered = false;
        uint32_t stream_id = 0u;
        bool started = false; // As far as the server has said.
        std::unique_ptr<StreamConnection> connection;
        Clock::time_point retry_at{};
        std::string problem;
    };

    void sharing_failed(SharedStream &shared, const std::string &code) {
        shared.retry_at = Clock::now() + config.input_failure_retry;
        if (code != shared.problem) {
            shared.problem = code;
            log(std::string("the Mac did not start sharing the ") + shared.name + ": " + code);
        }
    }

    void start_sharing(SharedStream &shared) {
        if (shared.stream_id == 0u) {
            const auto opened = request_or_error("stream.open", std::string("\"kind\":\"") + shared.kind + "\"");
            if (opened.kind == GM_CONTROL_RESPONSE_ERROR) {
                sharing_failed(shared, opened.error_code);
                return;
            }
            if (opened.stream_id == 0u || opened.stream_id == speakers->stream_id() ||
                (microphone && opened.stream_id == microphone->stream_id()) || opened.stream_id == camera_stream_id ||
                opened.stream_id == input.stream_id || opened.stream_id == clipboard.stream_id) {
                throw std::runtime_error(std::string("server opened an invalid stream for the ") + shared.name);
            }
            shared.stream_id = opened.stream_id;
        }
        const auto started =
            request_or_error("stream.start", "\"stream_id\":" + std::to_string(shared.stream_id) + ",\"direction\":\"both\"");
        if (started.kind == GM_CONTROL_RESPONSE_ERROR) {
            sharing_failed(shared, started.error_code);
            return;
        }
        if (started.attach_token[0] == '\0') {
            throw std::runtime_error(std::string("server did not correctly start the stream for the ") + shared.name);
        }
        shared.started = true;
        shared.problem.clear();
        shared.retry_at = Clock::now() + config.input_retry;
        AttachTarget target = attach_target(shared.stream_id, started.attach_token);
        target.silence_ms = static_cast<uint32_t>(config.input_silence.count());
        shared.connection = shared.connect(std::move(target));
    }

    void stop_sharing(SharedStream &shared) {
        if (shared.connection) {
            shared.connection->cancel();
        }
        if (shared.started) {
            shared.started = false;
            (void)request_or_error("stream.stop", "\"stream_id\":" + std::to_string(shared.stream_id));
        }
    }

    // Called often by the control thread.
    void drive_sharing(SharedStream &shared) {
        if (!shared.offered) {
            return;
        }
        if (shared.connection && shared.connection->finished()) {
            shared.connection.reset();
        }
        if (!shared.enabled()) {
            stop_sharing(shared);
        } else if (!shared.connection && Clock::now() >= shared.retry_at) {
            start_sharing(shared);
        }
    }

    void close_sharing(SharedStream &shared) {
        if (shared.stream_id != 0u) {
            stop_sharing(shared);
            (void)request_or_error("stream.close", "\"stream_id\":" + std::to_string(shared.stream_id));
            shared.connection.reset();
        }
    }

    AttachTarget attach_target(uint32_t stream_id, const char *token) const {
        AttachTarget target;
        target.host = config.host;
        target.port = config.port;
        target.identity = config.identity;
        target.server_digest = config.server_digest;
        target.session_id = link.session_id;
        target.stream_id = stream_id;
        target.token = token;
        return target;
    }

    // Follows what local apps use. Called often by the control thread.
    void drive_camera() {
        if (!camera_offered) {
            return;
        }
        const auto now = Clock::now();
        const uint64_t use = config.camera->in_use();
        if (camera && camera->finished()) {
            camera.reset();
        }
        if (use == 0u) {
            stop_camera();
        } else if (!camera && camera_refused != use && now >= camera_retry_at) {
            start_camera();
        } else if (camera && camera_started && camera->needs_keyframe() && now >= next_keyframe_request) {
            next_keyframe_request = now + config.keyframe_interval;
            (void)request_or_error("camera.keyframe", "\"stream_id\":" + std::to_string(camera_stream_id));
        }
    }

    // Incoming media: runs on the receiver thread.

    void receive_loop() {
        std::array<uint8_t, GM_MEDIA_MAX_DATAGRAM_BYTES> buffer{};
        std::vector<uint8_t> payload;
        while (!closing) {
            size_t size = 0u;
            char host[64]{};
            uint16_t port = 0u;
            const auto began = Clock::now();
            if (gm_runtime_udp_receive_from(udp.get(), gm_mut_bytes{buffer.data(), buffer.size()}, &size,
                                            host, sizeof(host), &port) != GM_OK) {
                // Usually the poll timeout. Anything faster is a socket error, such
                // as a port-unreachable report, which must not become a busy loop.
                if (Clock::now() - began < milliseconds(kUdpPollMs / 2u)) {
                    std::this_thread::sleep_for(milliseconds(5));
                }
                continue;
            }
            if (port != server_udp_port || config.host != host) {
                continue;
            }
            const gm_bytes datagram{buffer.data(), size};
            gm_media_header header{};
            header.struct_size = sizeof(header);
            if (gm_media_decode_header(datagram, &header) != GM_OK) {
                continue;
            }
            if (header.stream_id == speakers->stream_id()) {
                if (const auto key_epoch = speakers->open(datagram, header, payload)) {
                    accept_feedback(payload, *key_epoch);
                }
                continue;
            }
            std::shared_ptr<MediaChannel> channel;
            {
                const std::lock_guard lock(microphone_mutex);
                channel = incoming_microphone;
            }
            if (channel && header.stream_id == channel->stream_id() && channel->open(datagram, header, payload)) {
                config.microphone->packet(header.media_timestamp, payload);
            }
        }
    }

    void accept_feedback(const std::vector<uint8_t> &payload, uint32_t key_epoch) {
        // Telemetry only: it must never change what is sent (docs/04 section 3).
        if (payload.size() != GM_FEEDBACK_PAYLOAD_BYTES || read_u32_be(payload.data()) != speakers->stream_id() ||
            read_u32_be(payload.data() + 4u) != key_epoch) {
            return;
        }
        ++feedback_received;
        last_feedback = Clock::now().time_since_epoch().count();
    }

    void stop_receiver() {
        closing = true;
        if (receiver.joinable()) {
            receiver.join();
        }
    }

    // Sending: runs on one sender thread per stream.start.

    SegmentEnd send_segment(AudioSource &source, const std::atomic<bool> &abort) {
        const AudioThreadPriority priority;
        PacketPacer pacer;
        PcmPacket pcm{};
        std::array<uint8_t, GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES> payload{};
        const auto origin = Clock::now();
        uint64_t index = 0u;
        uint64_t skipped = 0u;
        uint32_t consecutive_failures = 0u;
        while (!abort) {
            const auto due = origin + index * kPacketInterval;
            pacer.wait_until(due);
            source.render(next_timestamp, pcm);
            const auto now = Clock::now();
            const auto late = now - due;
            if (late > kSendFreshness) {
                const auto count = static_cast<uint64_t>(late / kPacketInterval);
                index += count;
                next_timestamp += count * kFramesPerPacket;
                packets_skipped += count;
                skipped += count;
                if (skipped >= kDiscontinuityPackets) {
                    return SegmentEnd::discontinuity;
                }
                continue;
            }
            const auto late_us = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(late).count());
            raise_to(max_late_us, late_us);
            if (late_us > 2000u) {
                ++late_over_2ms;
            }
            for (size_t sample = 0u; sample < pcm.size(); ++sample) {
                const auto value = static_cast<uint16_t>(pcm[sample]);
                payload[sample * 2u] = static_cast<uint8_t>(value & 0xffu);
                payload[sample * 2u + 1u] = static_cast<uint8_t>(value >> 8u);
            }
            if (!speakers->poll_path(now)) {
                return SegmentEnd::path_lost;
            }
            const MediaChannel::EpochPtr keys = speakers->adopt_keys();
            if (speakers->send(*keys, GM_MEDIA_KIND_AUDIO, next_timestamp,
                               gm_bytes{payload.data(), payload.size()}) == GM_OK) {
                ++packets_sent;
                consecutive_failures = 0u;
            } else {
                ++send_failures;
                if (++consecutive_failures >= kMaxConsecutiveSendFailures) {
                    return SegmentEnd::send_failed;
                }
            }
            next_timestamp += kFramesPerPacket;
            ++index;
        }
        return SegmentEnd::stopped;
    }

    void warn_if_feedback_missing(Clock::time_point started) {
        const Clock::time_point last{Clock::duration(last_feedback.load())};
        const bool missing = Clock::now() - std::max(last, started) >= config.feedback_warning;
        if (missing != feedback_missing) {
            feedback_missing = missing;
            log(missing ? "no feedback from the server; continuing without it" : "server feedback received");
        }
    }

    // Runs one start..stop transaction while keeping the control session alive.
    SegmentEnd run_segment(AudioSource &source, const std::atomic<bool> &stop,
                           std::optional<Clock::time_point> run_deadline) {
        const std::string stream = "\"stream_id\":" + std::to_string(speakers->stream_id());
        if (std::strcmp(request("stream.start", stream + ",\"first_media_timestamp\":\"" +
                                                    std::to_string(next_timestamp) + "\"").state,
                        "started") != 0) {
            throw std::runtime_error("server did not start the stream");
        }

        std::mutex mutex;
        std::condition_variable finished;
        std::optional<SegmentEnd> end;
        std::exception_ptr failure;
        std::atomic<bool> abort{false};
        std::thread sender([&] {
            std::optional<SegmentEnd> result;
            std::exception_ptr error;
            try {
                result = send_segment(source, abort);
            } catch (...) {
                error = std::current_exception();
            }
            std::lock_guard lock(mutex);
            end = result.value_or(SegmentEnd::send_failed);
            failure = error;
            finished.notify_all();
        });
        struct Joiner {
            std::atomic<bool> &abort;
            std::thread &thread;
            ~Joiner() {
                abort = true;
                if (thread.joinable()) {
                    thread.join();
                }
            }
        };
        {
            const Joiner joiner{abort, sender};
            const auto started = Clock::now();
            auto next_ping = started + config.ping_interval;
            for (;;) {
                {
                    std::unique_lock lock(mutex);
                    if (finished.wait_for(lock, milliseconds(20), [&] { return end.has_value(); })) {
                        break;
                    }
                }
                const auto now = Clock::now();
                if (stop || (run_deadline && now >= *run_deadline)) {
                    abort = true;
                    continue;
                }
                warn_if_feedback_missing(started);
                rekey_if_due(*speakers);
                drive_microphone();
                drive_camera();
                drive_sharing(input);
                drive_sharing(clipboard);
                if (now >= next_ping) {
                    const std::string token = "ping-" + std::to_string(last_request_id + 1u);
                    if (token != request("ping", "\"token\":\"" + token + "\"").token) {
                        throw std::runtime_error("server answered a ping with the wrong token");
                    }
                    next_ping = now + config.ping_interval;
                }
            }
        }
        if (failure) {
            std::rethrow_exception(failure);
        }
        if (std::strcmp(request("stream.stop", stream).state, "stopped") != 0) {
            throw std::runtime_error("server did not stop the stream");
        }
        return *end;
    }

    void open_control_connection() {
        tls.reset();
        gm_runtime_tcp_socket *new_tcp = nullptr;
        require_runtime(gm_runtime_tcp_connect(config.host.c_str(), config.port, kIoTimeoutMs, &new_tcp), "connect");
        tcp.reset(new_tcp);
        gm_runtime_tls_session *new_tls = nullptr;
        require_runtime(gm_runtime_tls_client_create(
                            new_tcp, config.identity,
                            gm_bytes{config.server_digest.data(), config.server_digest.size()}, &new_tls),
                        "TLS setup");
        tls.reset(new_tls);
        require_runtime(gm_runtime_tls_handshake(new_tls), "TLS handshake");
    }

    gm_control_message_info say_hello(const std::string &udp_port_field, bool with_camera, bool with_input, bool with_clipboard) {
        return request("session.hello", "\"role\":\"win-client\",\"client_name\":\"" + escape_json(config.client_name) +
                                            "\",\"versions\":[1]," + udp_port_field +
                                            (config.microphone != nullptr ? ",\"microphone\":true" : "") +
                                            (with_camera ? ",\"camera\":true" : "") + (with_input ? ",\"input\":true" : "") +
                                            (with_clipboard ? ",\"clipboard\":true" : ""));
    }

    void close_session() {
        close_sharing(clipboard);
        close_sharing(input);
        if (camera_stream_id != 0u) {
            stop_camera();
            (void)request_or_error("stream.close", "\"stream_id\":" + std::to_string(camera_stream_id));
            camera.reset();
        }
        close_microphone();
        (void)request("stream.close", "\"stream_id\":" + std::to_string(speakers->stream_id()));
        try {
            (void)request("session.close", "");
        } catch (const std::exception &) {
            // The server may close the connection instead of replying (docs/03 section 4.5).
        }
        stop_receiver();
    }

    StreamConfig config;
    Log log;
    std::unique_ptr<gm_runtime_tcp_socket, Destroy> tcp;
    std::unique_ptr<gm_runtime_tls_session, Destroy> tls;  // Destroyed before tcp.
    std::unique_ptr<gm_runtime_udp_socket, Destroy> udp;
    uint32_t last_request_id = 0u;

    MediaLink link;
    uint16_t server_udp_port = 0u;
    std::unique_ptr<MediaChannel> speakers;
    std::atomic<const MediaChannel *> speakers_for_stats{nullptr}; // stats() can run during connect().
    uint64_t next_timestamp = GM_AUDIO_SAMPLE_RATE_HZ;
    bool feedback_missing = false;

    // Control thread only.
    bool microphone_offered = false;
    std::shared_ptr<MediaChannel> microphone;
    bool microphone_started = false;
    std::optional<uint64_t> microphone_refused; // The recording that the Mac refused, or 0.
    Clock::time_point microphone_retry_at{};
    std::string microphone_problem;

    bool camera_offered = false;
    uint32_t camera_stream_id = 0u;
    bool camera_started = false; // As far as the server has said.
    std::unique_ptr<CameraConnection> camera;
    std::optional<uint64_t> camera_refused; // The use that the Mac refused.
    Clock::time_point camera_retry_at{};
    Clock::time_point next_keyframe_request{};
    std::string camera_problem;

    SharedStream input{"input", "mouse", [this] { return config.input->enabled(); },
                       [this](AttachTarget target) { return std::make_unique<InputConnection>(std::move(target), *config.input, log); }};
    SharedStream clipboard{"clipboard", "clipboard", [this] { return config.clipboard->enabled(); }, [this](AttachTarget target) {
                               return std::make_unique<ClipboardConnection>(std::move(target), *config.clipboard, log);
                           }};

    std::mutex microphone_mutex;
    std::shared_ptr<MediaChannel> incoming_microphone; // The receiver thread's view of it.

    std::atomic<uint64_t> packets_sent{0u};
    std::atomic<uint64_t> packets_skipped{0u};
    std::atomic<uint64_t> send_failures{0u};
    std::atomic<uint64_t> restarts{0u};
    std::atomic<uint64_t> feedback_received{0u};
    std::atomic<uint64_t> late_over_2ms{0u};
    std::atomic<uint32_t> max_late_us{0u};
    std::atomic<Clock::rep> last_feedback{0};

    std::atomic<bool> closing{false};
    std::thread receiver;
};

StreamSession::StreamSession(StreamConfig config, Log log)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(log))) {}

StreamSession::~StreamSession() = default;

void StreamSession::connect() {
    Impl &self = *impl_;
    if (self.config.identity == nullptr ||
        (!self.config.accept_server_id && self.config.expected_server_id.empty())) {
        throw std::invalid_argument("a client identity and expected server ID are required");
    }

    self.open_control_connection();
    gm_runtime_udp_socket *udp = nullptr;
    require_runtime(gm_runtime_udp_bind_ipv4(self.config.udp_port, kUdpPollMs, &udp), "UDP bind");
    self.udp.reset(udp);
    uint16_t local_port = 0u;
    require_runtime(gm_runtime_udp_local_port(udp, &local_port), "UDP port");
    const std::string udp_port = "\"udp_port\":" + std::to_string(local_port);

    gm_control_message_info hello{};
    for (bool with_camera = self.config.camera != nullptr, with_input = self.config.input != nullptr,
              with_clipboard = self.config.clipboard != nullptr;;) {
        const auto asked = Clock::now();
        try {
            hello = self.say_hello(udp_port, with_camera, with_input, with_clipboard);
            break;
        } catch (const std::exception &) {
            // An older Mac app closes the connection when it reads an unknown field. Leave
            // out the newest one first.
            if ((!with_camera && !with_input && !with_clipboard) || Clock::now() - asked > std::chrono::seconds(2)) {
                throw;
            }
            self.log(with_clipboard ? "this Mac app may not support sharing the clipboard yet"
                     : with_input ? "this Mac app may not support sharing the mouse yet"
                                : "this Mac app does not support the camera yet");
            (with_clipboard ? with_clipboard : with_input ? with_input : with_camera) = false;
        }
        self.open_control_connection();
    }
    const bool expected = self.config.accept_server_id ? self.config.accept_server_id(hello.server_id)
                                                       : self.config.expected_server_id == hello.server_id;
    if (std::strcmp(hello.role, "apple-output-server") != 0 || !expected) {
        throw std::runtime_error("connected to an unexpected server");
    }
    self.microphone_offered = self.config.microphone != nullptr && hello.microphone != 0u;
    self.camera_offered = self.config.camera != nullptr && hello.camera != 0u;
    self.input.offered = self.config.input != nullptr && hello.input != 0u;
    if (self.config.input != nullptr && self.config.input->enabled() && !self.input.offered) {
        self.log("the mouse stays here: this Mac app cannot receive it yet");
    }
    self.clipboard.offered = self.config.clipboard != nullptr && hello.clipboard != 0u;
    if (self.config.clipboard != nullptr && self.config.clipboard->enabled() && !self.clipboard.offered) {
        self.log("the clipboard is not shared: this Mac app cannot do so yet");
    }
    self.server_udp_port = static_cast<uint16_t>(hello.udp_port);

    const auto bound = self.request(
        "transport.bind", std::string("\"session_id\":\"") + hello.session_id + "\"," + udp_port);
    if (std::strcmp(bound.path_state, "bound") != 0) {
        throw std::runtime_error("server did not bind the UDP path");
    }

    const auto opened = self.request(
        "stream.open",
        "\"kind\":\"audio\",\"direction\":\"win_to_apple\",\"profile\":{\"codec\":\"pcm_s16le\","
        "\"sample_rate_hz\":48000,\"channels\":2,\"channel_layout\":\"stereo\",\"frames_per_packet\":240},"
        "\"playout_target_ms\":" + std::to_string(self.config.playout_target_ms));
    if (std::strcmp(opened.path_state, "probing") != 0 || opened.stream_id == 0u || opened.key_epoch == 0u) {
        throw std::runtime_error("server did not open the stream");
    }

    MediaLink &link = self.link;
    link.tls = self.tls.get();
    link.udp = udp;
    link.host = self.config.host;
    link.port = self.server_udp_port;
    link.session_id = decode_session_id(hello.session_id);
    require_runtime(gm_runtime_identity_spki_sha256(
                        self.config.identity, gm_mut_bytes{link.client_digest.data(), link.client_digest.size()}),
                    "client identity");
    link.server_digest = self.config.server_digest;
    link.refresh_interval = self.config.path_refresh_interval;
    link.retry_interval = self.config.path_retry_interval;
    link.deadline = self.config.path_deadline;
    self.speakers = std::make_unique<MediaChannel>(link, opened.stream_id, GM_MEDIA_DIRECTION_WIN_TO_APPLE,
                                                   opened.key_epoch);
    self.speakers_for_stats = self.speakers.get();

    self.receiver = std::thread([&self] { self.receive_loop(); });
    do {
        if (!self.speakers->poll_path(Clock::now())) {
            throw std::runtime_error("no valid reply on the UDP path");
        }
    } while (!self.speakers->wait_until_validated(milliseconds(20)));
    self.log("connected; UDP path validated from local port " + std::to_string(local_port));
}

void StreamSession::run(AudioSource &source, const std::atomic<bool> &stop, milliseconds max_duration) {
    Impl &self = *impl_;
    std::optional<Clock::time_point> deadline;
    if (max_duration.count() > 0) {
        deadline = Clock::now() + max_duration;
    }
    Impl::SegmentEnd end = Impl::SegmentEnd::discontinuity;
    while (end == Impl::SegmentEnd::discontinuity) {
        end = self.run_segment(source, stop, deadline);
        if (end == Impl::SegmentEnd::discontinuity) {
            ++self.restarts;
            self.log("restarting the stream after dropping stale audio");
        }
    }
    self.close_session();
    if (end == Impl::SegmentEnd::path_lost) {
        throw std::runtime_error("stopped: the UDP path is no longer answering");
    }
    if (end == Impl::SegmentEnd::send_failed) {
        throw std::runtime_error("stopped: UDP sends keep failing");
    }
}

StreamStats StreamSession::stats() const {
    const Impl &self = *impl_;
    StreamStats stats;
    stats.packets_sent = self.packets_sent;
    stats.packets_skipped = self.packets_skipped;
    stats.send_failures = self.send_failures;
    stats.restarts = self.restarts;
    if (const MediaChannel *speakers = self.speakers_for_stats) {
        stats.rekeys = speakers->rekeys();
        stats.paths_validated = speakers->paths_validated();
    }
    stats.feedback_received = self.feedback_received;
    stats.late_over_2ms = self.late_over_2ms;
    stats.max_late_us = self.max_late_us;
    return stats;
}

}
