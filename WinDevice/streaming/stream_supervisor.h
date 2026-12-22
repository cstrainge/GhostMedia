#pragma once

#include "server_browser.h"
#include "stream_session.h"

#include <chrono>
#include <functional>
#include <mutex>
#include <vector>

namespace ghostmedia::win {

// Reconnection delays from docs/07: up to 250 ms at first, then growing by a random
// factor of 1.5 to 2 each time, to at most 10 s.
class ReconnectBackoff {
public:
    // random is in [0, 1).
    std::chrono::milliseconds next(double random);
    void reset() { limit_ms_ = 0.0; }

private:
    double limit_ms_ = 0.0;
};

// Keeps a stream running: opens a new session whenever one fails. Nothing from an old session is reused.
class StreamSupervisor {
public:
    StreamSupervisor(StreamConfig config, StreamSession::Log log);

    // Optional. find looks for other addresses when the current one does not answer, and
    // connected reports each address that led to the authenticated server. Both run on
    // the thread that calls run(); set them first.
    using Find = std::function<std::vector<ServerAddress>(const std::atomic<bool> &stop)>;
    using Connected = std::function<void(const ServerAddress &)>;
    void follow_server(Find find, Connected connected);

    // Without a host in the configuration, it first looks for one with find.
    // Returns once stop is set, which can take one network timeout.
    void run(AudioSource &source, const std::atomic<bool> &stop);

    // Totals over every session so far.
    StreamStats stats() const;
    uint64_t sessions() const;

private:
    void run_session(AudioSource &source, const std::atomic<bool> &stop);

    void try_next_address(const std::atomic<bool> &stop);

    StreamConfig config_; // Its address is the one to try next.
    ServerAddress last_good_;
    std::vector<ServerAddress> untried_;
    Find find_;
    Connected connected_;
    StreamSession::Log log_;
    mutable std::mutex mutex_; // Guards everything below.
    std::shared_ptr<StreamSession> current_;
    StreamStats finished_;
    uint64_t sessions_ = 0u;
};

}
