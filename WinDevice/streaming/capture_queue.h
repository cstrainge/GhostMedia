#pragma once

#include "audio_source.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace ghostmedia::win {

struct CaptureStats {
    uint64_t frames_captured = 0u;
    uint64_t frames_with_sound = 0u; // Captured frames that were not digital silence.
    uint64_t frames_queued = 0u;
    uint64_t frames_dropped = 0u;   // Discarded because the reader fell behind.
    uint64_t gaps = 0u;             // Times playing audio ran out.
    uint64_t silent_packets = 0u;   // Sent while no captured audio was available.
    uint64_t adjusted_packets = 0u; // Stretched or squeezed by one frame for drift.
};

// Joins a capture device, which delivers bursts on its own clock, to the 5 ms
// sender clock. It holds a small cushion and corrects slow drift by one frame
// at a time, so neither clock's error builds up into a gap or added latency.
class CaptureQueue {
public:
    // 20 ms on average before each packet is taken. Deliveries come in 10 ms
    // bursts, so this still covers one that arrives a further 10 ms late.
    static constexpr size_t kTargetFrames = 960u;
    // Playback starts just after a burst, half a burst above the average.
    static constexpr size_t kStartFrames = kTargetFrames + 120u;
    static constexpr size_t kFreshnessFrames = 2400u; // 50 ms, as for the driver bridge

    CaptureQueue();

    // Interleaved stereo float frames at 48 kHz. Null samples mean silence.
    void push(const float *samples, size_t frames);
    // Always fills the packet, with silence if captured audio is not ready.
    void pop(PcmPacket &packet);
    void clear();
    CaptureStats stats() const;

private:
    float at(size_t frame, size_t channel) const;
    void discard(size_t frames);
    void start_at_target();

    mutable std::mutex mutex_;
    std::vector<float> ring_;
    size_t head_ = 0u;
    size_t size_ = 0u;
    bool primed_ = false;
    double average_fill_ = 0.0;
    uint32_t packets_since_adjustment_ = 0u;
    CaptureStats stats_;
};

// The same sound for several readers, each at its own pace.
class CaptureTaps {
public:
    // Lasts until its reader lets it go.
    std::shared_ptr<CaptureQueue> add();
    void push(const float *samples, size_t frames);
    void clear();
    // What readers lost so far because they fell behind.
    uint64_t frames_dropped();

private:
    struct Tap {
        std::weak_ptr<CaptureQueue> queue;
        uint64_t counted = 0u;
    };

    std::mutex mutex_;
    std::vector<Tap> taps_;
    uint64_t dropped_ = 0u;
};

// Float to signed 16-bit conversion exactly as docs/05 defines it.
int16_t to_s16(float sample);

}
