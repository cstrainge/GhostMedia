#pragma once

#include "desk.h"
#include "input_source.h"

#include <atomic>
#include <functional>
#include <optional>
#include <variant>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

// Watches this computer's mouse and drives an InputSource with it. It listens to the keyboard
// only while the mouse is on the other computer. Everything happens on
// one thread that never waits for the network, so the mouse always comes home in time.
class MouseCapture {
public:
    struct Config {
        bool is_client = true;
        std::optional<gm_desk_place> place; // How the computers stand, if a user has arranged them.
        // The other computer's monitors, or none yet, and the place in use. Called on the capture
        // thread whenever they may have changed.
        std::function<void(const std::vector<gm_monitor> &, const std::optional<gm_desk_place> &)> desk_changed;
        InputSourceTuning tuning{};
        // Called on the capture thread, so it must only queue the message.
        std::function<void(const std::variant<gm_input_message, gm_desk_message> &)> send;
        std::function<void(const std::string &)> log;
        // For tests: handle only injected events that carry this, and leave the real mouse alone.
        uintptr_t only_tag = 0u;
        // For tests: say where the pointer is instead of asking Windows.
        std::function<InputSource::Pointer()> pointer;
    };

    // Throws if Windows does not allow it.
    explicit MouseCapture(Config config);
    ~MouseCapture();
    MouseCapture(const MouseCapture &) = delete;
    MouseCapture &operator=(const MouseCapture &) = delete;

    // From any thread. Without a connection the mouse stays here.
    void connected(bool connected);
    void received(const std::variant<gm_input_message, gm_desk_message> &item);
    void arrange(const gm_desk_place &place); // The user moved the other computer.
    void release(InputSource::End reason);
    bool controlling() const { return controlling_; }
    // True after the other computer broke the protocol. Close the connection.
    bool failed() const { return failed_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> controlling_{false};
    std::atomic<bool> failed_{false};
};

}
