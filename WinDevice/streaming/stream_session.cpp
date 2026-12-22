#include "stream_session.h"

#include "packet_pacer.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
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
constexpr size_t kChallengeBytes = 12u;
constexpr size_t kMaxChallengeAttempts = 3u;
constexpr size_t kMaxChallengesPerMinute = 8u;
constexpr auto kOldEpochGrace = milliseconds(GM_REKEY_GRACE_MS);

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
    using Challenge = std::array<uint8_t, kChallengeBytes>;
    struct SentChallenge {
        Challenge value;
        Clock::time_point at;
    };

    // One generation of media keys.
    struct Epoch {
        Epoch() {
            replay.struct_size = sizeof(replay);
            (void)gm_replay_window_init(&replay);
        }
        ~Epoch() {
            SecureZeroMemory(&forward, sizeof(forward));
            SecureZeroMemory(&reverse, sizeof(reverse));
        }
        Epoch(const Epoch &) = delete;
        Epoch &operator=(const Epoch &) = delete;

        uint32_t id = 0u;
        gm_directional_keys forward{};
        gm_directional_keys reverse{};
        // Belongs to the control thread until a segment starts, then to that segment's
        // sender thread until it is joined.
        uint64_t next_sequence = 0u;
        gm_replay_window replay{}; // Receiver thread only.
    };
    using EpochPtr = std::shared_ptr<Epoch>;
    enum class SegmentEnd { stopped, discontinuity, path_lost, send_failed };

    Impl(StreamConfig stream_config, Log stream_log)
        : config(std::move(stream_config)), log(std::move(stream_log)) {
        if (!log) {
            log = [](const std::string &) {};
        }
    }

    ~Impl() { stop_receiver(); }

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
        send_request("\"type\":\"" + type + "\"" + (fields.empty() ? "" : "," + fields));
        for (int count = 0; count < 16; ++count) {
            const gm_control_message_info info = receive_message();
            if (info.kind == GM_CONTROL_RESPONSE_RESULT && info.id == last_request_id) {
                return info;
            }
            if (info.kind == GM_CONTROL_RESPONSE_ERROR) {
                throw std::runtime_error("server refused " + type);
            }
            if (info.kind == GM_CONTROL_EVENT_STREAM_STOPPED) {
                throw std::runtime_error(std::string("server stopped the stream: ") + info.reason);
            }
            if (info.kind < GM_CONTROL_EVENT_STREAM_STARTED) {
                throw std::runtime_error("unexpected response to " + type);
            }
            log(std::string("server event: ") + info.type);
        }
        throw std::runtime_error("too many events before the response to " + type);
    }

    // Media keys.

    EpochPtr make_epoch(uint32_t id) {
        const auto created = std::make_shared<Epoch>();
        created->id = id;
        created->forward = derive_stream_keys(tls.get(), session_id, stream_id, GM_MEDIA_DIRECTION_WIN_TO_APPLE, id,
                                            client_digest, config.server_digest);
        created->reverse = derive_stream_keys(tls.get(), session_id, stream_id, GM_MEDIA_DIRECTION_APPLE_TO_WIN, id,
                                            config.server_digest, client_digest);
        // The sequence must never wrap, so redraw the rare values near the top.
        do {
            require_runtime(gm_runtime_random_bytes(gm_mut_bytes{
                                reinterpret_cast<uint8_t *>(&created->next_sequence), sizeof(created->next_sequence)}),
                            "initial sequence");
        } while (created->next_sequence > UINT64_MAX - UINT32_MAX);
        return created;
    }

    // Agrees new keys with the server. The sender thread then proves the UDP path
    // under them and switches; see adopt_next_epoch().
    void begin_rekey() {
        uint32_t id = 0u;
        {
            std::lock_guard lock(path_mutex);
            if (next_epoch) {
                return; // Still switching to the last one.
            }
            id = epoch->id + 1u;
        }
        const auto agreed = request("stream.rekey", "\"stream_id\":" + std::to_string(stream_id) +
                                                        ",\"key_epoch\":" + std::to_string(id));
        if (std::strcmp(agreed.state, "rekeying") != 0 || agreed.key_epoch != id) {
            throw std::runtime_error("server did not accept new media keys");
        }
        const EpochPtr created = make_epoch(id);
        epoch_started = Clock::now();
        std::lock_guard lock(path_mutex);
        next_epoch = created;
        next_epoch_valid = false;
        outstanding.clear();
        refresh_started = epoch_started;
        refresh_attempts = 0u;
    }

    // Returns the epoch to send with, moving to new keys once the path accepts them.
    EpochPtr adopt_next_epoch() {
        std::lock_guard lock(path_mutex);
        if (next_epoch && next_epoch_valid) {
            old_epoch = std::exchange(epoch, std::exchange(next_epoch, nullptr));
            old_epoch_expires = Clock::now() + kOldEpochGrace;
            ++rekeys;
        }
        return epoch;
    }

    EpochPtr find_epoch(uint32_t id) {
        std::lock_guard lock(path_mutex);
        if (old_epoch && Clock::now() >= old_epoch_expires) {
            old_epoch.reset();
        }
        for (const EpochPtr &known : {epoch, next_epoch, old_epoch}) {
            if (known && known->id == id) {
                return known;
            }
        }
        return nullptr;
    }

    // Outgoing media.

    gm_status send_media(Epoch &keys, uint32_t kind, uint64_t timestamp, gm_bytes payload) {
        gm_media_header header{};
        header.kind = kind;
        header.direction = GM_MEDIA_DIRECTION_WIN_TO_APPLE;
        std::memcpy(header.session_id, session_id.data(), session_id.size());
        header.stream_id = stream_id;
        header.key_epoch = keys.id;
        header.sequence = keys.next_sequence++;
        header.media_timestamp = timestamp;
        const std::vector<uint8_t> datagram = seal_datagram(
            header, payload, kind == GM_MEDIA_KIND_AUDIO ? keys.forward.media_key : keys.forward.path_key);
        return gm_runtime_udp_send_to(udp.get(), config.host.c_str(), server_udp_port,
                                      gm_bytes{datagram.data(), datagram.size()});
    }

    void send_challenge() {
        const auto now = Clock::now();
        Challenge value{};
        require_runtime(gm_runtime_random_bytes(gm_mut_bytes{value.data(), value.size()}), "path randomness");
        EpochPtr keys;
        {
            std::lock_guard lock(path_mutex);
            keys = next_epoch ? next_epoch : epoch;
            while (!recent_challenges.empty() && now - recent_challenges.front() >= std::chrono::minutes(1)) {
                recent_challenges.pop_front();
            }
            if (recent_challenges.size() >= kMaxChallengesPerMinute) {
                return;
            }
            recent_challenges.push_back(now);
            outstanding.push_back({value, now});
        }
        // A lost challenge looks the same as a failed send; the retry covers both.
        (void)send_media(*keys, GM_MEDIA_KIND_PATH_CHALLENGE, 0u, gm_bytes{value.data(), value.size()});
    }

    // Drives one validation round without blocking. Returns false once it has failed.
    bool poll_path_refresh(Clock::time_point now) {
        std::unique_lock lock(path_mutex);
        if (!refresh_started) {
            if (now - last_validated < config.path_refresh_interval) {
                return true;
            }
            refresh_started = now;
            refresh_attempts = 0u;
        }
        if (now - *refresh_started >= config.path_deadline) {
            return false;
        }
        const bool due = refresh_attempts < kMaxChallengeAttempts &&
                         now >= *refresh_started + refresh_attempts * config.path_retry_interval;
        if (due) {
            ++refresh_attempts;
            lock.unlock();
            send_challenge();
        }
        return true;
    }

    void validate_initial_path() {
        for (;;) {
            if (!poll_path_refresh(Clock::now())) {
                throw std::runtime_error("no valid reply on the UDP path");
            }
            std::unique_lock lock(path_mutex);
            if (path_changed.wait_for(lock, milliseconds(20), [&] { return paths_validated != 0u; })) {
                return;
            }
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
            if (gm_media_decode_header(datagram, &header) != GM_OK ||
                header.direction != GM_MEDIA_DIRECTION_APPLE_TO_WIN || header.stream_id != stream_id ||
                std::memcmp(header.session_id, session_id.data(), session_id.size()) != 0) {
                continue;
            }
            const bool is_path = header.kind == GM_MEDIA_KIND_PATH_RESPONSE;
            if (!is_path && header.kind != GM_MEDIA_KIND_FEEDBACK) {
                continue;
            }
            const EpochPtr keys = find_epoch(header.key_epoch);
            uint32_t replay_result = 0u;
            if (!keys ||
                !open_datagram(datagram, header, is_path ? keys->reverse.path_key : keys->reverse.media_key,
                               payload) ||
                gm_replay_window_accept(&keys->replay, header.sequence, &replay_result) != GM_OK ||
                replay_result != GM_REPLAY_ACCEPTED) {
                continue;
            }
            if (is_path) {
                accept_path_response(payload, *keys);
            } else {
                accept_feedback(payload, *keys);
            }
        }
    }

    void accept_path_response(const std::vector<uint8_t> &payload, const Epoch &keys) {
        const auto now = Clock::now();
        std::lock_guard lock(path_mutex);
        if (&keys != (next_epoch ? next_epoch : epoch).get()) {
            return; // Only the newest keys can validate the path.
        }
        std::erase_if(outstanding, [&](const SentChallenge &sent) {
            return now - sent.at >= config.path_deadline;
        });
        const auto match = std::find_if(outstanding.begin(), outstanding.end(), [&](const SentChallenge &sent) {
            return std::equal(sent.value.begin(), sent.value.end(), payload.begin(), payload.end());
        });
        if (match == outstanding.end()) {
            return;
        }
        outstanding.erase(match);
        last_validated = now;
        refresh_started.reset();
        next_epoch_valid = next_epoch != nullptr;
        ++paths_validated;
        path_changed.notify_all();
    }

    void accept_feedback(const std::vector<uint8_t> &payload, const Epoch &keys) {
        // Telemetry only: it must never change what is sent (docs/04 section 3).
        if (payload.size() != GM_FEEDBACK_PAYLOAD_BYTES || read_u32_be(payload.data()) != stream_id ||
            read_u32_be(payload.data() + 4u) != keys.id) {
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
            if (!poll_path_refresh(now)) {
                return SegmentEnd::path_lost;
            }
            const EpochPtr keys = adopt_next_epoch();
            if (send_media(*keys, GM_MEDIA_KIND_AUDIO, next_timestamp,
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
        const std::string stream = "\"stream_id\":" + std::to_string(stream_id);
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
                if (now - epoch_started >= config.rekey_interval) {
                    begin_rekey();
                }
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

    void close_session() {
        (void)request("stream.close", "\"stream_id\":" + std::to_string(stream_id));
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

    SessionId session_id{};
    uint32_t stream_id = 0u;
    uint16_t server_udp_port = 0u;
    SpkiDigest client_digest{};
    Clock::time_point epoch_started{}; // Control thread only.
    uint64_t next_timestamp = GM_AUDIO_SAMPLE_RATE_HZ;
    bool feedback_missing = false;

    std::mutex path_mutex; // Guards everything down to last_validated.
    EpochPtr epoch;
    EpochPtr next_epoch; // Agreed with the server, but not yet used for audio.
    EpochPtr old_epoch;  // Still accepted from the server for a short time.
    Clock::time_point old_epoch_expires{};
    bool next_epoch_valid = false;
    std::condition_variable path_changed;
    std::vector<SentChallenge> outstanding;
    std::deque<Clock::time_point> recent_challenges;
    std::optional<Clock::time_point> refresh_started;
    size_t refresh_attempts = 0u;
    Clock::time_point last_validated{};
    std::atomic<uint64_t> paths_validated{0u};

    std::atomic<uint64_t> packets_sent{0u};
    std::atomic<uint64_t> packets_skipped{0u};
    std::atomic<uint64_t> send_failures{0u};
    std::atomic<uint64_t> restarts{0u};
    std::atomic<uint64_t> rekeys{0u};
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

    gm_runtime_tcp_socket *tcp = nullptr;
    require_runtime(gm_runtime_tcp_connect(self.config.host.c_str(), self.config.port, kIoTimeoutMs, &tcp),
                    "connect");
    self.tcp.reset(tcp);
    gm_runtime_tls_session *tls = nullptr;
    require_runtime(gm_runtime_tls_client_create(
                        tcp, self.config.identity,
                        gm_bytes{self.config.server_digest.data(), self.config.server_digest.size()}, &tls),
                    "TLS setup");
    self.tls.reset(tls);
    require_runtime(gm_runtime_tls_handshake(tls), "TLS handshake");
    gm_runtime_udp_socket *udp = nullptr;
    require_runtime(gm_runtime_udp_bind_ipv4(self.config.udp_port, kUdpPollMs, &udp), "UDP bind");
    self.udp.reset(udp);
    uint16_t local_port = 0u;
    require_runtime(gm_runtime_udp_local_port(udp, &local_port), "UDP port");
    const std::string udp_port = "\"udp_port\":" + std::to_string(local_port);

    const auto hello = self.request(
        "session.hello", "\"role\":\"win-client\",\"client_name\":\"" + escape_json(self.config.client_name) +
                             "\",\"versions\":[1]," + udp_port);
    const bool expected = self.config.accept_server_id ? self.config.accept_server_id(hello.server_id)
                                                       : self.config.expected_server_id == hello.server_id;
    if (std::strcmp(hello.role, "apple-output-server") != 0 || !expected) {
        throw std::runtime_error("connected to an unexpected server");
    }
    self.session_id = decode_session_id(hello.session_id);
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
    self.stream_id = opened.stream_id;

    require_runtime(gm_runtime_identity_spki_sha256(
                        self.config.identity, gm_mut_bytes{self.client_digest.data(), self.client_digest.size()}),
                    "client identity");
    self.epoch = self.make_epoch(opened.key_epoch);
    self.epoch_started = Clock::now();

    self.receiver = std::thread([&self] { self.receive_loop(); });
    self.refresh_started = Clock::now();
    self.validate_initial_path();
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
    stats.rekeys = self.rekeys;
    stats.paths_validated = self.paths_validated;
    stats.feedback_received = self.feedback_received;
    stats.late_over_2ms = self.late_over_2ms;
    stats.max_late_us = self.max_late_us;
    return stats;
}

}
