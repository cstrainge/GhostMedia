#pragma once

#include "capture_queue.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

// Captures what the default Windows output device is playing and follows changes
// of default device. Sends silence while nothing plays or no device exists.
// Interim source until the virtual driver exists: the PC's own output still plays.
class LoopbackSource final : public AudioSource {
public:
    using Log = std::function<void(const std::string &)>;

    explicit LoopbackSource(Log log);
    ~LoopbackSource() override;
    LoopbackSource(const LoopbackSource &) = delete;
    LoopbackSource &operator=(const LoopbackSource &) = delete;

    void render(uint64_t first_frame, PcmPacket &packet) override;
    CaptureStats stats() const; // Of render, not of the taps.

    // The same sound for one more stream, at its own pace. Each has to be read by one thread,
    // and may outlive this.
    std::unique_ptr<AudioSource> tap();
    uint64_t tap_frames_dropped() { return taps_.frames_dropped(); }

private:
    void capture_thread();
    void capture_device();
    void push(const float *samples, size_t frames);
    void clear();

    Log log_;
    CaptureQueue queue_;
    CaptureTaps taps_;
    std::string last_problem_;
    void *stop_event_ = nullptr;
    std::thread thread_;
};

}
