#include "microphone_feeder.h"

#include "packet_pacer.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <utility>

namespace ghostmedia::win {
namespace {

using Clock = PacketPacer::Clock;
using std::chrono::milliseconds;

uint64_t now_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

}

MicrophoneFeeder::MicrophoneFeeder(Open open, uint32_t target_ms, Log log)
    : open_(std::move(open)), log_(std::move(log)), playout_(target_ms), thread_([this] { run(); }) {}

MicrophoneFeeder::~MicrophoneFeeder() {
    closing_ = true;
    thread_.join();
}

void MicrophoneFeeder::begin(uint64_t first_timestamp) {
    const std::lock_guard lock(mutex_);
    playout_.begin(first_timestamp, now_ns());
    began_ = Clock::now();
    awaiting_first_ = true;
}

void MicrophoneFeeder::end() {
    const std::lock_guard lock(mutex_);
    playout_.end();
}

void MicrophoneFeeder::packet(uint64_t timestamp, std::span<const uint8_t> payload) {
    const std::lock_guard lock(mutex_);
    const uint64_t received = playout_.stats().received;
    playout_.insert(timestamp, payload, now_ns());
    if (awaiting_first_ && playout_.stats().received != received) {
        awaiting_first_ = false;
        log_("first microphone packet after " +
             std::to_string(std::chrono::duration_cast<milliseconds>(Clock::now() - began_).count()) + " ms");
    }
}

MicrophoneStats MicrophoneFeeder::stats() const {
    const std::lock_guard lock(mutex_);
    return playout_.stats();
}

void MicrophoneFeeder::run() {
    std::string last_problem;
    for (uint64_t generation = 1u; !closing_; ++generation) {
        std::string problem;
        try {
            const std::unique_ptr<MicrophoneOutput> output = open_();
            log_("GhostMedia microphone ready");
            last_problem.clear();
            feed(*output, generation);
        } catch (const std::exception &error) {
            problem = error.what();
        }
        recording_ = 0u;
        if (!problem.empty() && problem != last_problem) {
            log_("microphone unavailable: " + problem);
            last_problem = problem;
        }
        for (int step = 0; step < 20 && !closing_; ++step) {
            std::this_thread::sleep_for(milliseconds(50));
        }
    }
}

void MicrophoneFeeder::feed(const MicrophoneOutput &output, uint64_t generation) {
    const AudioThreadPriority priority;
    PacketPacer pacer;
    auto due = Clock::now();
    while (!closing_) {
        const MicrophoneState state = output.state();
        // The driver's count restarts when it is reloaded; the generation keeps IDs distinct.
        recording_ = state.recording ? generation << 32u | (uint64_t{state.recordings} + 1u) : 0u;
        if (state.recording) {
            const std::lock_guard lock(mutex_);
            const std::span<const int16_t> audio = playout_.pull(state.queued_frames, now_ns());
            if (!audio.empty()) {
                output.write(audio);
                int peak = peak_;
                for (const int16_t sample : audio) {
                    peak = (std::max)(peak, std::abs(int{sample}));
                }
                peak_ = peak;
            }
        }
        // Skips missed turns instead of catching up in a burst.
        due = (std::max)(due + milliseconds(5), Clock::now());
        pacer.wait_until(due);
    }
}

}
