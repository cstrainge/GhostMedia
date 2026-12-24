#pragma once

#include "media_channel.h"
#include "member_channel.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

// Gives one 5 ms packet at a time: 960 bytes of stereo for sound, 480 of mono for a microphone.
// Called on the stream's own thread. first_frame skips ahead over audio that was dropped.
class PacketSource {
public:
    virtual ~PacketSource() = default;
    virtual void render(uint64_t first_frame, std::span<uint8_t> payload) = 0;
};

// Takes the packets as they arrive: some may be missing, late or out of order. No packet comes
// before begin() or after end().
class PacketSink {
public:
    struct Report { // For the sender's information (FEEDBACK in docs/04).
        uint64_t rendered_timestamp = 0u;
        uint32_t target_us = 0u;
        uint32_t buffered_us = 0u;
        uint16_t loss_permille = 0u;
        uint16_t late_permille = 0u;
        bool running = false;
        bool underflow = false;
    };
    virtual ~PacketSink() = default;
    virtual void begin(uint64_t first_timestamp) = 0;
    virtual void packet(uint64_t timestamp, std::span<const uint8_t> payload) = 0;
    virtual void end() = 0;
    virtual Report report() { return {}; }
};

struct AudioRoute {
    uint32_t kind = GM_GROUP_SOUND; // Or GM_GROUP_MICROPHONE.
    uint64_t from = 0u;
    uint64_t to = 0u;
    bool operator==(const AudioRoute &) const = default;
};

struct AudioStreamStats {
    uint64_t sent = 0u;
    uint64_t skipped = 0u; // Dropped here because they were too late to send.
    uint64_t send_failures = 0u;
    uint64_t received = 0u;
    uint64_t missing = 0u; // Never arrived, or arrived too late to fill their gap.
    uint64_t out_of_order = 0u;
    uint64_t feedback = 0u;
    uint64_t rekeys = 0u;
    uint32_t longest_wait_us = 0u; // Between two packets that arrived.
};

struct AudioStreamsConfig {
    gm_runtime_tls_session *tls = nullptr; // The control connection's.
    gm_runtime_udp_socket *udp = nullptr;  // Bound to the port that the hello names.
    std::string host;                      // The other end's address.
    SpkiDigest own_digest{};
    SpkiDigest peer_digest{};
    uint32_t playout_target_ms = 120u;
    // What is here for a route that the other end opens. Nothing refuses it for now.
    std::function<PacketSink *(const AudioRoute &)> sink;
    std::function<PacketSource *(const AudioRoute &)> source;
    std::function<void(const std::string &)> log;

    std::chrono::milliseconds rekey_interval{28 * 60'000};
    std::chrono::milliseconds path_refresh{25'000};
    std::chrono::milliseconds path_retry{1'000};
    std::chrono::milliseconds path_deadline{5'000};
    std::chrono::milliseconds open_again{2'000};
    std::chrono::milliseconds feedback_interval{500};
};

// The sound and microphones of one session (docs/14 sections 6 and 7), in both directions.
// The thread that owns the channel makes all calls, and passes the handler's on. Sources and
// sinks have to outlive this, and must not call back into it.
class AudioStreams {
public:
    AudioStreams(MemberChannel &channel, AudioStreamsConfig config);
    ~AudioStreams();
    AudioStreams(const AudioStreams &) = delete;
    AudioStreams &operator=(const AudioStreams &) = delete;

    // Keeps the route playing until stop(), and opens it again after a failure.
    void play(uint64_t from, uint64_t to, PacketSource &source);
    void record(uint64_t from, uint64_t to, PacketSink &sink);
    void stop(const AudioRoute &route);

    // After every MemberChannel::work().
    void poll();

    // From MemberHandler. The first two return false if it is not about these streams.
    bool request(const gm_member_message &message);
    bool event(const gm_member_message &message);
    void ended(const std::vector<gm_session_stream> &streams);
    void group_changed();

    AudioStreamStats stats(const AudioRoute &route) const;
    bool playing(const AudioRoute &route) const; // Started, and proved if this end sends.

private:
    struct Stream;
    using StreamPtr = std::shared_ptr<Stream>;
    struct Wanted {
        AudioRoute route;
        PacketSource *source = nullptr;
        PacketSink *sink = nullptr;
        StreamPtr stream;
        bool busy = false;    // A request is on its way.
        bool blocked = false; // Refused for good, until the configuration changes.
        std::string refusal;  // So that retries do not fill the log.
        MediaChannel::Clock::time_point next{};
    };

    void want(Wanted wanted);
    Wanted *find_wanted(const AudioRoute &route);
    StreamPtr find(uint32_t id) const;
    StreamPtr make(uint32_t id, const AudioRoute &route, bool ours, PacketSource *source, PacketSink *sink);
    void remove(const StreamPtr &stream);
    void drive(Wanted &wanted);
    void open(Wanted &wanted);
    void start(const StreamPtr &stream);
    void give_up(const StreamPtr &stream, const std::string &why);
    void rekey_if_due(const StreamPtr &stream);
    void send_stream(Stream &stream);
    void receive_loop();
    void receive(const std::vector<uint8_t> &datagram, bool again);
    void send_feedback();
    void log(const std::string &line) const;

    MemberChannel &channel_;
    const AudioStreamsConfig config_;
    std::vector<Wanted> wanted_;
    std::atomic<uint16_t> peer_port_{0u};

    struct Early {
        std::vector<uint8_t> datagram;
        MediaChannel::Clock::time_point at;
    };
    mutable std::mutex mutex_; // Guards the next two.
    std::vector<StreamPtr> streams_;
    std::vector<Early> early_; // For streams that are not known here yet.
    std::atomic<bool> closing_{false};
    std::thread receiver_;
};

}
