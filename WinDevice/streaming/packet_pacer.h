#pragma once

#include <chrono>

namespace ghostmedia::win {

// Waits for absolute deadlines on a high-resolution timer. Ordinary sleeps can be
// rounded up to the 15.6 ms system tick, which is too coarse for 5 ms packets.
class PacketPacer {
public:
    using Clock = std::chrono::steady_clock;

    PacketPacer();
    ~PacketPacer();
    PacketPacer(const PacketPacer &) = delete;
    PacketPacer &operator=(const PacketPacer &) = delete;

    void wait_until(Clock::time_point deadline);

private:
    void *timer_ = nullptr;
};

// Registers the calling thread with the multimedia scheduler while in scope.
class AudioThreadPriority {
public:
    AudioThreadPriority();
    ~AudioThreadPriority();
    AudioThreadPriority(const AudioThreadPriority &) = delete;
    AudioThreadPriority &operator=(const AudioThreadPriority &) = delete;

private:
    void *handle_ = nullptr;
};

}
