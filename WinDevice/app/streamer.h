#pragma once

#include "desk_keeper.h"
#include "server_browser.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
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
    };

    // save_address is called, on another thread, when the other computer was reached at a new address.
    using SaveAddress = std::function<void(const std::string &host, uint16_t port)>;
    Streamer(std::string host, uint16_t port, SaveAddress save_address, bool share_mouse, bool allow_control,
             bool share_clipboard, DeskKeeper &desk, LogFile &log);
    ~Streamer();
    Streamer(const Streamer &) = delete;
    Streamer &operator=(const Streamer &) = delete;

    Status status() const;

    // Takes effect within a moment, without interrupting the sound.
    void share_mouse(bool shared) { share_mouse_ = shared; }
    void allow_control(bool allowed) { allow_control_ = allowed; }
    void share_clipboard(bool shared) { share_clipboard_ = shared; }

    // Asks it to stop, and returns whether it did so in time.
    bool stop(std::chrono::milliseconds timeout);

private:
    void run();
    void stream_while_paired();
    void set_state(State state);
    void pause(std::chrono::milliseconds length) const;
    ServerAddress address() const;

    ServerAddress address_; // The other computer's last one. Guarded by the mutex.
    const SaveAddress save_address_;
    DeskKeeper &desk_;
    LogFile &log_;
    mutable std::mutex mutex_; // Guards status_.
    Status status_;
    std::atomic<bool> share_mouse_;
    std::atomic<bool> allow_control_;
    std::atomic<bool> share_clipboard_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

}
