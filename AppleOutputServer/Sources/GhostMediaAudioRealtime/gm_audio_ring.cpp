#include "gm_audio_ring.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

namespace {

constexpr uint32_t kChannels = 2;
constexpr uint32_t kMaxLimitFrames = 1u << 20;

using Frame = std::atomic<uint64_t>;
static_assert(sizeof(uint64_t) == kChannels * sizeof(float));
static_assert(Frame::is_always_lock_free);

}  // namespace

// Positions are absolute frame counts that never wrap in practice. The producer may
// overwrite frames the consumer is copying, so every frame is one atomic word and
// `reserved` works as a sequence lock: it is raised before slots are overwritten,
// and the consumer checks it after copying.
struct gm_audio_ring {
    std::unique_ptr<Frame[]> frames;
    uint64_t capacity = 0;  // power of two, at least twice max_limit
    uint32_t max_limit = 0;

    alignas(128) std::atomic<uint64_t> reserved{0};
    std::atomic<uint64_t> written{0};
    std::atomic<uint64_t> flushed_to{0};
    std::atomic<uint32_t> limit{0};
    std::atomic<bool> active{false};

    alignas(128) std::atomic<uint64_t> read{0};
    std::atomic<uint64_t> callbacks{0};
    std::atomic<uint64_t> rendered{0};
    std::atomic<uint64_t> underflow_events{0};
    std::atomic<uint64_t> underflow_frames{0};
    std::atomic<uint64_t> overflow_frames{0};
};

gm_audio_ring *gm_audio_ring_create(uint32_t max_limit_frames) {
    if (max_limit_frames == 0 || max_limit_frames > kMaxLimitFrames) return nullptr;
    std::unique_ptr<gm_audio_ring> ring(new (std::nothrow) gm_audio_ring);
    if (!ring) return nullptr;
    uint64_t capacity = 1;
    while (capacity < uint64_t{max_limit_frames} * 2) capacity <<= 1;
    // Value-initialization touches every page here rather than in the callback.
    ring->frames.reset(new (std::nothrow) Frame[capacity]());
    if (!ring->frames) return nullptr;
    ring->capacity = capacity;
    ring->max_limit = max_limit_frames;
    ring->limit.store(max_limit_frames, std::memory_order_relaxed);
    return ring.release();
}

void gm_audio_ring_destroy(gm_audio_ring *ring) { delete ring; }

bool gm_audio_ring_set_limit(gm_audio_ring *ring, uint32_t limit_frames) {
    if (limit_frames == 0 || limit_frames > ring->max_limit) return false;
    ring->limit.store(limit_frames, std::memory_order_relaxed);
    return true;
}

