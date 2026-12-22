// Streams a test tone or this PC's audio to an Apple output server until Ctrl+C, and
// optionally the Mac's microphone back.

#include "loopback_source.h"
#include "microphone_feeder.h"
#include "pairing_store.h"
#include "stream_supervisor.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {
using namespace ghostmedia::win;

// The public Phase 3 lab identities, matching the control probe and the Apple
// harness. They protect nothing and are used only with --phase3-test.
constexpr std::array<uint8_t, 32> kPhase3WindowsPrivateKey{
    0x01, 0x72, 0x65, 0x9f, 0x44, 0x3a, 0x8c, 0xd1, 0x20, 0x6e, 0x55, 0x11, 0x93, 0x27, 0xba, 0x6f,
    0x32, 0xe8, 0x09, 0x4c, 0xa1, 0x7d, 0xf0, 0x58, 0x6b, 0xc3, 0x16, 0x84, 0x2d, 0x97, 0x3e, 0xfa,
};
constexpr std::array<uint8_t, 32> kPhase3ApplePrivateKey{
    0xa2, 0x8b, 0x45, 0x19, 0xde, 0x70, 0x36, 0xc4, 0x5f, 0x0d, 0x91, 0x2a, 0x68, 0xb7, 0xe3, 0x54,
    0x9c, 0x21, 0xf6, 0x80, 0x3b, 0xad, 0x47, 0xd2, 0x75, 0x0e, 0x6a, 0x98, 0xc5, 0x14, 0xbf, 0x62,
};
constexpr char kPhase3ServerId[] = "01234567-89ab-cdef-0123-456789abcdef";

std::atomic<bool> stop_requested{false};

// Prints one line with the time of day, so it can be compared with the Mac's log.
void print_line(const std::string &text) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char time[16];
    std::snprintf(time, sizeof(time), "%02u:%02u:%02u.%03u ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    std::cout << (time + text + '\n') << std::flush;
}

// Lowers the level that is sent, for first runs into speakers at unknown volume.
class QuieterSource final : public AudioSource {
public:
    QuieterSource(AudioSource &source, uint32_t percent)
        : source_(source), percent_(static_cast<int32_t>(percent)) {}
    void render(uint64_t first_frame, PcmPacket &packet) override {
        source_.render(first_frame, packet);
        for (int16_t &sample : packet) {
            sample = static_cast<int16_t>(sample * percent_ / 100);
        }
    }

private:
    AudioSource &source_;
    int32_t percent_;
};

