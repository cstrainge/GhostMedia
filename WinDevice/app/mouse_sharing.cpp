#include "mouse_sharing.h"

namespace ghostmedia::win {

bool MouseSharing::away() const {
    const std::lock_guard lock(mutex_);
    return capture_ && capture_->controlling();
}

void MouseSharing::begin(Send send) {
    MouseCapture::Config config;
    config.edge = GM_INPUT_EDGE_RIGHT;
    config.send = std::move(send);
    config.log = log_;
    auto capture = std::make_unique<MouseCapture>(std::move(config));
    capture->connected(true);
    const std::lock_guard lock(mutex_);
    capture_ = std::move(capture);
}

void MouseSharing::received(const gm_input_message &message) {
    if (capture_) { // Only the connection's thread changes it, and this is that thread.
        capture_->received(message);
    }
}

bool MouseSharing::failed() const { return capture_ && capture_->failed(); }

void MouseSharing::end() {
    std::unique_ptr<MouseCapture> ended;
    {
        const std::lock_guard lock(mutex_);
        ended = std::move(capture_);
    }
    // Its destructor brings the mouse home.
}

}
