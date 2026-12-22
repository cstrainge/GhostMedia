#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ghostmedia::win {

inline constexpr size_t kFramesPerPacket = 240u;
inline constexpr size_t kChannels = 2u;

// One 5 ms packet of interleaved 48 kHz stereo samples.
using PcmPacket = std::array<int16_t, kFramesPerPacket * kChannels>;

class AudioSource {
public:
    virtual ~AudioSource() = default;

    // Called on the sender thread, once per packet interval. first_frame is the
    // packet's position on the sender timeline and skips ahead over dropped audio.
    virtual void render(uint64_t first_frame, PcmPacket &packet) = 0;
};

class ToneSource final : public AudioSource {
public:
    void render(uint64_t first_frame, PcmPacket &packet) override;
};

}