// Prints what changed each second, so a problem can be placed in time.
class Monitor {
public:
    Monitor(std::function<StreamStats()> stats, const LoopbackSource *capture, MicrophoneFeeder *microphone)
        : thread_([this, stats = std::move(stats), capture, microphone] { run(stats, capture, microphone); }) {}
    ~Monitor() {
        {
            const std::lock_guard lock(mutex_);
            done_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

private:
    void run(const std::function<StreamStats()> &stats, const LoopbackSource *capture,
             MicrophoneFeeder *microphone) {
        StreamStats sent = stats();
        CaptureStats captured = capture == nullptr ? CaptureStats{} : capture->stats();
        MicrophoneStats heard = microphone == nullptr ? MicrophoneStats{} : microphone->stats();
        std::unique_lock lock(mutex_);
        for (int second = 1; !wake_.wait_for(lock, std::chrono::seconds(1), [&] { return done_; }); ++second) {
            const StreamStats now = stats();
            std::string line = std::to_string(second) + " s: sent " + std::to_string(now.packets_sent - sent.packets_sent) +
                               ", skipped " + std::to_string(now.packets_skipped - sent.packets_skipped);
            if (now.rekeys != sent.rekeys) {
                line += ", media keys replaced";
            }
            sent = now;
            if (capture != nullptr) {
                const CaptureStats current = capture->stats();
                line += ", captured " + std::to_string(current.frames_captured - captured.frames_captured) +
                        " (sound " + std::to_string(current.frames_with_sound - captured.frames_with_sound) +
                        "), queued " + std::to_string(current.frames_queued) + ", gaps " +
                        std::to_string(current.gaps - captured.gaps) + ", corrections " +
                        std::to_string(current.adjusted_packets - captured.adjusted_packets) + ", dropped " +
                        std::to_string(current.frames_dropped - captured.frames_dropped);
                captured = current;
            }
            if (microphone != nullptr && microphone->recording() != 0u) {
                const MicrophoneStats current = microphone->stats();
                line += "; microphone received " + std::to_string(current.received - heard.received) + ", late " +
                        std::to_string(current.stale - heard.stale) + ", early " +
                        std::to_string(current.early - heard.early) + ", concealed " +
                        std::to_string(current.concealed - heard.concealed) + ", corrections " +
                        std::to_string(current.corrections - heard.corrections) + ", queued " +
                        std::to_string(current.buffered_frames) + ", peak " + std::to_string(microphone->take_peak());
                heard = current;
            }
            print_line(line);
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    bool done_ = false;
    std::thread thread_;
};

BOOL WINAPI on_console_event(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) {
        return FALSE;
    }
    stop_requested = true;
    return TRUE;
}

void print_usage() {
    std::cerr << "usage: GhostMediaStreamClient --connect <ipv4> <port> [--phase3-test]\n"
                 "           [--source tone|system] [--seconds <1..86400>] [--udp-port <1..65535>]\n"
                 "           [--playout-target-ms <15..120>] [--volume <0..100>] [--rekey-seconds <20..1680>]\n"
                 "           [--microphone] [--monitor]\n"
                 "Without --seconds it runs until Ctrl+C and reconnects whenever the stream ends.\n"
                 "--volume scales the samples that are sent, in percent.\n"
                 "--rekey-seconds replaces the media keys more often than every 28 minutes, for tests.\n"
                 "--microphone feeds the Mac's microphone to Microphone (GhostMedia) while an app\n"
                 "records from it, if the Mac allows that.\n"
                 "--monitor prints a line of statistics every second.\n"
                 "--playout-target-ms sets the receiver's buffer; larger rides out more network delay.\n"
                 "--source system sends what this PC is playing; the default is a 440 Hz tone.\n"
                 "It connects to the Mac paired with GhostMediaPair. --phase3-test uses public lab\n"
                 "identities instead; use it only on a private network.\n";
}

uint32_t parse_number(std::string_view text, uint32_t minimum, uint32_t maximum) {
    uint32_t value = 0u;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || value < minimum ||
        value > maximum) {
        throw std::invalid_argument("invalid number: " + std::string(text));
    }
    return value;
}

// Stops the stream soon after the pairing is removed or replaced.
class PairingWatch {
public:
    PairingWatch(const PairingStore &store, const SpkiDigest &server)
        : thread_([this, &store, server] {
              std::unique_lock lock(mutex_);
              while (!wake_.wait_for(lock, std::chrono::seconds(1), [&] { return done_; })) {
                  try {
                      if (store.may_connect(server)) {
                          continue;
                      }
                  } catch (const std::exception &error) {
                      std::cerr << (std::string("error: ") + error.what() + '\n');
                  }
                  revoked = true;
                  stop_requested = true;
                  return;
              }
          }) {}
    ~PairingWatch() {
        {
            const std::lock_guard lock(mutex_);
            done_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

    std::atomic<bool> revoked{false};

private:
    std::mutex mutex_;
    std::condition_variable wake_;
    bool done_ = false;
    std::thread thread_;
};

RuntimeIdentity make_test_identity(const std::array<uint8_t, 32> &private_key) {
    gm_runtime_identity *identity = nullptr;
    if (gm_runtime_identity_renew_raw_ed25519(gm_bytes{private_key.data(), private_key.size()}, &identity) !=
        GM_OK) {
        throw std::runtime_error("could not create a test identity");
    }
    return RuntimeIdentity(identity);
}

}

int main(int argument_count, char **arguments) {
    StreamConfig config;
    std::chrono::seconds duration{0};
    bool phase3_test = false;
    bool system_audio = false;
    bool monitor = false;
    bool use_microphone = false;
    uint32_t volume_percent = 100u;
    try {
        for (int index = 1; index < argument_count; ++index) {
            const std::string_view argument = arguments[index];
            const int remaining = argument_count - index - 1;
            if (argument == "--phase3-test") {
                phase3_test = true;
            } else if (argument == "--volume" && remaining >= 1) {
                volume_percent = parse_number(arguments[++index], 0u, 100u);
            } else if (argument == "--microphone") {
                use_microphone = true;
            } else if (argument == "--monitor") {
                monitor = true;
            } else if (argument == "--connect" && remaining >= 2) {
                config.host = arguments[++index];
                config.port = static_cast<uint16_t>(parse_number(arguments[++index], 1u, 65535u));
            } else if (argument == "--source" && remaining >= 1) {
                const std::string_view source = arguments[++index];
                if (source != "tone" && source != "system") {
                    throw std::invalid_argument("--source must be tone or system");
                }
                system_audio = source == "system";
            } else if (argument == "--seconds" && remaining >= 1) {
                duration = std::chrono::seconds(parse_number(arguments[++index], 1u, 86'400u));
            } else if (argument == "--playout-target-ms" && remaining >= 1) {
                config.playout_target_ms = static_cast<uint16_t>(parse_number(arguments[++index], 15u, 120u));
            } else if (argument == "--rekey-seconds" && remaining >= 1) {
                config.rekey_interval = std::chrono::seconds(parse_number(arguments[++index], 20u, 1680u));
            } else if (argument == "--udp-port" && remaining >= 1) {
                config.udp_port = static_cast<uint16_t>(parse_number(arguments[++index], 1u, 65535u));
            } else {
                throw std::invalid_argument("unknown or incomplete argument: " + std::string(argument));
            }
        }
        if (config.host.empty()) {
            throw std::invalid_argument("--connect is required");
        }
    } catch (const std::invalid_argument &error) {
        std::cerr << "error: " << error.what() << '\n';
        print_usage();
        return 2;
    }

    int exit_code = 0;
    std::unique_ptr<LoopbackSource> system;
    StreamStats stats;
    const auto log = [](const std::string &message) { print_line(message); };
    try {
        const PairingStore store = PairingStore::for_current_user();
        RuntimeIdentity client;
        std::unique_ptr<PairingWatch> pairing;
        if (phase3_test) {
            client = make_test_identity(kPhase3WindowsPrivateKey);
            config.server_digest = identity_digest(make_test_identity(kPhase3ApplePrivateKey).get());
            config.expected_server_id = kPhase3ServerId;
        } else {
            const std::optional<PairedServer> server = store.server();
            if (!server || !store.may_connect(server->digest)) {
                throw std::runtime_error("this PC isn't paired with a Mac yet; run GhostMediaPair");
            }
            client = store.load_or_create_identity();
            config.server_digest = server->digest;
            config.accept_server_id = [&store, digest = server->digest](const std::string &server_id) {
                return store.accept_server_id(digest, server_id);
            };
            pairing = std::make_unique<PairingWatch>(store, server->digest);
        }
        config.identity = client.get();
        SetConsoleCtrlHandler(on_console_event, TRUE);

        // Opened first, so the stream doesn't begin with silence while the device starts.
        if (system_audio) {
            system = std::make_unique<LoopbackSource>(log);
        }
        std::unique_ptr<MicrophoneFeeder> microphone;
        if (use_microphone) {
            microphone = std::make_unique<MicrophoneFeeder>([] { return std::make_unique<MicrophoneDevice>(); },
                                                            config.playout_target_ms, log);
            config.microphone = microphone.get();
        }
        ToneSource tone;
        QuieterSource source(system_audio ? static_cast<AudioSource &>(*system) : tone, volume_percent);
        const std::string started = std::string("streaming ") + (system_audio ? "system audio" : "a 440 Hz tone") +
                                    "; press Ctrl+C to stop";
        const auto stream = [&](const auto &streamer, const auto &run) {
            const auto read = [&streamer] { return streamer.stats(); };
            try {
                const std::unique_ptr<Monitor> statistics =
                    monitor ? std::make_unique<Monitor>(read, system.get(), microphone.get()) : nullptr;
                run();
            } catch (...) {
                stats = read();
                throw;
            }
            stats = read();
        };
        if (duration.count() > 0) {
            StreamSession session(config, log);
            session.connect();
            log(started);
            stream(session, [&] { session.run(source, stop_requested, duration); });
        } else {
            StreamSupervisor supervisor(config, log);
            log(started);
            stream(supervisor, [&] { supervisor.run(source, stop_requested); });
        }
        if (pairing && pairing->revoked) {
            throw std::runtime_error("the pairing was removed or replaced");
        }
    } catch (const std::exception &error) {
        std::cerr << "error: " << error.what() << '\n';
        exit_code = 1;
    }
    if (stats.packets_sent != 0u) {
        std::cout << "packets sent: " << stats.packets_sent << ", skipped as stale: " << stats.packets_skipped
                  << ", failed sends: " << stats.send_failures << ", restarts: " << stats.restarts
                  << ", key changes: " << stats.rekeys << '\n'
                  << "path checks answered: " << stats.paths_validated
                  << ", feedback packets: " << stats.feedback_received << '\n'
                  << "latest packet: " << stats.max_late_us / 1000.0 << " ms late, " << stats.late_over_2ms
                  << " more than 2 ms late\n";
    }
    if (system) {
        const CaptureStats captured = system->stats();
        std::cout << "captured frames: " << captured.frames_captured << ", dropped: " << captured.frames_dropped
                  << ", gaps: " << captured.gaps << ", silent packets: " << captured.silent_packets << ", drift corrections: "
                  << captured.adjusted_packets << '\n';
    }
    return exit_code;
}
