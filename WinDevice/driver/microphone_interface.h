#pragma once

// How a program supplies audio to "Microphone (GhostMedia)": two properties on the
// driver's WaveMicrophone filter, used through IOCTL_KS_PROPERTY. Include a header that
// defines GUID first.

// {5B0C6C0E-6B0B-4C3E-9B53-0C1B7E0F4A21}
inline constexpr GUID kGhostMediaMicrophoneProperties = {
    0x5b0c6c0e, 0x6b0b, 0x4c3e, {0x9b, 0x53, 0x0c, 0x1b, 0x7e, 0x0f, 0x4a, 0x21}};

enum GhostMediaMicrophoneProperty : unsigned long {
    kGhostMediaMicrophoneStatus = 0u, // Get: a GhostMediaMicrophoneState.
    kGhostMediaMicrophoneAudio = 1u,  // Set: 48 kHz mono 16-bit samples, at most 100 ms.
};

struct GhostMediaMicrophoneState {
    unsigned long version;       // kGhostMediaMicrophoneVersion.
    unsigned long recording;     // 1 while an app records. Audio sent at other times is discarded.
    unsigned long recordings;    // Changes whenever a recording starts.
    unsigned long queued_frames; // Audio waiting to be recorded.
    // Totals since the driver started.
    unsigned long long recorded_frames;
    unsigned long long silent_frames;  // Recorded as silence because nothing was queued.
    unsigned long long dropped_frames; // Arrived faster than they were recorded.
};

inline constexpr unsigned long kGhostMediaMicrophoneVersion = 1u;
