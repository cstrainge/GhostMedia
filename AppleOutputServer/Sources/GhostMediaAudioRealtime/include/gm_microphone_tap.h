#ifndef GHOSTMEDIA_GM_MICROPHONE_TAP_H
#define GHOSTMEDIA_GM_MICROPHONE_TAP_H

#include "gm_audio_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

#pragma clang assume_nonnull begin

/* Moves mono float input from an audio unit into a ring, copied to both channels. The
 * callbacks never allocate, lock, log, or make a system call of their own. */
typedef struct gm_microphone_tap gm_microphone_tap;

/* The unit must be stopped before the tap is destroyed; the ring must outlive the tap. */
gm_microphone_tap *_Nullable gm_microphone_tap_create(AudioUnit unit, gm_audio_ring *ring);
void gm_microphone_tap_destroy(gm_microphone_tap *tap);
/* Frames that the device announced but could not be read. */
uint64_t gm_microphone_tap_lost_frames(const gm_microphone_tap *tap);

/* Input callback; ref_con is the tap. */
OSStatus gm_microphone_tap_input(void *ref_con, AudioUnitRenderActionFlags *flags,
                                 const AudioTimeStamp *timestamp, UInt32 bus,
                                 UInt32 frame_count, AudioBufferList *_Nullable data);
/* Render callback that plays silence. ref_con is unused. */
OSStatus gm_silence_render(void *ref_con, AudioUnitRenderActionFlags *flags,
                           const AudioTimeStamp *timestamp, UInt32 bus,
                           UInt32 frame_count, AudioBufferList *_Nullable data);

#pragma clang assume_nonnull end

#ifdef __cplusplus
}
#endif

#endif
