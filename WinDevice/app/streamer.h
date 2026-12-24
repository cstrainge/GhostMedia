#pragma once

#include "desk_keeper.h"
#include "membership.h"
#include "server_browser.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <vector>
#include <optional>
#include <string>
#include <thread>

namespace ghostmedia::win {

// Appends timestamped lines to a file, which starts again once it has grown large.
class LogFile {
public:
    explicit LogFile(std::filesystem::path path);
    void write(const std::string &message);
    const std::filesystem::path &path() const { return path_; }

private:
    void open();

    std::filesystem::path path_;
    std::mutex mutex_;
    std::ofstream file_;
};

// Runs this PC as the hub of a group with the paired computer, for as long as it exists: its
// sound goes there, and that computer's microphone and camera come here. It waits for a pairing, and stops within about a second if that is removed.
class Streamer {
public:
    enum class State { connecting, streaming, not_paired, failed };
    struct Status {
        State state = State::connecting;
        std::string server;  // The label from pairing.
        bool microphone_in_use = false;
        bool camera_in_use = false;
        bool mouse_away = false; // On the other computer.
        bool controlled = false; // By the other computer.
        uint64_t lost_frames = 0u; // Of sound, on this PC, since the pairing was last taken up.
    };

    // save_address is called, on another thread, when the other computer was reached at a new address.
    using SaveAddress = std::function<void(const std::string &host, uint16_t port)>;
    // What the switches of 0.2 said. They become routes once, and then forget is called.
    struct OldChoices {
        bool any = false;
        bool share_mouse = false;
        bool allow_control = false;
        bool share_clipboard = false;
        std::function<void()> forget;
    };
    // What the user of this PC has stopped here, whatever the routes say.
    struct Stops {
        bool sound = false;
        bool control = false; // Being controlled.
        bool clipboard = false;
    };
    Streamer(std::string host, uint16_t port, SaveAddress save_address, OldChoices old, Stops stops, DeskKeeper &desk, LogFile &log);
    ~Streamer();
    Streamer(const Streamer &) = delete;
    Streamer &operator=(const Streamer &) = delete;

    Status status() const;

    // Takes effect within a moment, without interrupting anything else.
    void stop_sound(bool stopped) { sound_stopped_ = stopped; }
    void stop_control(bool stopped) { allow_control_ = !stopped; }
    void stop_clipboard(bool stopped) { share_clipboard_ = !stopped; }

    // For the routing screen. There is no view without a pairing.
    std::optional<Membership::View> group() const;
    gm_status apply(const SignedGroup::Ptr &seen, const gm_route_edit &edit, const std::vector<gm_group_route> &moved);
    gm_status erase(const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes);

    // Asks it to stop, and returns whether it did so in time.
    bool stop(std::chrono::milliseconds timeout);

private:
    void run();
    void stream_while_paired();
    void set_state(State state);
    void pause(std::chrono::milliseconds length) const;
    ServerAddress address() const;
    gm_status edit(const std::function<gm_status(Membership &)> &change);

    ServerAddress address_; // The other computer's last one. Guarded by the mutex.
    const SaveAddress save_address_;
    DeskKeeper &desk_;
    LogFile &log_;
    mutable std::mutex mutex_; // Guards status_.
    Status status_;
    const OldChoices old_;
    mutable std::mutex member_mutex_; // Guards the pointer, and keeps what it points to while it is used.
    Membership *member_ = nullptr;
    std::atomic<bool> sound_stopped_;
    std::atomic<bool> allow_control_;
    std::atomic<bool> share_clipboard_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

}
