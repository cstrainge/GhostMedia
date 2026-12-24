#pragma once

#include "attached_link.h"
#include "camera_sink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace ghostmedia::win {

// Receives video over a connection that is attached already, whoever opened it. Returns soon
// after it is cancelled, and throws when nothing arrives for silence or anything is wrong.
void receive_camera(gm_runtime_tls_session *tls, CameraSink &sink, std::atomic<bool> &needs_keyframe,
                    const std::atomic<bool> &cancelled, std::chrono::milliseconds silence,
                    const std::function<void(const std::string &)> &log);

// One video connection (docs/04 section 6). It runs on its own thread, so it can never
// delay the sound, and ends by itself when anything is wrong.
class CameraConnection {
public:
    using Target = AttachTarget;
    using Log = std::function<void(const std::string &)>;

    CameraConnection(Target target, CameraSink &sink, Log log);
    // Can take silence_ms if the server is not answering.
    ~CameraConnection();
    CameraConnection(const CameraConnection &) = delete;
    CameraConnection &operator=(const CameraConnection &) = delete;

    void cancel() { cancelled_ = true; }
    bool finished() const { return finished_; }
    // Whether decoding is waiting for a keyframe.
    bool needs_keyframe() const { return needs_keyframe_; }

private:
    void run();
    void receive();

    const Target target_;
    CameraSink &sink_;
    const Log log_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> finished_{false};
    std::atomic<bool> needs_keyframe_{false};
    std::thread thread_;
};

}
