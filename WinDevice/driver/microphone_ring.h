#pragma once

// The short queue between the program that supplies microphone audio and the recording
// endpoint. It has no kernel dependencies, so user-mode tests can check it. The caller
// provides locking.
namespace ghostmedia::driver {

class MicrophoneRing {
public:
    static constexpr unsigned long kCapacity = 4'800u; // Mono frames: 100 ms.

    void clear() {
        first_ = 0u;
        count_ = 0u;
    }

    unsigned long queued() const { return count_; }

    // Keeps the newest audio. Returns how many older frames were dropped to fit it.
    unsigned long write(const short *samples, unsigned long frames) {
        unsigned long dropped = 0u;
        if (frames > kCapacity) {
            dropped = frames - kCapacity;
            samples += dropped;
            frames = kCapacity;
        }
        if (count_ + frames > kCapacity) {
            const unsigned long excess = count_ + frames - kCapacity;
            first_ = (first_ + excess) % kCapacity;
            count_ -= excess;
            dropped += excess;
        }
        for (unsigned long index = 0u; index < frames; ++index) {
            samples_[(first_ + count_ + index) % kCapacity] = samples[index];
        }
        count_ += frames;
        return dropped;
    }

    // Fills the whole output, with silence after the queued audio. Returns how many
    // frames of silence that took.
    unsigned long read(short *samples, unsigned long frames) {
        const unsigned long available = frames < count_ ? frames : count_;
        for (unsigned long index = 0u; index < available; ++index) {
            samples[index] = samples_[(first_ + index) % kCapacity];
        }
        for (unsigned long index = available; index < frames; ++index) {
            samples[index] = 0;
        }
        first_ = (first_ + available) % kCapacity;
        count_ -= available;
        return frames - available;
    }

private:
    short samples_[kCapacity] = {};
    unsigned long first_ = 0u;
    unsigned long count_ = 0u;
};

}
