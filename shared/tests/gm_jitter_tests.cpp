#include <ghostmedia/gm_core.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
constexpr uint64_t kFrames = 240u;
constexpr uint64_t kMs = 1000000u;
int failures = 0;

void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

gm_audio_profile pcm_profile() {
    gm_audio_profile profile{};
    profile.struct_size = sizeof(profile);
    profile.abi_version = GM_ABI_VERSION;
    profile.codec = GM_AUDIO_CODEC_PCM_S16LE;
    profile.sample_rate_hz = GM_AUDIO_SAMPLE_RATE_HZ;
    profile.channels = 2u;
    profile.frames_per_packet = 240u;
    profile.channel_layout = GM_CHANNEL_LAYOUT_STEREO;
    profile.packet_interval_us = 5000u;
    profile.payload_bytes = GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES;
    return profile;
}

struct Fixture {
    gm_jitter_buffer buffer{};
    std::vector<int16_t> storage = std::vector<int16_t>(GM_JITTER_STORAGE_SAMPLES);
    std::array<int16_t, GM_JITTER_BLOCK_SAMPLES> output{};
    gm_jitter_pull_info info{};

    explicit Fixture(uint32_t target_ms = 30u) {
        buffer.struct_size = sizeof(buffer);
        info.struct_size = sizeof(info);
        const gm_audio_profile profile = pcm_profile();
        check(gm_jitter_buffer_init(&buffer, &profile, target_ms, storage.data(), storage.size()) == GM_OK,
              "jitter buffer initializes");
        check(gm_jitter_buffer_start(&buffer, 0u) == GM_OK, "jitter buffer starts");
    }

    // Left holds value and right holds its negative, to catch swaps and byte order.
    uint32_t insert(uint64_t timestamp, int16_t value, uint64_t now_ns = 0u) {
        std::array<uint8_t, GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES> payload{};
        for (size_t index = 0u; index < payload.size(); index += 2u) {
            const int sample = index % 4u == 0u ? value : -value;
            const auto word = static_cast<uint16_t>(sample);
            payload[index] = static_cast<uint8_t>(word & 0xffu);
            payload[index + 1u] = static_cast<uint8_t>(word >> 8u);
        }
        uint32_t result = 0u;
        check(gm_jitter_buffer_insert(&buffer, timestamp, gm_bytes{payload.data(), payload.size()},
                                      now_ns, &result) == GM_OK,
              "insert succeeds");
        return result;
    }

    uint32_t pull(uint64_t now_ns = 0u) {
        check(gm_jitter_buffer_pull(&buffer, now_ns, output.data(), output.size(), &info) == GM_OK,
              "pull succeeds");
        return info.kind;
    }

    bool plays(uint64_t timestamp, int16_t value) {
        return pull() == GM_JITTER_PULL_AUDIO && info.media_timestamp == timestamp &&
               info.frames == kFrames && output.front() == value && output.back() == -value;
    }

    gm_jitter_metrics metrics() const {
        gm_jitter_metrics result{};
        result.struct_size = sizeof(result);
        check(gm_jitter_buffer_get_metrics(&buffer, &result) == GM_OK, "metrics are available");
        return result;
    }

    // Primes the default 30 ms target with six packets holding 1000, 1001, ...
    void prime(uint64_t first) {
        for (uint64_t index = 0u; index < 6u; ++index) {
            check(insert(first + index * kFrames, static_cast<int16_t>(1000 + index)) ==
                      GM_JITTER_INSERT_ACCEPTED,
                  "priming packet is accepted");
        }
    }
};

void test_primes_to_target_then_plays_in_order() {
    for (const uint32_t target_ms : {15u, 30u, 120u}) {
        Fixture fixture(target_ms);
        const uint64_t packets = target_ms / 5u;
        for (uint64_t index = 0u; index < packets; ++index) {
            check(fixture.pull() == GM_JITTER_PULL_NONE, "no audio before the target is reached");
            fixture.insert(index * kFrames, static_cast<int16_t>(index + 1u));
        }
        check(fixture.metrics().buffered_frames == target_ms * 48u, "occupancy matches the target");
        for (uint64_t index = 0u; index < packets; ++index) {
            check(fixture.plays(index * kFrames, static_cast<int16_t>(index + 1u)), "packets play in order");
        }
    }
}

