// Runs StreamSession against an in-process Apple output server on loopback. The
// server uses the shared control state machine, so lifecycle mistakes are caught.

#include "loopback_source.h"
#include "stream_session.h"
#include "stream_supervisor.h"

#include <cstring>
#include <iostream>
#include <map>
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

class TestServer {
public:
    TestServer(const Identity &server, const Identity &client, uint16_t listen_port = 0u)
        : server_(server), client_(client) {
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
    }

    uint16_t port = 0u;
    std::atomic<bool> answer_challenges{true};
    std::atomic<bool> vanish{false};  // Drops the connection at the next request.
    std::atomic<size_t> packets{0u};
    // Read these only after finish().
    std::string failure;
    bool closed_cleanly = false;
    uint32_t pings = 0u;
    uint32_t challenges = 0u;
    std::vector<uint64_t> starts;
    std::vector<AudioPacket> audio;

private:
    void serve() {
        require(gm_runtime_tcp_accept(listener_, 5000u, &connection_), "accept");
        require(gm_runtime_tls_server_create(connection_, server_.value.get(),
                                             gm_bytes{client_.digest.data(), client_.digest.size()}, &tls_),
                "TLS setup");
        require(gm_runtime_tls_handshake(tls_), "TLS handshake");

        gm_control_session_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        config.role = GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER;
        config.apple_udp_port = udp_port_;
        config.max_audio_subscribers = 1u;
        config.playout_target_ms_min = 15u;
        config.playout_target_ms_max = 120u;
        config.output_available = 1u;
        std::memcpy(config.server_id, kServerId, sizeof(kServerId));
        std::memcpy(config.boot_id, kBootId, sizeof(kBootId));
        std::memcpy(config.session_id, kSessionId, sizeof(kSessionId));
        gm_control_session session{};
        session.struct_size = sizeof(session);
        require(gm_control_session_init(&config, &session), "control session");

        while (session.state != GM_CONTROL_SESSION_STATE_CLOSED) {
            const std::vector<uint8_t> json = receive();
            if (vanish) {
                return;
            }
            gm_control_action action{};
            action.struct_size = sizeof(action);
            if (path_answered_) {
                (void)gm_control_session_mark_path_validated(&session, 1u, 1u, &action);
            }
            action = gm_control_action{};
            action.struct_size = sizeof(action);
            require(gm_control_session_ingest(&session, gm_bytes{json.data(), json.size()}, 1u, &action),
                    ("control request " + std::string(json.begin(), json.end())).c_str());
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

    void respond(const gm_control_action &action) {
        std::string result;
        switch (action.kind) {
        case GM_CONTROL_ACTION_SEND_SESSION_HELLO_RESULT:
            result = std::string("\"version\":1,\"role\":\"apple-output-server\",\"server_id\":\"") + kServerId +
                     "\",\"session_id\":\"" + kSessionId + "\",\"boot_id\":\"" + kBootId +
                     "\",\"udp_port\":" + std::to_string(udp_port_) +
                     ",\"capabilities\":{\"audio_send\":false,\"audio_receive\":true,\"microphone\":false,"
                     "\"camera\":false,\"audio_profiles\":[" + kProfile +
                     "]},\"limits\":{\"max_audio_subscribers\":1,\"playout_target_ms_min\":15,"
                     "\"playout_target_ms_max\":120}";
            break;
        case GM_CONTROL_ACTION_SEND_TRANSPORT_BIND_RESULT:
            result = "\"udp_port\":" + std::to_string(udp_port_) + ",\"path_state\":\"bound\"";
            break;
        case GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT: {
            add_epoch(1u);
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
            add_epoch(action.key_epoch);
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
        const std::string json = "{\"v\":1,\"id\":" + std::to_string(action.response_id) +
                                 ",\"type\":\"result\",\"result\":{" + result + "}}";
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

    void add_epoch(uint32_t epoch) {
        const SessionId id = decode_session_id(kSessionId);
        EpochKeys keys;
        keys.forward = derive_stream_keys(tls_, id, 1u, GM_MEDIA_DIRECTION_WIN_TO_APPLE, epoch, client_.digest,
                                          server_.digest);
        keys.reverse = derive_stream_keys(tls_, id, 1u, GM_MEDIA_DIRECTION_APPLE_TO_WIN, epoch, server_.digest,
                                          client_.digest);
        std::lock_guard lock(mutex_);
        epochs_[epoch] = keys;
    }

    void send(const char *host, uint16_t port_number, uint32_t kind, const std::vector<uint8_t> &payload,
              uint32_t epoch, const uint8_t *key) {
        gm_media_header header{};
        header.kind = kind;
        header.direction = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
        const SessionId id = decode_session_id(kSessionId);
        std::memcpy(header.session_id, id.data(), id.size());
        header.stream_id = 1u;
        header.key_epoch = epoch;
        header.sequence = reverse_sequence_++;
        const auto datagram = seal_datagram(header, gm_bytes{payload.data(), payload.size()}, key);
        (void)gm_runtime_udp_send_to(udp_, host, port_number, gm_bytes{datagram.data(), datagram.size()});
    }

    void receive_media() {
        std::array<uint8_t, GM_MEDIA_MAX_DATAGRAM_BYTES> buffer{};
        std::vector<uint8_t> payload;
        while (!closing_) {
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
                keys = epochs_[header.key_epoch];
            }
            if (!open_datagram(datagram, header, is_challenge ? keys.forward.path_key : keys.forward.media_key,
                               payload)) {
                continue;
            }
            if (is_challenge) {
                ++challenges;
                if (answer_challenges) {
                    path_answered_ = true;
                    send(host, source_port, GM_MEDIA_KIND_PATH_RESPONSE, payload, header.key_epoch,
                         keys.reverse.path_key);
                }
                continue;
            }
            std::lock_guard lock(mutex_);
            audio.push_back({header.sequence, header.media_timestamp, header.key_epoch, starts.size(), payload});
            ++packets;
            if (audio.size() % 100u == 0u) {
                std::vector<uint8_t> feedback(GM_FEEDBACK_PAYLOAD_BYTES);
                feedback[3] = 1u;
                feedback[7] = static_cast<uint8_t>(header.key_epoch);
                send(host, source_port, GM_MEDIA_KIND_FEEDBACK, feedback, header.key_epoch, keys.reverse.media_key);
            }
        }
    }

    const Identity &server_;
    const Identity &client_;
    gm_runtime_tcp_socket *listener_ = nullptr;
    gm_runtime_tcp_socket *connection_ = nullptr;
    gm_runtime_tls_session *tls_ = nullptr;
    gm_runtime_udp_socket *udp_ = nullptr;
    uint16_t udp_port_ = 0u;
    std::map<uint32_t, EpochKeys> epochs_;
    uint64_t reverse_sequence_ = 77u;
    std::atomic<bool> path_answered_{false};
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
    const std::string_view scenario = argument_count == 2 ? arguments[1] : "";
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
        } else if (scenario == "reconnect") {
            test_reconnect();
        } else if (scenario == "system") {
            test_system();
        } else {
            std::cerr << "usage: GhostMediaWinStreamingTests steady|stall|path_loss|server_id|rekey|rekey_failure|reconnect|system\n";
            return 2;
        }
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    return failures == 0 ? 0 : 1;
}