bool gm_audio_ring_write(gm_audio_ring *ring, const float *interleaved, uint32_t frame_count) {
    if (frame_count > ring->limit.load(std::memory_order_relaxed)) return false;
    const uint64_t start = ring->written.load(std::memory_order_relaxed);
    ring->reserved.store(start + frame_count, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (uint32_t i = 0; i < frame_count; ++i) {
        uint64_t word;
        std::memcpy(&word, interleaved + size_t{i} * kChannels, sizeof word);
        ring->frames[(start + i) & (ring->capacity - 1)].store(word, std::memory_order_relaxed);
    }
    ring->written.store(start + frame_count, std::memory_order_release);
    return true;
}

void gm_audio_ring_set_active(gm_audio_ring *ring, bool active) {
    ring->active.store(active, std::memory_order_release);
}

void gm_audio_ring_flush(gm_audio_ring *ring) {
    ring->active.store(false, std::memory_order_release);
    ring->flushed_to.store(ring->written.load(std::memory_order_relaxed), std::memory_order_release);
}

uint32_t gm_audio_ring_buffered_frames(const gm_audio_ring *ring) {
    const uint64_t start = std::max(ring->read.load(std::memory_order_acquire),
                                    ring->flushed_to.load(std::memory_order_acquire));
    const uint64_t end = ring->written.load(std::memory_order_acquire);
    const uint64_t limit = ring->limit.load(std::memory_order_relaxed);
    return end <= start ? 0 : static_cast<uint32_t>(std::min(end - start, limit));
}

void gm_audio_ring_get_stats(const gm_audio_ring *ring, gm_audio_ring_stats *out_stats) {
    out_stats->callbacks = ring->callbacks.load(std::memory_order_relaxed);
    out_stats->rendered_frames = ring->rendered.load(std::memory_order_relaxed);
    out_stats->underflow_events = ring->underflow_events.load(std::memory_order_relaxed);
    out_stats->underflow_frames = ring->underflow_frames.load(std::memory_order_relaxed);
    out_stats->overflow_frames = ring->overflow_frames.load(std::memory_order_relaxed);
}

uint32_t gm_audio_ring_read(gm_audio_ring *ring, float *interleaved, uint32_t frame_count) {
    ring->callbacks.fetch_add(1, std::memory_order_relaxed);
    const size_t frame_bytes = kChannels * sizeof(float);
    if (!ring->active.load(std::memory_order_acquire)) {
        std::memset(interleaved, 0, frame_count * frame_bytes);
        return 0;
    }

    uint64_t position = std::max(ring->read.load(std::memory_order_relaxed),
                                 ring->flushed_to.load(std::memory_order_acquire));
    const uint64_t end = ring->written.load(std::memory_order_acquire);
    const uint64_t limit = ring->limit.load(std::memory_order_relaxed);
    if (end - position > limit) {
        ring->overflow_frames.fetch_add(end - position - limit, std::memory_order_relaxed);
        position = end - limit;
    }

    const auto count = static_cast<uint32_t>(std::min<uint64_t>(end - position, frame_count));
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t word =
            ring->frames[(position + i) & (ring->capacity - 1)].load(std::memory_order_relaxed);
        std::memcpy(interleaved + size_t{i} * kChannels, &word, sizeof word);
    }

    // Frames the producer lapped during the copy hold newer audio; silence them.
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t reserved = ring->reserved.load(std::memory_order_relaxed);
    uint32_t lapped = 0;
    if (reserved > position + ring->capacity) {
        lapped = static_cast<uint32_t>(
            std::min<uint64_t>(reserved - position - ring->capacity, count));
        std::memset(interleaved, 0, lapped * frame_bytes);
        ring->overflow_frames.fetch_add(lapped, std::memory_order_relaxed);
    }

    if (count < frame_count) {
        std::memset(interleaved + size_t{count} * kChannels, 0, (frame_count - count) * frame_bytes);
        // A flush that landed during this call is not an underflow.
        if (ring->active.load(std::memory_order_acquire)) {
            ring->underflow_events.fetch_add(1, std::memory_order_relaxed);
            ring->underflow_frames.fetch_add(frame_count - count, std::memory_order_relaxed);
        }
    }
    ring->rendered.fetch_add(count - lapped, std::memory_order_relaxed);
    ring->read.store(position + count, std::memory_order_release);
    return count - lapped;
}

OSStatus gm_audio_ring_render(void *ref_con, AudioUnitRenderActionFlags *flags,
                              const AudioTimeStamp *, UInt32, UInt32 frame_count,
                              AudioBufferList *data) {
    if (data == nullptr || data->mNumberBuffers != 1 || data->mBuffers[0].mData == nullptr ||
        data->mBuffers[0].mDataByteSize < uint64_t{frame_count} * kChannels * sizeof(float)) {
        return kAudio_ParamError;
    }
    const uint32_t rendered = gm_audio_ring_read(
        static_cast<gm_audio_ring *>(ref_con), static_cast<float *>(data->mBuffers[0].mData),
        frame_count);
    if (rendered == 0 && flags != nullptr) *flags |= kAudioUnitRenderAction_OutputIsSilence;
    return noErr;
}
