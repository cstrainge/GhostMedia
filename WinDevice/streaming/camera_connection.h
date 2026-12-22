#pragma once

#include "camera_sink.h"
#include "media_crypto.h"

#include <ghostmedia/gm_runtime.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace ghostmedia::win {

// One video connection (docs/04 section 6). It runs on its own thread, so it can never
// delay the sound, and ends by itself when anything is wrong.
class CameraConnection {
public:
    struct Target {
        std::string host;
        uint16_t port = 0u;
        const gm_runtime_identity *identity = nullptr;
        SpkiDigest server_digest{};
        SessionId session_id{};
        uint32_t stream_id = 0u;
        std::string token; // Hex. Never log it.
        uint32_t silence_ms = 3'000u; // How long to wait for anything from the server.
    };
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
