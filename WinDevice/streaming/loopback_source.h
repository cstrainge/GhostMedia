#pragma once

#include "capture_queue.h"

#include <functional>
#include <memory>
#include <string>
#include <thread>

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
    CaptureStats stats() const;

private:
    void capture_thread();
    void capture_device();

    Log log_;
    CaptureQueue queue_;
    std::string last_problem_;
    void *stop_event_ = nullptr;
    std::thread thread_;
};

}
