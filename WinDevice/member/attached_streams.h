#pragma once

#include "attach_points.h"
#include "member_channel.h"
#include "stream_connection.h"

#include <atomic>
#include <deque>
#include <optional>
#include <thread>

namespace ghostmedia::win {

struct AttachedRoute {
    uint32_t kind = 0u; // GM_GROUP_CAMERA, GM_GROUP_INPUT or GM_GROUP_CLIPBOARD
    uint64_t from = 0u; // Only a camera has devices.
    uint64_t to = 0u;
    bool operator==(const AttachedRoute &) const = default;
};

// What to do with a stream's connection. It runs on a thread of its own, returns soon after
// it is cancelled, which also signals wake, and throws when the connection ends.
struct AttachedJob {
    std::function<void(gm_runtime_tls_session *tls, Wake &wake, const std::atomic<bool> &cancelled)> run;
    uint32_t send_buffer = 0u; // Small, so that messages leave at once. 0 keeps the system's.
};

struct AttachedStreamsConfig {
    const gm_runtime_identity *identity = nullptr;
    std::string host; // The other end's, for the opener of the session.
    uint16_t port = 0u;
    MemberKey peer{};
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> peer_digest{};
    AttachPoints *points = nullptr;
    // For a stream that the other end asks for, at each start. Nothing if it is not available.
    std::function<std::optional<AttachedJob>(const AttachedRoute &)> job;
    std::function<void(const std::string &)> log;
    std::chrono::milliseconds again{2'000}; // After a refusal or a lost connection.
    std::chrono::milliseconds silence{3'000};
};

// The streams of one session that have a connection of their own (docs/14 section 6). The
// session's opener always makes the connection, whoever wants the stream. All calls come from
// the session's thread.
class AttachedStreams {
public:
    AttachedStreams(MemberChannel &channel, AttachedStreamsConfig config);
    ~AttachedStreams(); // Can take as long as silence if the other end does not answer.
    AttachedStreams(const AttachedStreams &) = delete;
    AttachedStreams &operator=(const AttachedStreams &) = delete;

    // Keeps a stream open and connected until stop().
    void want(const AttachedRoute &route, AttachedJob job, const gm_video_profile &video = {});
    void stop(const AttachedRoute &route);
    // Asks the camera at the other end for a keyframe, if it is running.
    void request_keyframe(const AttachedRoute &route);
    // Ends what the other end asked for. It may ask again.
    void withdraw(uint32_t kind, const std::string &reason);

    void poll();
    // Both return false for what is not about these streams.
    bool request(const gm_member_message &message);
    bool event(const gm_member_message &message);
    void ended(const std::vector<gm_session_stream> &streams);
    void group_changed();

private:
    using Clock = std::chrono::steady_clock;
    class Run;
    struct Stream {
        uint32_t id = 0u;
        AttachedRoute route;
        std::unique_ptr<Run> run;
    };
    struct Wanted {
        AttachedRoute route;
        AttachedJob job;
        gm_video_profile video{};
        uint32_t stream = 0u; // 0 while it is not open.
        bool busy = false;    // A request is on its way.
        bool blocked = false; // Until the configuration changes.
        Clock::time_point next{};
        Clock::time_point attach_until{}; // The other end is to connect by then.
        std::string problem;  // So that retries do not fill the log.
    };
    struct Arrived {
        uint32_t stream = 0u;
        AttachedSocket socket;
    };

    Wanted *find_wanted(const AttachedRoute &route);
    Stream *find(uint32_t id);
    void drive(Wanted &wanted);
    void open(Wanted &wanted);
    void start(Wanted &wanted);
    void take_arrivals();
    void launch(Stream &stream, AttachedJob job, AttachedSocket socket, const AttachToken *token);
    AttachToken expect(uint32_t stream);
    void end_run(Stream &stream);
    void remove(uint32_t id);
    void close(uint32_t id);
    void log(const std::string &line) const;
    void log_problem(Wanted &wanted, const std::string &problem);

    MemberChannel &channel_;
    const AttachedStreamsConfig config_;
    std::deque<Wanted> wanted_;
    std::deque<Stream> streams_;
    std::deque<std::unique_ptr<Run>> retired_; // Cancelled, and about to finish.
    struct Inbox {
        std::mutex mutex;
        std::deque<Arrived> arrived;
    };
    const std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
};

}
