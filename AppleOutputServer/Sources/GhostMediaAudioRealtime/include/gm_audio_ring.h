#ifndef GHOSTMEDIA_GM_AUDIO_RING_H
#define GHOSTMEDIA_GM_AUDIO_RING_H

#include <AudioToolbox/AudioToolbox.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#pragma clang assume_nonnull begin

/* Preallocated ring of interleaved stereo float frames between one producer (an
 * audio worker) and one consumer (the Core Audio callback). Neither side blocks.
 *
 * Producer-side calls must be serialized by the caller. gm_audio_ring_read and
 * gm_audio_ring_render never allocate, lock, log, or make a system call. */
typedef struct gm_audio_ring gm_audio_ring;

typedef struct gm_audio_ring_stats {
    uint64_t callbacks;
    uint64_t rendered_frames;
    uint64_t underflow_events;
    uint64_t underflow_frames;
    uint64_t overflow_frames;
    /* Times the device's clock jumped, as when macOS restarts it. */
    uint64_t device_restarts;
} gm_audio_ring_stats;

/* max_limit_frames bounds every later gm_audio_ring_set_limit call. Returns NULL
 * if it is zero, unreasonably large, or memory is unavailable. */
gm_audio_ring *_Nullable gm_audio_ring_create(uint32_t max_limit_frames);
/* The audio unit using the ring must already be disposed. */
void gm_audio_ring_destroy(gm_audio_ring *ring);

/* Producer side. */

/* Sets how many of the newest frames are kept; older ones are dropped. */
bool gm_audio_ring_set_limit(gm_audio_ring *ring, uint32_t limit_frames);
/* Never fails for lack of space: the oldest frames are dropped instead. Returns
 * false only if frame_count exceeds the limit. */
bool gm_audio_ring_write(gm_audio_ring *ring, const float *interleaved, uint32_t frame_count);
/* While inactive the consumer emits silence, consumes nothing, and does not count
 * underflow. Activate once the playout target has been buffered. */
void gm_audio_ring_set_active(gm_audio_ring *ring, bool active);
/* Deactivates the ring and discards everything written so far. */
void gm_audio_ring_flush(gm_audio_ring *ring);
/* Fades gm_audio_ring_render out, or back in, over 10 ms at 48 kHz. Audio is still
 * consumed while quiet, so playback stays in time. Callable from any thread. */
void gm_audio_ring_set_quiet(gm_audio_ring *ring, bool quiet);
uint32_t gm_audio_ring_buffered_frames(const gm_audio_ring *ring);
void gm_audio_ring_get_stats(const gm_audio_ring *ring, gm_audio_ring_stats *out_stats);

/* Consumer side. */

/* Always fills frame_count frames, padding with silence. Returns the number of
 * frames that came from the ring. */
uint32_t gm_audio_ring_read(gm_audio_ring *ring, float *interleaved, uint32_t frame_count);
/* AURenderCallback; ref_con is the ring. Expects interleaved stereo float. After a jump in
 * the device's sample time it stays silent for 30 ms at 48 kHz, then fades in, so that a
 * series of quick restarts is not heard as a series of clicks. */
OSStatus gm_audio_ring_render(void *ref_con, AudioUnitRenderActionFlags *flags,
                              const AudioTimeStamp *timestamp, UInt32 bus,
                              UInt32 frame_count, AudioBufferList *_Nullable data);

#pragma clang assume_nonnull end

#ifdef __cplusplus
}
#endif

#endif
