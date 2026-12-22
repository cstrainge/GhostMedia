#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace {
constexpr uint32_t kChannels = 2u;
constexpr uint64_t kPrimeWaitNs = uint64_t{GM_RECEIVER_PRIME_WAIT_MS} * 1000000u;

bool is_valid(const gm_jitter_buffer *buffer) {
    return buffer != nullptr && buffer->struct_size >= sizeof(gm_jitter_buffer) &&
           buffer->abi_version == GM_ABI_VERSION && buffer->samples != nullptr &&
           buffer->frames_per_packet != 0u &&
           buffer->frames_per_packet * kChannels <= GM_JITTER_BLOCK_SAMPLES &&
           buffer->capacity_packets != 0u && buffer->capacity_packets <= GM_JITTER_MAX_PACKETS &&
           buffer->head < buffer->capacity_packets;
}

size_t block_samples(const gm_jitter_buffer *buffer) {
    return size_t{buffer->frames_per_packet} * kChannels;
}

int16_t *slot_samples(gm_jitter_buffer *buffer, uint32_t slot) {
    return buffer->samples + size_t{slot} * block_samples(buffer);
}

void begin_priming(gm_jitter_buffer *buffer, uint64_t now_ns) {
    buffer->state = GM_JITTER_STATE_PRIMING;
    buffer->has_timeline = 0u;
    buffer->last_block_valid = 0u;
    buffer->head = 0u;
    buffer->concealed_run_frames = 0u;
    buffer->expected_timestamp = 0u;
    buffer->end_timestamp = 0u;
    buffer->prime_started_ns = now_ns;
    std::memset(buffer->occupied, 0, sizeof(buffer->occupied));
}

// Timestamps may start anywhere in u64, so all ordering uses wrapping differences.
uint32_t buffered_frames(const gm_jitter_buffer *buffer) {
    if (buffer->has_timeline == 0u) {
        return 0u;
    }
    const auto span = static_cast<int64_t>(buffer->end_timestamp - buffer->expected_timestamp);
    return span > 0 ? static_cast<uint32_t>(span) : 0u;
}

// Fades a mirror image of the last block, which joins it without a step.
void conceal(gm_jitter_buffer *buffer, int16_t *output) {
    const uint32_t frames = buffer->frames_per_packet;
    if (buffer->last_block_valid == 0u) {
        std::memset(output, 0, block_samples(buffer) * sizeof(int16_t));
        return;
    }
    for (uint32_t frame = 0u; frame < frames; ++frame) {
        const auto gain = static_cast<int32_t>(frames - 1u - frame);
        for (uint32_t channel = 0u; channel < kChannels; ++channel) {
            const int32_t sample =
                buffer->last_block[size_t{frames - 1u - frame} * kChannels + channel];
            output[size_t{frame} * kChannels + channel] =
                static_cast<int16_t>(sample * gain / static_cast<int32_t>(frames));
        }
    }
    buffer->last_block_valid = 0u;
}
}

