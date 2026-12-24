#include "capture_queue.h"

#include <algorithm>
#include <cmath>

namespace ghostmedia::win {
namespace {
constexpr size_t kCapacityFrames = 4800u; // 100 ms
constexpr double kDriftToleranceFrames = 48.0;
// At most one frame per 20 ms: a pitch change of about 0.1%, too small to hear.
constexpr uint32_t kPacketsPerAdjustment = 4u;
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
        bool sound = false;
        for (size_t channel = 0u; channel < kChannels; ++channel) {
            const float sample = samples == nullptr ? 0.0f : samples[frame * kChannels + channel];
            ring_[slot * kChannels + channel] = sample;
            sound = sound || sample != 0.0f;
        }
        stats_.frames_with_sound += sound ? 1u : 0u;
    }
    size_ += frames;
}

void CaptureQueue::pop(PcmPacket &packet) {
    const std::lock_guard lock(mutex_);
    if (size_ > kFreshnessFrames) {
        start_at_target();
    }
    if (!primed_ && size_ >= kStartFrames) {
        start_at_target();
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
    const double error = average_fill_ - static_cast<double>(kTargetFrames);
    if (++packets_since_adjustment_ >= kPacketsPerAdjustment && std::abs(error) > kDriftToleranceFrames) {
        consumed = error > 0.0 ? consumed + 1u : consumed - 1u;
        packets_since_adjustment_ = 0u;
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
    CaptureStats current = stats_;
    current.frames_queued = size_;
    return current;
}

float CaptureQueue::at(size_t frame, size_t channel) const {
    return ring_[((head_ + frame) % kCapacityFrames) * kChannels + channel];
}

void CaptureQueue::start_at_target() {
    const size_t excess = size_ - kStartFrames;
    discard(excess);
    stats_.frames_dropped += excess;
    average_fill_ = static_cast<double>(kTargetFrames);
    primed_ = true;
}

void CaptureQueue::discard(size_t frames) {
    head_ = (head_ + frames) % kCapacityFrames;
    size_ -= frames;
}

std::shared_ptr<CaptureQueue> CaptureTaps::add() {
    auto queue = std::make_shared<CaptureQueue>();
    const std::lock_guard lock(mutex_);
    std::erase_if(taps_, [](const Tap &each) { return each.queue.expired(); });
    taps_.push_back({queue});
    return queue;
}

void CaptureTaps::push(const float *samples, size_t frames) {
    const std::lock_guard lock(mutex_);
    for (const Tap &each : taps_) {
        if (const auto queue = each.queue.lock()) {
            queue->push(samples, frames);
        }
    }
}

void CaptureTaps::clear() {
    const std::lock_guard lock(mutex_);
    for (const Tap &each : taps_) {
        if (const auto queue = each.queue.lock()) {
            queue->clear();
        }
    }
}

uint64_t CaptureTaps::frames_dropped() {
    const std::lock_guard lock(mutex_);
    for (Tap &each : taps_) {
        if (const auto queue = each.queue.lock()) {
            const uint64_t now = queue->stats().frames_dropped;
            dropped_ += now - each.counted;
            each.counted = now;
        }
    }
    return dropped_;
}

}
