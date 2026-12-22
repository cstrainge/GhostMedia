#pragma once

#include <ghostmedia/gm_core.h>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace ghostmedia::win {

struct MicrophoneStats {
    uint64_t received = 0u;    // Packets for the current recordings.
    uint64_t stale = 0u;       // Packets from before a recording, or that came too late.
    uint64_t early = 0u;       // Packets dropped because the buffer was already full.
    uint64_t concealed = 0u;   // Packets that never came in time.
    uint64_t corrections = 0u; // Frames added or removed to follow the Mac's clock.
    uint32_t buffered_frames = 0u;
};

// Turns microphone packets from the network into a steady flow at this PC's clock. It
// has no threads and takes the time as an argument; calls must be serialized.
class MicrophonePlayout {
public:
    explicit MicrophonePlayout(uint32_t target_ms);
    MicrophonePlayout(const MicrophonePlayout &) = delete;
    MicrophonePlayout &operator=(const MicrophonePlayout &) = delete;

    // Starts a recording whose audio begins at first_timestamp. Earlier packets are dropped.
    void begin(uint64_t first_timestamp, uint64_t now_ns);
    void end();

    // payload is one authenticated packet of 240 mono frames.
    void insert(uint64_t timestamp, std::span<const uint8_t> payload, uint64_t now_ns);

    // Returns the audio to add to a device that still has queued_frames to play; often
    // empty. Call it about every 5 ms while recording.
    std::span<const int16_t> pull(uint32_t queued_frames, uint64_t now_ns);

    MicrophoneStats stats() const;

private:
    static constexpr uint32_t kBlockFrames = 240u;

    uint32_t buffered() const;
    void append_block(const int16_t *stereo);

    uint32_t target_frames_;
    gm_jitter_buffer buffer_{};
    std::vector<int16_t> storage_;
    std::array<int16_t, GM_JITTER_BLOCK_SAMPLES> block_{};
    std::vector<int16_t> output_;
    bool active_ = false;
    uint64_t first_timestamp_ = 0u;
    int16_t last_sample_ = 0;
    double average_level_ = 0.0;
    uint32_t blocks_since_correction_ = 0u;
    MicrophoneStats stats_;
};

}
