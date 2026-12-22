#include "gm_resampler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <new>
#include <numbers>

namespace {

constexpr uint32_t kTaps = 64;
constexpr uint32_t kPhases = 256;
constexpr double kMaxPpm = 1000.0;
constexpr double kKaiserBeta = 9.0;

double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

}  // namespace

struct gm_resampler {
    double step = 1.0;
    double position = 0.0;
    uint32_t buffered = 0;
    // One extra phase lets the last one interpolate toward the next sample.
    std::array<std::array<float, kTaps>, kPhases + 1> filter{};
    std::array<float, (kTaps + GM_RESAMPLER_MAX_INPUT_FRAMES) * 2> history{};
};

gm_resampler *gm_resampler_create(void) {
    auto *resampler = new (std::nothrow) gm_resampler;
    if (resampler != nullptr) gm_resampler_configure(resampler, 48000.0, 48000.0);
    return resampler;
}

void gm_resampler_destroy(gm_resampler *resampler) { delete resampler; }

void gm_resampler_reset(gm_resampler *resampler) {
    resampler->history.fill(0.0f);
    // Half a filter of silence centres the first output on the first input frame.
    resampler->buffered = kTaps / 2 - 1;
    resampler->position = 0.0;
}

bool gm_resampler_configure(gm_resampler *resampler, double source_rate, double destination_rate) {
    if (!(source_rate > 0.0) || !(destination_rate > 0.0)) return false;
    const double step = source_rate / destination_rate;
    if (!(step >= 0.125 && step <= 8.0)) return false;
    resampler->step = step;

    // Relative to the source Nyquist. The filter is 6 dB down here, so back off
    // enough that its transition band ends near the lower Nyquist frequency.
    const double limit = std::min(1.0, 1.0 / step);
    const double cutoff = std::max(limit - 2.9 / kTaps, limit * 0.5);
    const double half = kTaps / 2.0;
    for (uint32_t phase = 0; phase <= kPhases; ++phase) {
        const double fraction = static_cast<double>(phase) / kPhases;
        std::array<double, kTaps> taps{};
        double sum = 0.0;
        for (uint32_t tap = 0; tap < kTaps; ++tap) {
            const double x = tap - (half - 1.0) - fraction;
            const double angle = std::numbers::pi * x * cutoff;
            const double sinc = std::abs(angle) < 1e-12 ? 1.0 : std::sin(angle) / angle;
            const double edge = std::max(0.0, 1.0 - (x / half) * (x / half));
            taps[tap] = sinc * bessel_i0(kKaiserBeta * std::sqrt(edge));
            sum += taps[tap];
        }
        for (uint32_t tap = 0; tap < kTaps; ++tap) {
            resampler->filter[phase][tap] = static_cast<float>(taps[tap] / sum);
        }
    }
    gm_resampler_reset(resampler);
    return true;
}

uint32_t gm_resampler_max_output(const gm_resampler *resampler, uint32_t input_frames) {
    return static_cast<uint32_t>(
               std::ceil(input_frames / (resampler->step * (1.0 - kMaxPpm * 1e-6)))) + 1;
}

int32_t gm_resampler_process(gm_resampler *resampler, const int16_t *input, uint32_t input_frames,
                             double ppm, float *output, uint32_t output_capacity) {
    if (input_frames > GM_RESAMPLER_MAX_INPUT_FRAMES || !(std::abs(ppm) <= kMaxPpm) ||
        output_capacity < gm_resampler_max_output(resampler, input_frames)) {
        return -1;
    }
    float *history = resampler->history.data();
    for (uint32_t i = 0; i < input_frames * 2; ++i) {
        history[resampler->buffered * 2 + i] = static_cast<float>(input[i]) / 32768.0f;
    }
    resampler->buffered += input_frames;

    const double step = resampler->step * (1.0 + ppm * 1e-6);
    double position = resampler->position;
    int32_t written = 0;
    while (position + kTaps <= resampler->buffered) {
        const auto index = static_cast<uint32_t>(position);
        const double phase = (position - index) * kPhases;
        const auto phase_index = static_cast<uint32_t>(phase);
        const auto blend = static_cast<float>(phase - phase_index);
        const auto &low = resampler->filter[phase_index];
        const auto &high = resampler->filter[phase_index + 1];
        const float *source = history + size_t{index} * 2;
        float left = 0.0f;
        float right = 0.0f;
        for (uint32_t tap = 0; tap < kTaps; ++tap) {
            const float gain = low[tap] + (high[tap] - low[tap]) * blend;
            left += source[tap * 2] * gain;
            right += source[tap * 2 + 1] * gain;
        }
        output[written * 2] = left;
        output[written * 2 + 1] = right;
        ++written;
        position += step;
    }

    // At a large step the position can pass the end of the buffered input.
    const uint32_t consumed = std::min(static_cast<uint32_t>(position), resampler->buffered);
    resampler->buffered -= consumed;
    std::memmove(history, history + size_t{consumed} * 2,
                 size_t{resampler->buffered} * 2 * sizeof(float));
    resampler->position = position - consumed;
    return written;
}
