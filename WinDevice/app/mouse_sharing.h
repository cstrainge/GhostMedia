#pragma once

#include "input_endpoint.h"
#include "mouse_capture.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace ghostmedia::win {

// Shares this PC's mouse through its right edge while the user has that switched on. The
// mouse is watched only while the other computer is connected.
class MouseSharing final : public InputEndpoint {
public:
    using Log = std::function<void(const std::string &)>;

    explicit MouseSharing(const std::atomic<bool> &enabled, Log log) : enabled_(enabled), log_(std::move(log)) {}

    bool away() const;

    bool enabled() const override { return enabled_; }
    void begin(Send send) override;
    void received(const gm_input_message &message) override;
    bool failed() const override;
    void end() override;

private:
    const std::atomic<bool> &enabled_;
    const Log log_;
    mutable std::mutex mutex_; // Guards the pointer, for away().
    std::unique_ptr<MouseCapture> capture_;
};

}
