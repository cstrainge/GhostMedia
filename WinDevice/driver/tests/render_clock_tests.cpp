#include "render_clock.h"

#include <cstdint>
#include <iostream>

namespace {

using namespace ghostmedia::driver;

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

}

int main() {
    constexpr uint64_t kFrequency = 10'000'000u;
    RenderClock clock;
    clock.reset(kFrequency);
    check(clock.frames(123u) == 0u, "a stopped clock stays at zero");

    clock.start(1000u);
    check(clock.frames(1000u) == 0u, "a clock starts at zero");
    check(clock.frames(999u) == 0u, "a reading from before the start is harmless");
    check(clock.frames(1000u + kFrequency) == 48'000u, "one second is 48000 frames");

    // An uneven pause at every step must not lose fractions of a frame.
    clock.reset(kFrequency);
    uint64_t now = 0u;
    for (int step = 0; step < 10'000; ++step) {
        clock.start(now);
        now += 1'001u;
        clock.pause(now);
        now += 777u;
    }
    check(clock.frames(now) == uint64_t{10'000u} * 1'001u * 48'000u / kFrequency, "pauses do not lose time");
    check(clock.frames(now + kFrequency) == clock.frames(now), "a paused clock holds its position");

    clock.reset(kFrequency);
    clock.start(0u);
    constexpr uint64_t kTenYears = 10u * 365u * 86'400u;
    check(clock.frames(kTenYears * kFrequency) == kTenYears * 48'000u, "ten years do not overflow");

    uint64_t previous = 0u;
    bool ordered = true;
    for (uint64_t tick = 0u; tick < 5'000'000u; tick += 37u) {
        const uint64_t frames = clock.frames(tick);
        ordered = ordered && frames >= previous && frames <= previous + 1u;
        previous = frames;
    }
    check(ordered, "the position never jumps or runs backwards");

    check(usable_buffer_bytes(3'840u, 2u) == 3'840u, "a whole request is kept");
    check(usable_buffer_bytes(3'843u, 2u) == 3'840u, "a request is rounded to whole periods");
    check(usable_buffer_bytes(7u, 2u) == 0u, "a request that is too small is refused");
    check(usable_buffer_bytes(3'840u, 0u) == 0u, "zero notifications are refused");
    check(usable_buffer_bytes(3'840u, 0xFFFFFFFFu) == 0u, "a huge notification count is refused");
    check(usable_buffer_bytes(0xFFFFFFFFu, 2u) == 384'000u, "a huge request is limited to two seconds");
    return failures == 0 ? 0 : 1;
}
