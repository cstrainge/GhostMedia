#include "audio_source.h"

#include <ghostmedia/gm_core.h>

#include <cmath>

namespace ghostmedia::win {

void ToneSource::render(uint64_t first_frame, PcmPacket &packet) {
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr double kFrequencyHz = 440.0;
    constexpr double kAmplitude = 6000.0;
    for (size_t frame = 0u; frame < kFramesPerPacket; ++frame) {
        // The tone has a whole number of cycles per second, so reducing the
        // position modulo one second keeps full precision on long runs.
        const auto position = static_cast<double>((first_frame + frame) % GM_AUDIO_SAMPLE_RATE_HZ);
        const auto sample = static_cast<int16_t>(
            std::sin(position * kFrequencyHz * kTwoPi / GM_AUDIO_SAMPLE_RATE_HZ) * kAmplitude);
        packet[frame * kChannels] = sample;
        packet[frame * kChannels + 1u] = sample;
    }
}

}