void test_reorder_duplicate_late_and_early() {
    Fixture fixture;
    const uint64_t first = 4800u;
    fixture.insert(first, 1);
    fixture.insert(first + 2u * kFrames, 3);
    fixture.insert(first + kFrames, 2);
    check(fixture.insert(first + kFrames, 99) == GM_JITTER_INSERT_DUPLICATE, "duplicate is dropped");
    for (uint64_t index = 3u; index < 6u; ++index) {
        fixture.insert(first + index * kFrames, static_cast<int16_t>(index + 1u));
    }
    check(fixture.plays(first, 1) && fixture.plays(first + kFrames, 2) &&
              fixture.plays(first + 2u * kFrames, 3),
          "reordered packets play in timestamp order and the first copy wins");
    check(fixture.insert(first, 1) == GM_JITTER_INSERT_LATE, "played timestamp is late");
    const uint64_t expected = first + 3u * kFrames;
    check(fixture.insert(expected + 12240u, 1) == GM_JITTER_INSERT_EARLY, "over 250 ms ahead is early");
    const gm_jitter_metrics metrics = fixture.metrics();
    check(metrics.duplicate_packets == 1u && metrics.late_packets == 1u && metrics.early_packets == 1u &&
              metrics.accepted_packets == 6u && metrics.played_packets == 3u,
          "drop reasons are counted separately");
}

void test_loss_is_concealed_without_a_step() {
    Fixture fixture;
    fixture.insert(0u, 12000);
    for (uint64_t index = 3u; index < 7u; ++index) {
        fixture.insert(index * kFrames, 500);
    }
    check(fixture.plays(0u, 12000), "packet before the loss plays");
    check(fixture.pull() == GM_JITTER_PULL_CONCEALED && fixture.info.media_timestamp == kFrames,
          "first lost packet is concealed on its timestamp");
    bool decays = fixture.output[0] > 11900 && fixture.output[1] < -11900;
    for (size_t index = 2u; index < fixture.output.size(); ++index) {
        decays = decays && std::abs(fixture.output[index]) <= std::abs(fixture.output[index - 2u]);
    }
    check(decays && fixture.output[478] == 0 && fixture.output[479] == 0,
          "concealment starts at the last level and decays to zero");
    check(fixture.pull() == GM_JITTER_PULL_CONCEALED, "second lost packet is concealed");
    bool silent = true;
    for (const int16_t sample : fixture.output) {
        silent = silent && sample == 0;
    }
    check(silent, "concealment after 5 ms is silence");
    check(fixture.plays(3u * kFrames, 500), "playback resumes on the timeline");
}

void test_long_gaps_reprime() {
    Fixture fixture;
    fixture.prime(0u);
    const uint64_t jump = 6u * kFrames + 5760u;
    check(fixture.insert(jump, 7) == GM_JITTER_INSERT_ACCEPTED, "a gap of exactly 120 ms is kept");

    Fixture gap;
    gap.prime(0u);
    check(gap.insert(jump + kFrames, 7) == GM_JITTER_INSERT_DISCONTINUITY, "a gap over 120 ms flushes");
    check(gap.pull() == GM_JITTER_PULL_NONE, "a gap reprimes before playing");
    for (uint64_t index = 1u; index < 6u; ++index) {
        gap.insert(jump + kFrames + index * kFrames, 8);
    }
    check(gap.plays(jump + kFrames, 7), "playback resumes at the first packet after the gap");

    Fixture outage;
    outage.prime(48000u);
    for (int index = 0; index < 6; ++index) {
        check(outage.pull() == GM_JITTER_PULL_AUDIO, "buffered audio plays during an outage");
    }
    for (int index = 0; index < 24; ++index) {
        check(outage.pull() == GM_JITTER_PULL_CONCEALED, "120 ms of outage is concealed");
    }
    check(outage.pull() == GM_JITTER_PULL_REPRIMING, "a longer outage reprimes");
    outage.prime(0u);
    check(outage.plays(0u, 1000), "a timeline that moved backwards is accepted after repriming");
    check(outage.metrics().reprimes == 1u, "reprime is counted once");
}

