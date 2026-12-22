// Runs MicrophonePlayout against a simulated Mac, network and device, in virtual time.

#include "microphone_playout.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <numbers>
#include <random>
#include <string>

namespace {
using namespace ghostmedia::win;

constexpr uint64_t kStepNs = 5'000'000u;
constexpr uint32_t kStepFrames = 240u;
int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::vector<uint8_t> tone(uint64_t timestamp) {
    std::vector<uint8_t> payload(GM_MICROPHONE_PAYLOAD_BYTES);
    for (uint32_t frame = 0u; frame < kStepFrames; ++frame) {
        const double phase = 2.0 * std::numbers::pi * 440.0 * static_cast<double>((timestamp + frame) % 48'000u) / 48'000.0;
        const auto sample = static_cast<uint16_t>(static_cast<int16_t>(std::lround(8000.0 * std::sin(phase))));
        payload[2u * frame] = static_cast<uint8_t>(sample & 0xffu);
        payload[2u * frame + 1u] = static_cast<uint8_t>(sample >> 8u);
    }
    return payload;
}

// The Mac's clock is off by ppm, and each packet takes 2 to 42 ms to arrive.
void test_drift(double ppm) {
    const std::string name = std::to_string(static_cast<int>(ppm)) + " ppm: ";
    MicrophonePlayout playout(120u);
    std::mt19937 generator{1234u};
    std::uniform_real_distribution<double> delay(2e6, 42e6);
    std::multimap<uint64_t, uint64_t> network; // Arrival time and timestamp.
    const uint64_t first = 960'000u;
    playout.begin(first, 0u);

    uint64_t sent = 0u;
    uint32_t queued = 0u;
    uint32_t underruns = 0u;
    int largest_step = 0;
    int16_t previous = 0;
    bool playing = false;
    double low = 1e9;
    double high = 0.0;
    constexpr uint64_t kSteps = 10u * 60u * 200u; // Ten minutes.
    for (uint64_t step = 0u; step < kSteps; ++step) {
        const uint64_t now = step * kStepNs;
        while (static_cast<double>(sent) * static_cast<double>(kStepNs) / (1.0 + ppm * 1e-6) <= static_cast<double>(now)) {
            network.emplace(now + static_cast<uint64_t>(delay(generator)), first + sent * kStepFrames);
            ++sent;
        }
        while (!network.empty() && network.begin()->first <= now) {
            const uint64_t timestamp = network.begin()->second;
            playout.insert(timestamp, tone(timestamp), now);
            network.erase(network.begin());
        }
        for (const int16_t sample : playout.pull(queued, now)) {
            largest_step = (std::max)(largest_step, std::abs(sample - previous));
            previous = sample;
            ++queued;
            playing = true;
        }
        if (playing && queued < kStepFrames) {
            ++underruns;
        }
        queued -= (std::min)(queued, kStepFrames);
        if (step > kSteps / 2u) {
            const double level = playout.stats().buffered_frames + queued;
            low = (std::min)(low, level);
            high = (std::max)(high, level);
        }
    }
    const MicrophoneStats stats = playout.stats();
    std::cout << name << "received " << stats.received << ", concealed " << stats.concealed << ", corrections "
              << stats.corrections << ", level " << low / 48.0 << " to " << high / 48.0 << " ms, underruns " << underruns
              << ", largest step " << largest_step << '\n';
    check(stats.received > 119'000u && stats.stale == 0u && stats.early == 0u && stats.concealed == 0u, name + "no packet is lost or late");
    check(underruns == 0u, name + "the device never runs dry");
    check(low > 50.0 * 48.0 && high < 150.0 * 48.0, name + "the delay stays near its target");
    check(largest_step < 480, name + "corrections do not click"); // The tone itself steps by 461.
}

void test_restart() {
    MicrophonePlayout playout(120u);
    const auto fill = [&](uint64_t first, uint32_t packets, uint64_t now) {
        for (uint32_t index = 0u; index < packets; ++index) {
            const uint64_t timestamp = first + index * kStepFrames;
            playout.insert(timestamp, tone(timestamp), now);
        }
    };
    fill(0u, 30u, 0u);
    check(playout.stats().stale == 30u && playout.pull(0u, 0u).empty(), "nothing plays before a recording");
    playout.begin(48'000u, 0u);
    fill(48'000u, 23u, 0u);
    check(playout.pull(0u, 0u).empty(), "it waits until the target is buffered");
    fill(48'000u + 23u * kStepFrames, 1u, 0u);
    check(playout.pull(0u, 0u).size() == 720u, "then it fills the device");
    check(playout.pull(720u, 0u).empty(), "and no further");
    playout.end();
    check(playout.pull(0u, 0u).empty(), "an ended recording is silent");

    const uint64_t stale = playout.stats().stale;
    playout.begin(96'000u, 0u);
    fill(48'000u + 24u * kStepFrames, 40u, 0u);
    check(playout.stats().stale == stale + 40u && playout.stats().buffered_frames == 0u,
          "audio from before a restart is dropped");
    fill(96'000u, 24u, 0u);
    check(playout.pull(0u, 0u).size() == 720u, "the new recording plays");
    fill(96'000u + 24u * kStepFrames, 200u, 0u);
    check(playout.stats().early > 0u, "packets that do not fit are counted");
    const std::vector<uint8_t> wrong(960u);
    const uint64_t received = playout.stats().received;
    playout.insert(96'000u + 24u * kStepFrames, wrong, 0u);
    check(playout.stats().received == received, "a packet of the wrong length is ignored");
}

// Seen on a real Mac: audio runs 60 ms late for the first second and then catches up.
void test_late_start() {
    MicrophonePlayout playout(120u);
    playout.begin(0u, 0u);
    uint64_t next = 0u;
    uint32_t queued = 0u;
    int largest_step = 0;
    int16_t previous = 0;
    double early_level = 0.0;
    double level = 0.0;
    for (uint64_t step = 0u; step < 25u * 200u; ++step) {
        const uint64_t now = step * kStepNs;
        const uint64_t captured = step < 200u ? (step < 12u ? 0u : step - 12u) : step;
        for (; next < captured; ++next) {
            playout.insert(next * kStepFrames, tone(next * kStepFrames), now);
        }
        for (const int16_t sample : playout.pull(queued, now)) {
            largest_step = (std::max)(largest_step, std::abs(sample - previous));
            previous = sample;
            ++queued;
        }
        queued -= (std::min)(queued, kStepFrames);
        const double now_level = playout.stats().buffered_frames + queued;
        early_level = step == 400u ? now_level : early_level;
        level = step >= 20u * 200u ? (std::max)(level, now_level) : level;
    }
    std::cout << "late start: level " << early_level / 48.0 << " ms after 2 s, " << level / 48.0
              << " ms after 20 s, largest step " << largest_step << '\n';
    check(early_level > 160.0 * 48.0, "the catch-up adds delay at first");
    check(level < 135.0 * 48.0, "that delay is gone within 20 seconds");
    check(playout.stats().concealed == 0u && largest_step < 480, "removing it is inaudible");
}

// While muted the Mac sends nothing, but its timeline goes on.
void test_mute() {
    MicrophonePlayout playout(120u);
    playout.begin(0u, 0u);
    uint32_t queued = 0u;
    uint32_t heard_after_mute = 0u;
    uint32_t noise_while_muted = 0u;
    for (uint64_t step = 0u; step < 2'400u; ++step) {
        const uint64_t now = step * kStepNs;
        const bool muted = step >= 400u && step < 1'600u;
        if (!muted) {
            playout.insert(step * kStepFrames, tone(step * kStepFrames), now);
        }
        const auto audio = playout.pull(queued, now);
        const bool loud = std::any_of(audio.begin(), audio.end(), [](int16_t sample) { return std::abs(sample) > 100; });
        if (step >= 440u && step < 1'600u && loud) {
            ++noise_while_muted;
        }
        if (step >= 1'640u && loud) {
            ++heard_after_mute;
        }
        queued += static_cast<uint32_t>(audio.size());
        queued -= (std::min)(queued, kStepFrames);
    }
    check(noise_while_muted == 0u, "a mute is silent");
    check(heard_after_mute > 700u, "sound returns after a mute");
}

}

int main() {
    test_drift(0.0);
    test_drift(300.0);
    test_drift(-300.0);
    test_restart();
    test_late_start();
    test_mute();
    return failures == 0 ? 0 : 1;
}
