#pragma once

#include <cstdint>
#include <span>

namespace ghostmedia::win {

struct MicrophoneState {
    bool recording = false;       // Whether any app is recording from the microphone.
    uint32_t recordings = 0u;     // Changes whenever a recording starts.
    uint32_t queued_frames = 0u;  // Audio supplied but not recorded yet.
    uint64_t recorded_frames = 0u;
    uint64_t silent_frames = 0u;   // Recorded as silence because nothing was queued.
    uint64_t dropped_frames = 0u;  // Supplied faster than they were recorded.
};

// Supplies audio to "Microphone (GhostMedia)" in the installed driver. Throws
// std::system_error if the driver is missing or stops answering.
class MicrophoneDevice {
public:
    static constexpr uint32_t kMaxFrames = 4'800u;

    MicrophoneDevice();
    ~MicrophoneDevice();
    MicrophoneDevice(const MicrophoneDevice &) = delete;
    MicrophoneDevice &operator=(const MicrophoneDevice &) = delete;

    MicrophoneState state() const;

    // Queues at most kMaxFrames of 48 kHz mono audio. Discarded while nothing records.
    void write(std::span<const int16_t> samples) const;

private:
    void *handle_;
};

}