gm_status gm_jitter_buffer_init(gm_jitter_buffer *buffer, const gm_audio_profile *profile,
                                uint32_t playout_target_ms, int16_t *samples, size_t sample_count) {
    if (buffer == nullptr || buffer->struct_size < sizeof(gm_jitter_buffer) || samples == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    gm_audio_timing_plan plan{};
    plan.struct_size = sizeof(plan);
    const gm_status status = gm_audio_calculate_timing_plan(profile, playout_target_ms, &plan);
    if (status != GM_OK) {
        return status;
    }
    if (profile->codec != GM_AUDIO_CODEC_PCM_S16LE) {
        return GM_BAD_MESSAGE;
    }
    if (sample_count < GM_JITTER_STORAGE_SAMPLES) {
        return GM_BUFFER_TOO_SMALL;
    }

    const size_t caller_size = buffer->struct_size;
    std::memset(buffer, 0, sizeof(gm_jitter_buffer));
    buffer->struct_size = caller_size;
    buffer->abi_version = GM_ABI_VERSION;
    buffer->state = GM_JITTER_STATE_IDLE;
    buffer->frames_per_packet = plan.frames_per_packet;
    buffer->capacity_packets = std::min<uint32_t>(plan.jitter_capacity_packets, GM_JITTER_MAX_PACKETS);
    buffer->target_frames = plan.playout_target_frames;
    buffer->lookbehind_frames = plan.lookbehind_frames;
    buffer->lookahead_frames = plan.lookahead_frames;
    buffer->samples = samples;
    return GM_OK;
}

gm_status gm_jitter_buffer_start(gm_jitter_buffer *buffer, uint64_t now_ns) {
    if (!is_valid(buffer)) {
        return GM_BAD_ARGUMENT;
    }
    begin_priming(buffer, now_ns);
    return GM_OK;
}

gm_status gm_jitter_buffer_stop(gm_jitter_buffer *buffer) {
    if (!is_valid(buffer)) {
        return GM_BAD_ARGUMENT;
    }
    begin_priming(buffer, 0u);
    buffer->state = GM_JITTER_STATE_IDLE;
    return GM_OK;
}

gm_status gm_jitter_buffer_insert(gm_jitter_buffer *buffer, uint64_t media_timestamp, gm_bytes payload,
                                  uint64_t now_ns, uint32_t *out_result) {
    if (!is_valid(buffer) || payload.data == nullptr || out_result == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    *out_result = GM_JITTER_INSERT_NONE;
    if (buffer->state == GM_JITTER_STATE_IDLE) {
        return GM_STATE_CONFLICT;
    }
    if (payload.size != block_samples(buffer) * sizeof(int16_t)) {
        return GM_BAD_MESSAGE;
    }

    const auto frames = static_cast<int64_t>(buffer->frames_per_packet);
    uint32_t result = GM_JITTER_INSERT_ACCEPTED;
    if (buffer->has_timeline != 0u) {
        const auto offset = static_cast<int64_t>(media_timestamp - buffer->expected_timestamp);
        if (offset % frames != 0) {
            return GM_BAD_MESSAGE;
        }
        if (offset < 0) {
            ++buffer->stats.late_packets;
            *out_result = GM_JITTER_INSERT_LATE;
            return GM_OK;
        }
        if (offset > static_cast<int64_t>(buffer->lookahead_frames)) {
            ++buffer->stats.early_packets;
            *out_result = GM_JITTER_INSERT_EARLY;
            return GM_OK;
        }
        const auto gap = static_cast<int64_t>(media_timestamp - buffer->end_timestamp);
        if (gap > static_cast<int64_t>(buffer->lookbehind_frames)) {
            begin_priming(buffer, now_ns);
            ++buffer->stats.reprimes;
            result = GM_JITTER_INSERT_DISCONTINUITY;
        }
    }
    if (buffer->has_timeline == 0u) {
        buffer->has_timeline = 1u;
        buffer->expected_timestamp = media_timestamp;
        buffer->end_timestamp = media_timestamp;
    }

    // The lookahead limit is shorter than the capacity, so the slot is always in range.
    const uint64_t packet_offset =
        (media_timestamp - buffer->expected_timestamp) / buffer->frames_per_packet;
    const auto slot =
        static_cast<uint32_t>((buffer->head + packet_offset) % buffer->capacity_packets);
    if (buffer->occupied[slot] != 0u) {
        ++buffer->stats.duplicate_packets;
        *out_result = GM_JITTER_INSERT_DUPLICATE;
        return GM_OK;
    }
    int16_t *destination = slot_samples(buffer, slot);
    for (size_t index = 0u; index < block_samples(buffer); ++index) {
        const auto word = static_cast<uint16_t>(
            static_cast<uint32_t>(payload.data[index * 2u]) |
            (static_cast<uint32_t>(payload.data[index * 2u + 1u]) << 8u));
        destination[index] = static_cast<int16_t>(word);
    }
    buffer->occupied[slot] = 1u;
    ++buffer->stats.accepted_packets;
    const uint64_t packet_end = media_timestamp + buffer->frames_per_packet;
    if (static_cast<int64_t>(packet_end - buffer->end_timestamp) > 0) {
        buffer->end_timestamp = packet_end;
    }
    *out_result = result;
    return GM_OK;
}

gm_status gm_jitter_buffer_pull(gm_jitter_buffer *buffer, uint64_t now_ns, int16_t *output,
                                size_t sample_count, gm_jitter_pull_info *out_info) {
    if (!is_valid(buffer) || output == nullptr || out_info == nullptr ||
        out_info->struct_size < sizeof(gm_jitter_pull_info)) {
        return GM_BAD_ARGUMENT;
    }
    if (sample_count < block_samples(buffer)) {
        return GM_BUFFER_TOO_SMALL;
    }
    const size_t caller_size = out_info->struct_size;
    std::memset(out_info, 0, sizeof(gm_jitter_pull_info));
    out_info->struct_size = caller_size;
    out_info->abi_version = GM_ABI_VERSION;
    out_info->kind = GM_JITTER_PULL_NONE;
    if (buffer->state == GM_JITTER_STATE_IDLE) {
        return GM_OK;
    }

    // A gap this long is a discontinuity; resuming on it also recovers when the
    // sender's timeline has moved outside the acceptance window.
    if (buffer->state == GM_JITTER_STATE_PLAYING &&
        buffer->concealed_run_frames >= buffer->lookbehind_frames) {
        begin_priming(buffer, now_ns);
        ++buffer->stats.reprimes;
        out_info->kind = GM_JITTER_PULL_REPRIMING;
        return GM_OK;
    }
    if (buffer->state == GM_JITTER_STATE_PRIMING) {
        if (buffered_frames(buffer) < buffer->target_frames) {
            if (now_ns >= buffer->prime_started_ns &&
                now_ns - buffer->prime_started_ns >= kPrimeWaitNs) {
                begin_priming(buffer, now_ns);
                ++buffer->stats.prime_timeouts;
                out_info->kind = GM_JITTER_PULL_PRIME_TIMEOUT;
            }
            return GM_OK;
        }
        buffer->state = GM_JITTER_STATE_PLAYING;
    }

    const size_t samples = block_samples(buffer);
    out_info->media_timestamp = buffer->expected_timestamp;
    if (buffer->occupied[buffer->head] != 0u) {
        std::memcpy(output, slot_samples(buffer, buffer->head), samples * sizeof(int16_t));
        std::memcpy(buffer->last_block, output, samples * sizeof(int16_t));
        buffer->last_block_valid = 1u;
        buffer->occupied[buffer->head] = 0u;
        buffer->concealed_run_frames = 0u;
        ++buffer->stats.played_packets;
        out_info->kind = GM_JITTER_PULL_AUDIO;
    } else {
        conceal(buffer, output);
        buffer->concealed_run_frames += buffer->frames_per_packet;
        ++buffer->stats.concealed_packets;
        out_info->kind = GM_JITTER_PULL_CONCEALED;
    }
    buffer->head = (buffer->head + 1u) % buffer->capacity_packets;
    buffer->expected_timestamp += buffer->frames_per_packet;
    // Without this, a gap measured from a stale end would grow while concealing.
    if (static_cast<int64_t>(buffer->end_timestamp - buffer->expected_timestamp) < 0) {
        buffer->end_timestamp = buffer->expected_timestamp;
    }
    out_info->frames = buffer->frames_per_packet;
    return GM_OK;
}

gm_status gm_jitter_buffer_get_metrics(const gm_jitter_buffer *buffer, gm_jitter_metrics *out_metrics) {
    if (!is_valid(buffer) || out_metrics == nullptr ||
        out_metrics->struct_size < sizeof(gm_jitter_metrics)) {
        return GM_BAD_ARGUMENT;
    }
    const size_t caller_size = out_metrics->struct_size;
    *out_metrics = buffer->stats;
    out_metrics->struct_size = caller_size;
    out_metrics->abi_version = GM_ABI_VERSION;
    out_metrics->state = buffer->state;
    out_metrics->target_frames = buffer->target_frames;
    out_metrics->buffered_frames = buffered_frames(buffer);
    return GM_OK;
}
