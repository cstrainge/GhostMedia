// "queue" checks the capture queue alone. "device" is a manual check against the
// real default output; it plays a tone near -70 dBFS, too quiet to notice.

#include "loopback_source.h"
#include "packet_pacer.h"

#define NOMINMAX
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace ghostmedia::win;

int failures = 0;

void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_conversion() {
    check(to_s16(0.0f) == 0 && to_s16(1.0f) == 32767 && to_s16(-1.0f) == -32768, "full scale converts exactly");
    check(to_s16(2.0f) == 32767 && to_s16(-2.0f) == -32768, "out-of-range samples clamp");
    check(to_s16(0.5f) == 16384, "a positive tie rounds away from zero");
    check(to_s16(-1.5f / 32768.0f) == -2, "a negative tie rounds away from zero");
    check(to_s16(std::nanf("")) == 0, "NaN becomes silence");
}

void test_prime_and_underrun() {
    CaptureQueue queue;
    PcmPacket packet{};
    const std::vector<float> loud(480u * kChannels, 0.5f);
    queue.push(loud.data(), 480u);
    queue.pop(packet);
    check(packet[0] == 0 && queue.stats().silent_packets == 1u, "audio waits for the cushion");
    queue.push(loud.data(), 480u);
    queue.push(loud.data(), 480u);
    queue.pop(packet);
    check(packet[0] == 16384 && packet.back() == 16384, "audio plays once the cushion fills");
    for (int count = 0; count < 4; ++count) {
        queue.pop(packet);
    }
    check(packet[0] == 16384 && packet.back() == 0 && queue.stats().gaps == 1u,
          "the tail plays when audio stops");
    queue.pop(packet);
    check(packet[0] == 0 && queue.stats().gaps == 1u, "an empty queue gives silence");
    queue.push(nullptr, 960u);
    queue.pop(packet);
    check(packet[0] == 0 && queue.stats().frames_captured == 2400u, "silent buffers are accepted");
}

void test_overflow() {
    CaptureQueue queue;
    PcmPacket packet{};
    std::vector<float> ramp(10000u * kChannels);
    for (size_t frame = 0u; frame < 10000u; ++frame) {
        ramp[frame * kChannels] = ramp[frame * kChannels + 1u] = static_cast<float>(frame) / 32767.0f;
    }
    queue.push(ramp.data(), 10000u);
    queue.pop(packet);
    check(packet[0] == static_cast<int16_t>(10000u - CaptureQueue::kStartFrames),
          "falling behind keeps only the newest audio");
    check(queue.stats().frames_dropped == 10000u - CaptureQueue::kStartFrames, "every dropped frame is counted");
}

// Bursts normally arrive every 10 ms, but now and then one is held up for 10 ms.
void test_late_bursts() {
    for (int phase = 0; phase < 480; phase += 80) {
        CaptureQueue queue;
        PcmPacket packet{};
        int next_burst = 0;
        uint64_t settled_silence = 0u;
        for (int index = 0; index < 12'000; ++index) {
            for (;;) {
                const int lateness = next_burst > 0 && next_burst % 97 == 0 ? 480 : 0;
                if (next_burst * 480 + phase + lateness > index * 240) {
                    break;
                }
                queue.push(nullptr, 480u);
                ++next_burst;
            }
            queue.pop(packet);
            if (index == 20) {
                settled_silence = queue.stats().silent_packets;
            }
        }
        const CaptureStats stats = queue.stats();
        check(stats.gaps == 0u && stats.silent_packets == settled_silence,
              "a delivery held up by 10 ms never causes a gap");
    }
}

// Three simulated minutes, enough for 200 ppm to use up the cushion twice,
// with 10 ms capture bursts from a clock that is off by ppm.
void test_drift(double ppm) {
    CaptureQueue queue;
    PcmPacket packet{};
    constexpr double kStep = 6.28318530717958647692 * 440.0 / 48000.0;
    constexpr int kPackets = 36'000;
    std::vector<float> burst(480u * kChannels);
    double due = 0.0;
    uint64_t position = 0u;
    int previous = 0;
    int largest_step = 0;
    CaptureStats at_start; // Start-up waits for the cushion and trims it to size.
    for (int index = 0; index < kPackets; ++index) {
        while (due <= static_cast<double>(index)) {
            for (size_t frame = 0u; frame < 480u; ++frame, ++position) {
                const auto sample = static_cast<float>(0.5 * std::sin(static_cast<double>(position) * kStep));
                burst[frame * kChannels] = burst[frame * kChannels + 1u] = sample;
            }
            queue.push(burst.data(), 480u);
            due += 2.0 / (1.0 + ppm / 1e6);
        }
        queue.pop(packet);
        if (index == 20) {
            at_start = queue.stats();
        }
        for (size_t frame = 0u; frame < kFramesPerPacket; ++frame) {
            const int sample = packet[frame * kChannels];
            if (index > 20) {
                largest_step = std::max(largest_step, std::abs(sample - previous));
            }
            previous = sample;
        }
    }
    const CaptureStats stats = queue.stats();
    std::cout << ppm << " ppm: adjusted " << stats.adjusted_packets << ", largest step " << largest_step << '\n';
    check(stats.gaps == 0u && stats.silent_packets == at_start.silent_packets &&
              stats.frames_dropped == at_start.frames_dropped,
          "clock drift never causes a gap or a drop");
    // The tone itself moves at most 944 per sample; a click would be far larger.
    check(largest_step < 960, "drift correction leaves the waveform continuous");
}

