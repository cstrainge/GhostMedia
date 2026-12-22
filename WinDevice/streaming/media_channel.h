#pragma once

#include "media_crypto.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// What the streams of one session share. The pointers must outlive every channel.
struct MediaLink {
    gm_runtime_tls_session *tls = nullptr;
    gm_runtime_udp_socket *udp = nullptr;
    std::string host;
    uint16_t port = 0u;
    SessionId session_id{};
    SpkiDigest client_digest{};
    SpkiDigest server_digest{};
    std::chrono::milliseconds refresh_interval{};
    std::chrono::milliseconds retry_interval{};
    std::chrono::milliseconds deadline{};
};

// The media keys and the UDP path of one stream (docs/02 section 7, docs/04 section 2).
//
// One thread at a time sends: it owns poll_path(), adopt_keys() and send(). The control
// thread owns the rekey calls, and the receiver thread owns open().
class MediaChannel {
public:
    using Clock = std::chrono::steady_clock;

    // One generation of media keys.
    struct Epoch {
        Epoch();
        ~Epoch();
        Epoch(const Epoch &) = delete;
        Epoch &operator=(const Epoch &) = delete;

        uint32_t id = 0u;
        gm_directional_keys forward{};
        gm_directional_keys reverse{};
        uint64_t next_sequence = 0u; // Sending thread only.
        gm_replay_window replay{};   // Receiver thread only.
    };
    using EpochPtr = std::shared_ptr<Epoch>;

    // audio_direction is the gm_media_direction in which this stream carries audio.
    MediaChannel(const MediaLink &link, uint32_t stream_id, uint32_t audio_direction, uint32_t key_epoch);

    uint32_t stream_id() const { return stream_id_; }

    // The epoch to request with stream.rekey, or nothing while a change is still under way.
    std::optional<uint32_t> next_key_epoch();
    // Call when the server has agreed to that epoch. The path is then proved under it.
    void install_keys(uint32_t key_epoch);
    Clock::time_point keys_installed() const { return keys_installed_; }

    // Returns the keys to send with, moving to new ones once the path accepts them.
    EpochPtr adopt_keys();
    gm_status send(Epoch &keys, uint32_t kind, uint64_t timestamp, gm_bytes payload);

    // Drives path validation without blocking. Returns false once it has failed.
    bool poll_path(Clock::time_point now);
    bool wait_until_validated(std::chrono::milliseconds timeout);
    // Whether the path is proved under the newest keys, with no key change under way.
    bool ready();

    // Authenticates a datagram for this stream and handles path responses itself. Returns
    // the epoch of an audio or feedback packet, whose plaintext is then in payload.
    std::optional<uint32_t> open(gm_bytes datagram, const gm_media_header &header, std::vector<uint8_t> &payload);

    uint64_t paths_validated() const { return paths_validated_; }
    uint64_t rekeys() const { return rekeys_; }

private:
    static constexpr size_t kChallengeBytes = 12u;
    using Challenge = std::array<uint8_t, kChallengeBytes>;
    struct SentChallenge {
        Challenge value;
        Clock::time_point at;
    };

    EpochPtr make_epoch(uint32_t id) const;
    EpochPtr find_epoch(uint32_t id);
    void send_challenge();
    void accept_path_response(const std::vector<uint8_t> &payload, const Epoch &keys);

    const MediaLink link_;
    const uint32_t stream_id_;
    const uint32_t audio_direction_;
    Clock::time_point keys_installed_{}; // Control thread only.

    std::mutex mutex_; // Guards everything down to last_validated_.
    EpochPtr epoch_;
    EpochPtr next_epoch_; // Agreed with the server, but not yet used for sending.
    EpochPtr old_epoch_;  // Still accepted from the server for a short time.
    Clock::time_point old_epoch_expires_{};
    bool next_epoch_valid_ = false;
    std::condition_variable path_changed_;
    std::vector<SentChallenge> outstanding_;
    std::deque<Clock::time_point> recent_challenges_;
    std::optional<Clock::time_point> refresh_started_;
    size_t refresh_attempts_ = 0u;
    Clock::time_point last_validated_{};

    std::atomic<uint64_t> paths_validated_{0u};
    std::atomic<uint64_t> rekeys_{0u};
};

}
