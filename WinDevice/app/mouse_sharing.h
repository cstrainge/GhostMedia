#pragma once

#include "desk_keeper.h"
#include "input_endpoint.h"
#include "mouse_capture.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace ghostmedia::win {

// Shares this PC's mouse and keyboard with the computer beside it, and lets that computer
// control this one, each while the group has a route for it and, for the second, the user here
// has not stopped it. The mouse is watched only while the other computer is connected.
class MouseSharing final : public InputEndpoint {
public:
    using Log = std::function<void(const std::string &)>;

    MouseSharing(const std::atomic<bool> &allow_control, DeskKeeper &desk, Log log)
        : allow_control_(allow_control), desk_(desk), log_(std::move(log)) {}

    bool away() const;
    bool controlled() const; // By the other computer.

    bool enabled() const override { return true; } // The routes decide.
    bool allows_control() const override { return allow_control_; }
    void begin(const InputPeer &peer, Send send) override;
    void received(const InputItem &item) override;
    bool failed() const override;
    void end() override;

private:
    const std::atomic<bool> &allow_control_;
    DeskKeeper &desk_;
    const Log log_;
    ReleaseGuard guard_; // Used by the capture thread, and before there is one.
    mutable std::mutex mutex_; // Guards the pointer, for away() and controlled().
    std::unique_ptr<MouseCapture> capture_;
    bool guard_failed_ = false;

    bool may_be_controlled();
};

}
