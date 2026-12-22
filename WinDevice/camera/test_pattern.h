#pragma once

#include <cstdint>

namespace ghostmedia::win {

// Draws color bars with a moving white line as NV12 (BT.709, video range). chroma is the
// interleaved half-size plane; both planes use the same pitch in bytes.
void draw_test_pattern(uint64_t frame, unsigned width, unsigned height, uint8_t *luma, uint8_t *chroma, long pitch);

}
