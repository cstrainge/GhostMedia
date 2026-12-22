#include "capture_queue.h"

#include <algorithm>
#include <cmath>

namespace ghostmedia::win {
namespace {
constexpr size_t kCapacityFrames = 4800u; // 100 ms
constexpr double kDriftToleranceFrames = 120.0;
constexpr double kAverageWeight = 1.0 / 400.0; // About 2 s of 5 ms packets.
}

int16_t to_s16(float sample) {
    if (std::isnan(sample)) {
        return 0;
    }
    const double clamped = std::clamp(static_cast<double>(sample), -1.0, 1.0);
    // std::round takes ties away from zero.
    return static_cast<int16_t>(std::round(clamped * (clamped >= 0.0 ? 32767.0 : 32768.0)));
}

CaptureQueue::CaptureQueue() : ring_(kCapacityFrames * kChannels) {}

void CaptureQueue::push(const float *samples, size_t frames) {
    const std::lock_guard lock(mutex_);
    stats_.frames_captured += frames;
    if (frames > kCapacityFrames) {
        const size_t excess = frames - kCapacityFrames;
        samples = samples == nullptr ? nullptr : samples + excess * kChannels;
        frames = kCapacityFrames;
        stats_.frames_dropped += excess;
    }
    if (size_ + frames > kCapacityFrames) {
        const size_t excess = size_ + frames - kCapacityFrames;
        discard(excess);
        stats_.frames_dropped += excess;
    }
    for (size_t frame = 0u; frame < frames; ++frame) {
        const size_t slot = (head_ + size_ + frame) % kCapacityFrames;
        for (size_t channel = 0u; channel < kChannels; ++channel) {
            ring_[slot * kChannels + channel] =
                samples == nullptr ? 0.0f : samples[frame * kChannels + channel];
        }
    }
    size_ += frames;
}

void CaptureQueue::pop(PcmPacket &packet) {
    const std::lock_guard lock(mutex_);
    if (size_ > kFreshnessFrames) {
        const size_t stale = size_ - kTargetFrames;
        discard(stale);
        stats_.frames_dropped += stale;
        average_fill_ = static_cast<double>(size_);
    }
    if (!primed_ && size_ >= kTargetFrames) {
        primed_ = true;
        average_fill_ = static_cast<double>(size_);
    }
    // One spare frame leaves room to squeeze 241 frames into a packet.
    if (!primed_ || size_ < kFramesPerPacket + 1u) {
        packet.fill(0);
        if (primed_) {
            // Play the tail now; left queued, it would sound when audio next starts.
            for (size_t frame = 0u; frame < std::min(size_, kFramesPerPacket); ++frame) {
                for (size_t channel = 0u; channel < kChannels; ++channel) {
                    packet[frame * kChannels + channel] = to_s16(at(frame, channel));
                }
            }
            discard(size_);
            primed_ = false;
            ++stats_.gaps;
        }
        ++stats_.silent_packets;
        return;
    }

    average_fill_ += (static_cast<double>(size_) - average_fill_) * kAverageWeight;
    size_t consumed = kFramesPerPacket;
    if (average_fill_ > static_cast<double>(kTargetFrames) + kDriftToleranceFrames) {
        ++consumed;
    } else if (average_fill_ < static_cast<double>(kTargetFrames) - kDriftToleranceFrames) {
        --consumed;
    }
    if (consumed != kFramesPerPacket) {
        ++stats_.adjusted_packets;
    }
    const double step = static_cast<double>(consumed) / static_cast<double>(kFramesPerPacket);
    for (size_t frame = 0u; frame < kFramesPerPacket; ++frame) {
        const double position = static_cast<double>(frame) * step;
        const auto whole = static_cast<size_t>(position);
        const auto fraction = static_cast<float>(position - static_cast<double>(whole));
        for (size_t channel = 0u; channel < kChannels; ++channel) {
            const float first = at(whole, channel);
            const float value =
                fraction == 0.0f ? first : first + (at(whole + 1u, channel) - first) * fraction;
            packet[frame * kChannels + channel] = to_s16(value);
        }
    }
    discard(consumed);
}

void CaptureQueue::clear() {
    const std::lock_guard lock(mutex_);
    head_ = 0u;
    size_ = 0u;
    primed_ = false;
}

CaptureStats CaptureQueue::stats() const {
    const std::lock_guard lock(mutex_);
    return stats_;
}

float CaptureQueue::at(size_t frame, size_t channel) const {
    return ring_[((head_ + frame) % kCapacityFrames) * kChannels + channel];
}

void CaptureQueue::discard(size_t frames) {
    head_ = (head_ + frames) % kCapacityFrames;
    size_ -= frames;
}

}