void test_prime_timeout_discards_stale_audio() {
    Fixture fixture;
    fixture.insert(0u, 1);
    check(fixture.pull(499u * kMs) == GM_JITTER_PULL_NONE, "priming waits up to 500 ms");
    check(fixture.pull(500u * kMs) == GM_JITTER_PULL_PRIME_TIMEOUT, "priming times out");
    check(fixture.metrics().buffered_frames == 0u, "stale audio is discarded on timeout");
    check(fixture.pull(501u * kMs) == GM_JITTER_PULL_NONE, "a timeout restarts the wait");
    fixture.prime(9600u);
    check(fixture.plays(9600u, 1000), "playback starts once packets arrive");
}

void test_timestamp_wraparound_and_long_run() {
    Fixture fixture;
    const uint64_t first = UINT64_MAX - 100u * kFrames + 1u - 17u;
    fixture.prime(first);
    bool in_order = true;
    for (uint64_t index = 0u; index < 1000u; ++index) {
        in_order = in_order && fixture.pull() == GM_JITTER_PULL_AUDIO &&
                   fixture.info.media_timestamp == first + index * kFrames;
        fixture.insert(first + (index + 6u) * kFrames, 5);
    }
    check(in_order, "timestamps play across u64 wraparound");
    check(fixture.metrics().concealed_packets == 0u, "wraparound loses nothing");
}

void test_invalid_use_fails_closed() {
    Fixture fixture;
    std::array<uint8_t, GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES> payload{};
    uint32_t result = 0u;
    fixture.insert(0u, 1);
    check(gm_jitter_buffer_insert(&fixture.buffer, 1u, gm_bytes{payload.data(), payload.size()}, 0u,
                                  &result) == GM_BAD_MESSAGE,
          "misaligned timestamp is rejected");
    check(gm_jitter_buffer_insert(&fixture.buffer, kFrames, gm_bytes{payload.data(), payload.size() - 4u},
                                  0u, &result) == GM_BAD_MESSAGE,
          "short payload is rejected");
    check(gm_jitter_buffer_pull(&fixture.buffer, 0u, fixture.output.data(), 479u, &fixture.info) ==
              GM_BUFFER_TOO_SMALL,
          "short output is rejected");
    check(gm_jitter_buffer_stop(&fixture.buffer) == GM_OK, "stop succeeds");
    check(gm_jitter_buffer_insert(&fixture.buffer, kFrames, gm_bytes{payload.data(), payload.size()}, 0u,
                                  &result) == GM_STATE_CONFLICT,
          "packets are rejected while idle");
    check(fixture.pull() == GM_JITTER_PULL_NONE, "idle buffer is silent");

    gm_jitter_buffer buffer{};
    gm_audio_profile profile = pcm_profile();
    check(gm_jitter_buffer_init(&buffer, &profile, 30u, fixture.storage.data(), fixture.storage.size()) ==
              GM_BAD_ARGUMENT,
          "missing struct size is rejected");
    buffer.struct_size = sizeof(buffer);
    check(gm_jitter_buffer_start(&buffer, 0u) == GM_BAD_ARGUMENT, "uninitialized buffer is rejected");
    check(gm_jitter_buffer_init(&buffer, &profile, 14u, fixture.storage.data(), fixture.storage.size()) ==
              GM_BAD_MESSAGE,
          "target below 15 ms is rejected");
    check(gm_jitter_buffer_init(&buffer, &profile, 30u, fixture.storage.data(),
                                fixture.storage.size() - 1u) == GM_BUFFER_TOO_SMALL,
          "short storage is rejected");
}
}

int main() {
    test_primes_to_target_then_plays_in_order();
    test_reorder_duplicate_late_and_early();
    test_loss_is_concealed_without_a_step();
    test_long_gaps_reprime();
    test_prime_timeout_discards_stale_audio();
    test_timestamp_wraparound_and_long_run();
    test_invalid_use_fails_closed();
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    return 0;
}