void play_quiet_tone(const std::atomic<bool> &stop) {
    using Microsoft::WRL::ComPtr;
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
    UINT32 capacity = 0;
    const bool ready =
        SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) &&
        SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
        SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                   reinterpret_cast<void **>(client.GetAddressOf()))) &&
        SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                     AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                     1'000'000, 0, &format, nullptr)) &&
        SUCCEEDED(client->GetBufferSize(&capacity)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))) &&
        SUCCEEDED(client->Start());
    check(ready, "the quiet test tone starts");
    uint64_t position = 0u;
    while (ready && !stop) {
        UINT32 padding = 0;
        BYTE *data = nullptr;
        if (FAILED(client->GetCurrentPadding(&padding)) || FAILED(render->GetBuffer(capacity - padding, &data))) {
            check(false, "the quiet test tone keeps playing");
            break;
        }
        auto *samples = reinterpret_cast<float *>(data);
        for (UINT32 frame = 0; frame < capacity - padding; ++frame, ++position) {
            const double angle = static_cast<double>(position % 48000u) * 6.28318530717958647692 * 1000.0 / 48000.0;
            samples[frame * 2u] = samples[frame * 2u + 1u] = static_cast<float>(0.0003 * std::sin(angle));
        }
        (void)render->ReleaseBuffer(capacity - padding, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

// Amplitude of the 1 kHz component, in 16-bit steps.
double tone_level(const std::vector<int16_t> &samples) {
    double real = 0.0;
    double imaginary = 0.0;
    for (size_t index = 0u; index < samples.size(); ++index) {
        const double angle = static_cast<double>(index % 48000u) * 6.28318530717958647692 * 1000.0 / 48000.0;
        real += samples[index] * std::cos(angle);
        imaginary += samples[index] * std::sin(angle);
    }
    return 2.0 * std::hypot(real, imaginary) / static_cast<double>(std::max<size_t>(samples.size(), 1u));
}

// Only what a reader loses counts, also after that reader is gone.
void test_taps() {
    CaptureTaps taps;
    const std::vector<float> burst(480u * kChannels, 0.5f);
    PcmPacket packet{};
    for (int index = 0; index < 100; ++index) {
        taps.push(burst.data(), 480u);
    }
    check(taps.frames_dropped() == 0u, "without a reader nothing is lost");

    const auto prompt = taps.add();
    auto slow = taps.add();
    for (int index = 0; index < 100; ++index) {
        taps.push(burst.data(), 480u);
        prompt->pop(packet);
        prompt->pop(packet);
    }
    check(prompt->stats().frames_with_sound == 48000u && packet[0] != 0, "a reader gets the sound");
    const uint64_t lost = slow->stats().frames_dropped + prompt->stats().frames_dropped;
    check(slow->stats().frames_dropped > 40000u && prompt->stats().frames_dropped < 1000u, "only the slow reader loses sound");
    check(taps.frames_dropped() == lost && taps.frames_dropped() == lost, "each loss is counted once");
    slow.reset();
    check(taps.frames_dropped() == lost, "a loss stays counted");
}

void test_device() {
    std::atomic<bool> stop{false};
    std::thread player([&] { play_quiet_tone(stop); });
    CaptureStats before;
    CaptureStats after;
    std::vector<int16_t> samples;
    {
        LoopbackSource source([](const std::string &message) { std::cout << message << '\n'; });
        PacketPacer pacer;
        PcmPacket packet{};
        const auto origin = PacketPacer::Clock::now();
        for (int index = 0; index < 1000; ++index) {
            pacer.wait_until(origin + index * std::chrono::milliseconds(5));
            source.render(0u, packet);
            if (index == 200) {
                before = source.stats();
            }
            if (index >= 200) {
                for (size_t frame = 0u; frame < kFramesPerPacket; ++frame) {
                    samples.push_back(packet[frame * kChannels]);
                }
            }
        }
        after = source.stats();
    }
    stop = true;
    player.join();
    const double level = tone_level(samples);
    std::cout << "captured " << after.frames_captured << " frames, silent packets after 1 s: "
              << after.silent_packets - before.silent_packets << ", dropped "
              << after.frames_dropped - before.frames_dropped << ", adjusted "
              << after.adjusted_packets - before.adjusted_packets << ", 1 kHz level " << level << '\n';
    check(after.silent_packets == before.silent_packets, "capture has no gaps while audio plays");
    check(level > 2.0, "the played tone is captured");
}

}

int main(int argument_count, char **arguments) {
    const std::string_view scenario = argument_count == 2 ? arguments[1] : "";
    if (scenario == "queue") {
        test_conversion();
        test_prime_and_underrun();
        test_overflow();
        test_taps();
    } else if (scenario == "late_bursts") {
        test_late_bursts();
    } else if (scenario == "drift_none") {
        test_drift(0.0);
    } else if (scenario == "drift_fast") {
        test_drift(200.0);
    } else if (scenario == "drift_slow") {
        test_drift(-200.0);
    } else if (scenario == "device") {
        test_device();
    } else {
        std::cerr << "usage: GhostMediaWinCaptureTests queue|late_bursts|drift_none|drift_fast|drift_slow|device\n";
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
