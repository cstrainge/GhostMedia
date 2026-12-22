#include "test_pattern.h"

namespace ghostmedia::win {

void draw_test_pattern(uint64_t frame, unsigned width, unsigned height, uint8_t *luma, uint8_t *chroma, long pitch) {
    // White, yellow, cyan, green, magenta, red, blue and black at 75%.
    static constexpr uint8_t kBars[8][3] = {{180, 128, 128}, {168, 44, 136}, {145, 147, 44}, {134, 63, 52},
                                            {63, 193, 204},  {51, 109, 212}, {28, 212, 120}, {16, 128, 128}};
    const unsigned line = static_cast<unsigned>(frame * 8u % width);
    for (unsigned y = 0u; y < height; ++y) {
        uint8_t *row = luma + static_cast<ptrdiff_t>(pitch) * y;
        for (unsigned x = 0u; x < width; ++x) {
            row[x] = x - line < 16u ? uint8_t{235} : kBars[x * 8u / width][0];
        }
    }
    for (unsigned y = 0u; y < height / 2u; ++y) {
        uint8_t *row = chroma + static_cast<ptrdiff_t>(pitch) * y;
        for (unsigned x = 0u; x < width / 2u; ++x) {
            const bool on_line = x * 2u - line < 16u;
            const uint8_t *bar = kBars[x * 16u / width];
            row[x * 2u] = on_line ? uint8_t{128} : bar[1];
            row[x * 2u + 1u] = on_line ? uint8_t{128} : bar[2];
        }
    }
}

}
