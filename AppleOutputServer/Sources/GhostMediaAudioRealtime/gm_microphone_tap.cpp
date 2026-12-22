#include "gm_microphone_tap.h"

#include <atomic>
#include <cstring>
#include <new>

namespace {
constexpr UInt32 kMaximumFrames = 8192u;
}

struct gm_microphone_tap {
    AudioUnit unit;
    gm_audio_ring *ring;
    std::atomic<uint64_t> lost_frames{0u};
    float mono[kMaximumFrames];
    float stereo[size_t{kMaximumFrames} * 2u];
};

gm_microphone_tap *gm_microphone_tap_create(AudioUnit unit, gm_audio_ring *ring) {
    auto *tap = new (std::nothrow) gm_microphone_tap{};
    if (tap != nullptr) {
        tap->unit = unit;
        tap->ring = ring;
    }
    return tap;
}

void gm_microphone_tap_destroy(gm_microphone_tap *tap) { delete tap; }

uint64_t gm_microphone_tap_lost_frames(const gm_microphone_tap *tap) {
    return tap->lost_frames.load(std::memory_order_relaxed);
}

OSStatus gm_microphone_tap_input(void *ref_con, AudioUnitRenderActionFlags *flags,
                                 const AudioTimeStamp *timestamp, UInt32 bus,
                                 UInt32 frame_count, AudioBufferList *) {
    auto *tap = static_cast<gm_microphone_tap *>(ref_con);
    OSStatus status = kAudioUnitErr_TooManyFramesToProcess;
    if (frame_count <= kMaximumFrames) {
        AudioBufferList list{};
        list.mNumberBuffers = 1u;
        list.mBuffers[0].mNumberChannels = 1u;
        list.mBuffers[0].mDataByteSize = frame_count * static_cast<UInt32>(sizeof(float));
        list.mBuffers[0].mData = tap->mono;
        status = AudioUnitRender(tap->unit, flags, timestamp, bus, frame_count, &list);
    }
    if (status == noErr) {
        for (UInt32 frame = 0u; frame < frame_count; ++frame) {
            tap->stereo[size_t{frame} * 2u] = tap->mono[frame];
            tap->stereo[size_t{frame} * 2u + 1u] = tap->mono[frame];
        }
        if (gm_audio_ring_write(tap->ring, tap->stereo, frame_count)) {
            return noErr;
        }
    }
    tap->lost_frames.fetch_add(frame_count, std::memory_order_relaxed);
    return status;
}

OSStatus gm_silence_render(void *, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *,
                           UInt32, UInt32, AudioBufferList *data) {
    if (data != nullptr) {
        for (UInt32 index = 0u; index < data->mNumberBuffers; ++index) {
            if (data->mBuffers[index].mData != nullptr) {
                std::memset(data->mBuffers[index].mData, 0, data->mBuffers[index].mDataByteSize);
            }
        }
    }
    *flags |= kAudioUnitRenderAction_OutputIsSilence;
    return noErr;
}
