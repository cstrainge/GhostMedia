#ifndef GHOSTMEDIA_GM_RESAMPLER_H
#define GHOSTMEDIA_GM_RESAMPLER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#pragma clang assume_nonnull begin

#define GM_RESAMPLER_MAX_INPUT_FRAMES 480u

/* Interleaved stereo s16 to float resampler whose rate can be trimmed continuously.
 * It runs on the audio worker, not in the callback. Calls must be serialized. */
typedef struct gm_resampler gm_resampler;

gm_resampler *_Nullable gm_resampler_create(void);
void gm_resampler_destroy(gm_resampler *resampler);
/* Sets the rates and clears history. Destination may be 1/8 to 8 times source. */
bool gm_resampler_configure(gm_resampler *resampler, double source_rate, double destination_rate);
/* Clears history, so the next output does not depend on earlier input. */
void gm_resampler_reset(gm_resampler *resampler);
/* Consumes all input. A positive ppm consumes input faster, producing fewer frames.
 * Returns the number of frames written, or -1 for invalid input or if
 * output_capacity is below gm_resampler_max_output(input_frames). */
int32_t gm_resampler_process(gm_resampler *resampler, const int16_t *input, uint32_t input_frames,
                             double ppm, float *output, uint32_t output_capacity);
uint32_t gm_resampler_max_output(const gm_resampler *resampler, uint32_t input_frames);

#pragma clang assume_nonnull end

#ifdef __cplusplus
}
#endif

#endif
