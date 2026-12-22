#pragma once

// Arithmetic for the endpoints' clocks. It has no kernel dependencies, so
// user-mode tests can check it.
namespace ghostmedia::driver {

inline constexpr unsigned long kSampleRate = 48'000u;
inline constexpr unsigned long kSpeakerChannels = 2u;
inline constexpr unsigned long kMicrophoneChannels = 1u;
inline constexpr unsigned long kBitsPerSample = 16u;
inline constexpr unsigned long kBytesPerSample = kBitsPerSample / 8u;

// Counts frames from the total running time, so rounding never accumulates.
class RenderClock {
public:
    // frequency is in ticks per second and must not be zero.
    void reset(unsigned long long frequency) {
        frequency_ = frequency;
        elapsed_ = 0u;
        started_ = 0u;
        running_ = false;
    }

    void start(unsigned long long now) {
        if (!running_) {
            started_ = now;
            running_ = true;
        }
    }

    void pause(unsigned long long now) {
        elapsed_ = ticks(now);
        running_ = false;
    }

    bool running() const { return running_; }

    unsigned long long frames(unsigned long long now) const {
        const unsigned long long total = ticks(now);
        // Split so the multiplication cannot overflow, however long it runs.
        return total / frequency_ * kSampleRate + total % frequency_ * kSampleRate / frequency_;
    }

private:
    unsigned long long ticks(unsigned long long now) const {
        return running_ && now > started_ ? elapsed_ + (now - started_) : elapsed_;
    }

    unsigned long long frequency_ = 1u;
    unsigned long long elapsed_ = 0u;
    unsigned long long started_ = 0u;
    bool running_ = false;
};

// Rounds a requested buffer down so every notification period is whole frames.
// Returns zero if the request cannot be met.
inline unsigned long usable_buffer_bytes(unsigned long requested, unsigned long notifications,
                                         unsigned long bytes_per_frame) {
    const unsigned long max_bytes = 2u * kSampleRate * bytes_per_frame; // 2 s
    if (notifications == 0u || notifications > 16u) {
        return 0u;
    }
    const unsigned long limited = requested > max_bytes ? max_bytes : requested;
    return limited - limited % (notifications * bytes_per_frame);
}

}
