#include "stream_supervisor.h"

#include <algorithm>
#include <exception>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr double kFirstDelayMs = 250.0;
constexpr double kLongestDelayMs = 10'000.0;
constexpr auto kStableSession = std::chrono::seconds(30);

void add(StreamStats &total, const StreamStats &session) {
    total.packets_sent += session.packets_sent;
    total.packets_skipped += session.packets_skipped;
    total.send_failures += session.send_failures;
    total.restarts += session.restarts;
    total.rekeys += session.rekeys;
    total.paths_validated += session.paths_validated;
    total.feedback_received += session.feedback_received;
    total.late_over_2ms += session.late_over_2ms;
    total.max_late_us = std::max(total.max_late_us, session.max_late_us);
}

}

milliseconds ReconnectBackoff::next(double random) {
    if (limit_ms_ == 0.0) {
        limit_ms_ = kFirstDelayMs;
        return milliseconds(static_cast<milliseconds::rep>(random * kFirstDelayMs));
    }
    limit_ms_ = std::min(limit_ms_ * (1.5 + random * 0.5), kLongestDelayMs);
    return milliseconds(static_cast<milliseconds::rep>(limit_ms_));
}

StreamSupervisor::StreamSupervisor(StreamConfig config, StreamSession::Log log)
    : config_(std::move(config)), last_good_{config_.host, config_.port}, log_(std::move(log)) {
    if (!log_) {
        log_ = [](const std::string &) {};
    }
}

void StreamSupervisor::follow_server(Find find, Connected connected) {
    find_ = std::move(find);
    connected_ = std::move(connected);
}

// Goes through whatever is announced, then back to the last address that worked.
void StreamSupervisor::try_next_address(const std::atomic<bool> &stop) {
    if (!find_) {
        return;
    }
    const ServerAddress current{config_.host, config_.port};
    if (current == last_good_) {
        untried_ = find_(stop);
        std::erase(untried_, last_good_);
    }
    ServerAddress next = last_good_;
    if (!untried_.empty()) {
        next = untried_.back();
        untried_.pop_back();
        log_("trying the address announced at " + next.host + ":" + std::to_string(next.port));
    }
    config_.host = next.host;
    config_.port = next.port;
}

void StreamSupervisor::run_session(AudioSource &source, const std::atomic<bool> &stop) {
    const auto session = std::make_shared<StreamSession>(config_, log_);
    {
        const std::lock_guard lock(mutex_);
        current_ = session;
    }
    struct Finish {
        StreamSupervisor &self;
        ~Finish() {
            const std::lock_guard lock(self.mutex_);
            add(self.finished_, self.current_->stats());
            self.current_.reset();
        }
    } finish{*this};
    session->connect();
    {
        const std::lock_guard lock(mutex_);
        ++sessions_;
    }
    last_good_ = {config_.host, config_.port};
    if (connected_) {
        connected_(last_good_);
    }
    session->run(source, stop);
}

void StreamSupervisor::run(AudioSource &source, const std::atomic<bool> &stop) {
    std::mt19937 generator{std::random_device{}()};
    std::uniform_real_distribution<double> uniform(0.0, 1.0);
    ReconnectBackoff backoff;
    std::string last_problem;
    while (!stop) {
        const auto began = Clock::now();
        const uint64_t sessions_before = sessions();
        std::string problem;
        try {
            if (config_.host.empty()) {
                throw std::runtime_error("no server is known yet, so looking on the local network");
            }
            run_session(source, stop);
        } catch (const std::exception &error) {
            problem = error.what();
        }
        if (stop) {
            break;
        }
        if (sessions() != sessions_before) {
            last_problem.clear(); // It had connected, so this is a new failure.
            if (Clock::now() - began >= kStableSession) {
                backoff.reset();
            }
        }
        // An absent server gives the same error every time; say it once.
        if (problem != last_problem) {
            log_(problem + "; retrying until the server answers");
            last_problem = problem;
        }
        if (sessions() == sessions_before) {
            try_next_address(stop);
        }
        const auto resume = Clock::now() + backoff.next(uniform(generator));
        while (!stop && Clock::now() < resume) {
            std::this_thread::sleep_for(std::min<Clock::duration>(milliseconds(50), resume - Clock::now()));
        }
    }
}

StreamStats StreamSupervisor::stats() const {
    const std::lock_guard lock(mutex_);
    StreamStats total = finished_;
    if (current_) {
        add(total, current_->stats());
    }
    return total;
}

uint64_t StreamSupervisor::sessions() const {
    const std::lock_guard lock(mutex_);
    return sessions_;
}

}
