#pragma once

#include "microphone_device.h"
#include "microphone_playout.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>

namespace ghostmedia::win {

// Where a session delivers the Mac's microphone. Calls come from the session's threads.
class MicrophoneSink {
public:
    virtual ~MicrophoneSink() = default;
    // Identifies the recording that local apps are making, or 0 if there is none.
    virtual uint64_t recording() const = 0;
    virtual void begin(uint64_t first_timestamp) = 0;
    virtual void end() = 0;
    virtual void packet(uint64_t timestamp, std::span<const uint8_t> payload) = 0;
};

// Feeds the GhostMedia microphone in Windows from its own thread. It keeps working when
// the driver is missing or replaced, and simply reports no recording meanwhile.
class MicrophoneFeeder final : public MicrophoneSink {
public:
    using Open = std::function<std::unique_ptr<MicrophoneOutput>()>;
    using Log = std::function<void(const std::string &)>;

    MicrophoneFeeder(Open open, uint32_t target_ms, Log log);
    ~MicrophoneFeeder() override;
    MicrophoneFeeder(const MicrophoneFeeder &) = delete;
    MicrophoneFeeder &operator=(const MicrophoneFeeder &) = delete;

    uint64_t recording() const override { return recording_; }
    void begin(uint64_t first_timestamp) override;
    void end() override;
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override;

    MicrophoneStats stats() const;
    // Returns the highest sample level since the last call, from 0 to 32768.
    int take_peak() { return peak_.exchange(0); }

private:
    void run();
    void feed(const MicrophoneOutput &output, uint64_t generation);

    const Open open_;
    const Log log_;
    mutable std::mutex mutex_; // Guards playout_.
    MicrophonePlayout playout_;
    std::chrono::steady_clock::time_point began_{}; // Guarded by mutex_, like the next line.
    bool awaiting_first_ = false;
    std::atomic<int> peak_{0};
    std::atomic<uint64_t> recording_{0u};
    std::atomic<bool> closing_{false};
    std::thread thread_;
};

}
