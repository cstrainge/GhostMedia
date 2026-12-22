#include "microphone_playout.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ghostmedia::win {
namespace {

// Enough for the feeding thread to be a little late.
constexpr uint32_t kDeviceFrames = 720u; // 15 ms

// One frame per four blocks is 0.1 %: inaudible, and far more than two clocks drift apart.
constexpr uint32_t kBlocksPerCorrection = 4u;
constexpr double kAveraging = 1.0 / 400.0; // About two seconds of 5 ms steps.
constexpr double kTolerance = 144.0;       // 3 ms
constexpr double kLargeError = 960.0;      // 20 ms. Then corrects every block, 0.4 %.

}

MicrophonePlayout::MicrophonePlayout(uint32_t target_ms)
    : target_frames_(target_ms * 48u), storage_(GM_JITTER_STORAGE_SAMPLES) {
    // The shared buffer is stereo, so each mono sample is stored in both channels.
    gm_audio_profile profile{};
    profile.struct_size = sizeof(profile);
    profile.abi_version = GM_ABI_VERSION;
    profile.codec = GM_AUDIO_CODEC_PCM_S16LE;
    profile.sample_rate_hz = GM_AUDIO_SAMPLE_RATE_HZ;
    profile.channels = 2u;
    profile.channel_layout = GM_CHANNEL_LAYOUT_STEREO;
    profile.frames_per_packet = kBlockFrames;
    buffer_.struct_size = sizeof(buffer_);
    if (gm_jitter_buffer_init(&buffer_, &profile, target_ms, storage_.data(), storage_.size()) != GM_OK) {
        throw std::invalid_argument("invalid microphone buffer length");
    }
}

void MicrophonePlayout::begin(uint64_t first_timestamp, uint64_t now_ns) {
    (void)gm_jitter_buffer_start(&buffer_, now_ns);
    active_ = true;
    first_timestamp_ = first_timestamp;
    last_sample_ = 0;
    average_level_ = target_frames_;
    blocks_since_correction_ = 0u;
}

void MicrophonePlayout::end() {
    (void)gm_jitter_buffer_stop(&buffer_);
    active_ = false;
}

void MicrophonePlayout::insert(uint64_t timestamp, std::span<const uint8_t> payload, uint64_t now_ns) {
    if (payload.size() != GM_MICROPHONE_PAYLOAD_BYTES) {
        return;
    }
    if (!active_ || timestamp < first_timestamp_) {
        ++stats_.stale;
        return;
    }
    std::array<uint8_t, GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES> stereo;
    for (size_t frame = 0u; frame < kBlockFrames; ++frame) {
        stereo[4u * frame] = stereo[4u * frame + 2u] = payload[2u * frame];
        stereo[4u * frame + 1u] = stereo[4u * frame + 3u] = payload[2u * frame + 1u];
    }
    uint32_t result = 0u;
    if (gm_jitter_buffer_insert(&buffer_, timestamp, gm_bytes{stereo.data(), stereo.size()}, now_ns, &result) != GM_OK) {
        return;
    }
    if (result == GM_JITTER_INSERT_LATE) {
        ++stats_.stale;
    } else if (result == GM_JITTER_INSERT_EARLY) {
        ++stats_.early;
    } else if (result == GM_JITTER_INSERT_ACCEPTED || result == GM_JITTER_INSERT_DISCONTINUITY) {
        ++stats_.received;
    }
}

uint32_t MicrophonePlayout::buffered() const {
    gm_jitter_metrics metrics{};
    metrics.struct_size = sizeof(metrics);
    return gm_jitter_buffer_get_metrics(&buffer_, &metrics) == GM_OK ? metrics.buffered_frames : 0u;
}

// Adds one block, stretched or squeezed by one frame when the level needs it.
void MicrophonePlayout::append_block(const int16_t *stereo) {
    uint32_t frames = kBlockFrames;
    const double error = std::abs(average_level_ - target_frames_);
    if (++blocks_since_correction_ >= kBlocksPerCorrection ? error > kTolerance : error > kLargeError) {
        frames = average_level_ > target_frames_ ? kBlockFrames - 1u : kBlockFrames + 1u;
        blocks_since_correction_ = 0u;
        ++stats_.corrections;
    }
    // Interpolates between the previous block's last sample and this block's, so blocks
    // join smoothly. Without a correction the samples are unchanged.
    for (uint32_t frame = 1u; frame <= frames; ++frame) {
        const uint32_t position = frame * kBlockFrames;
        const uint32_t whole = position / frames;
        const auto part = static_cast<int32_t>(position % frames);
        const int32_t before = whole == 0u ? last_sample_ : stereo[2u * (whole - 1u)];
        const int32_t after = whole == kBlockFrames ? before : stereo[2u * whole];
        output_.push_back(static_cast<int16_t>(before + (after - before) * part / static_cast<int32_t>(frames)));
    }
    last_sample_ = stereo[2u * (kBlockFrames - 1u)];
}

std::span<const int16_t> MicrophonePlayout::pull(uint32_t queued_frames, uint64_t now_ns) {
    output_.clear();
    if (!active_) {
        return output_;
    }
    while (queued_frames + output_.size() < kDeviceFrames) {
        gm_jitter_pull_info info{};
        info.struct_size = sizeof(info);
        if (gm_jitter_buffer_pull(&buffer_, now_ns, block_.data(), block_.size(), &info) != GM_OK || info.frames == 0u) {
            // Waiting for enough audio. The device plays silence, so begin again from there.
            last_sample_ = 0;
            average_level_ = target_frames_;
            return output_;
        }
        if (info.kind == GM_JITTER_PULL_CONCEALED) {
            ++stats_.concealed;
        }
        append_block(block_.data());
    }
    const double level = static_cast<double>(buffered() + queued_frames + output_.size());
    average_level_ += (level - average_level_) * kAveraging;
    return output_;
}

MicrophoneStats MicrophonePlayout::stats() const {
    MicrophoneStats stats = stats_;
    stats.buffered_frames = buffered();
    return stats;
}

}
