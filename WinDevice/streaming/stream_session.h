#pragma once

#include "audio_source.h"
#include "camera_sink.h"
#include "clipboard_connection.h"
#include "input_endpoint.h"
#include "media_crypto.h"
#include "microphone_feeder.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace ghostmedia::win {

struct StreamConfig {
    std::string host;  // Numeric IPv4 address of the Apple output server.
    uint16_t port = 0u;
    uint16_t udp_port = 0u;  // 0 picks a free local port.
    uint16_t playout_target_ms = 30u;
    std::string client_name = "GhostMedia Windows";
    std::string expected_server_id;
    // Used instead of expected_server_id when set. Called once the server is authenticated.
    std::function<bool(const std::string &)> accept_server_id;
    const gm_runtime_identity *identity = nullptr;
    SpkiDigest server_digest{};
    // Offers to receive the Mac's microphone when set. Must outlive the session.
    MicrophoneSink *microphone = nullptr;
    // The same for its camera.
    CameraSink *camera = nullptr;
    // Offers to share this computer's mouse when set.
    InputEndpoint *input = nullptr;
    // Offers to share its clipboard when set.
    ClipboardEndpoint *clipboard = nullptr;

    // Protocol timings from docs/03 and docs/04. Tests shorten them.
    std::chrono::milliseconds path_refresh_interval{20'000};
    std::chrono::milliseconds path_retry_interval{1'000};
    std::chrono::milliseconds path_deadline{5'000};
    std::chrono::milliseconds ping_interval{2'000};
    std::chrono::milliseconds feedback_warning{3'000};
    std::chrono::milliseconds camera_retry{2'000}; // After a lost video connection.
    std::chrono::milliseconds camera_failure_retry{10'000}; // While the Mac's camera does not work.
    std::chrono::milliseconds camera_silence{3'000};
    std::chrono::milliseconds keyframe_interval{1'000};
    std::chrono::milliseconds input_retry{2'000}; // After a lost connection for input or the clipboard.
    std::chrono::milliseconds input_failure_retry{10'000}; // After the Mac refused the stream.
    std::chrono::milliseconds input_silence{3'000};
    // Keys must be replaced within 30 minutes; this leaves room to finish in time.
    std::chrono::milliseconds rekey_interval{std::chrono::minutes(28)};
};

struct StreamStats {
    uint64_t packets_sent = 0u;
    uint64_t packets_skipped = 0u;  // Dropped as stale; the timeline still advances.
    uint64_t send_failures = 0u;
    uint64_t restarts = 0u;  // stop/start transactions after 120 ms of drops.
    uint64_t rekeys = 0u;
    uint64_t paths_validated = 0u;
    uint64_t feedback_received = 0u;
    uint64_t late_over_2ms = 0u;
    uint32_t max_late_us = 0u;
};

// One secured connection carrying one 48 kHz stereo PCM stream. It replaces its media
// keys regularly without interrupting the audio.
class StreamSession {
public:
    using Log = std::function<void(const std::string &)>;

    StreamSession(StreamConfig config, Log log);
    ~StreamSession();
    StreamSession(const StreamSession &) = delete;
    StreamSession &operator=(const StreamSession &) = delete;

    // Establishes TLS and control, opens the stream, and validates the UDP path.
    void connect();

    // Streams until stop is set or max_duration passes (zero: no limit), then
    // closes the session. Throws if the stream fails.
    void run(AudioSource &source, const std::atomic<bool> &stop,
             std::chrono::milliseconds max_duration = {});

    StreamStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
