#include "microphone_ring.h"
#include "render_clock.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

using namespace ghostmedia::driver;

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

void test_microphone_ring() {
    const auto ring = std::make_unique<MicrophoneRing>();
    std::vector<short> out(MicrophoneRing::kCapacity, short{-1});
    check(ring->read(out.data(), 10u) == 10u && out[0] == 0 && out[9] == 0, "an empty queue records silence");
    check(out[10] == -1, "a read stays inside its output");

    // Uneven writes and reads go round the queue many times without losing a sample.
    short next_in = 0;
    short next_out = 0;
    bool intact = true;
    for (int step = 0; step < 5'000; ++step) {
        std::vector<short> in(static_cast<size_t>(step % 241 + 1));
        for (short &sample : in) {
            sample = next_in++;
        }
        const auto frames = static_cast<unsigned long>(in.size());
        intact = intact && ring->write(in.data(), frames) == 0u && ring->read(out.data(), frames) == 0u;
        for (unsigned long index = 0u; index < frames; ++index) {
            intact = intact && out[index] == next_out++;
        }
    }
    check(intact && ring->queued() == 0u, "audio passes through unchanged and in order");

    std::vector<short> large(MicrophoneRing::kCapacity + 100u);
    for (size_t index = 0u; index < large.size(); ++index) {
        large[index] = static_cast<short>(index);
    }
    check(ring->write(large.data(), 50u) == 0u, "a small write fits");
    check(ring->write(large.data(), static_cast<unsigned long>(large.size())) == 150u, "overflow drops the oldest");
    check(ring->queued() == MicrophoneRing::kCapacity, "the queue is full, not over-full");
    check(ring->read(out.data(), 1u) == 0u && out[0] == 100, "the newest audio is kept");
    ring->clear();
    check(ring->read(out.data(), 1u) == 1u, "a cleared queue is empty");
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

    check(usable_buffer_bytes(3'840u, 2u, 4u) == 3'840u, "a whole request is kept");
    check(usable_buffer_bytes(3'843u, 2u, 4u) == 3'840u, "a request is rounded to whole periods");
    check(usable_buffer_bytes(7u, 2u, 4u) == 0u, "a request that is too small is refused");
    check(usable_buffer_bytes(3'840u, 0u, 4u) == 0u, "zero notifications are refused");
    check(usable_buffer_bytes(3'840u, 0xFFFFFFFFu, 4u) == 0u, "a huge notification count is refused");
    check(usable_buffer_bytes(0xFFFFFFFFu, 2u, 4u) == 384'000u, "a huge request is limited to two seconds");
    check(usable_buffer_bytes(0xFFFFFFFFu, 2u, 2u) == 192'000u, "the limit follows the frame size");

    test_microphone_ring();
    return failures == 0 ? 0 : 1;
}
