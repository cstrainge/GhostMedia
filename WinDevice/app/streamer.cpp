#include "streamer.h"

#include "camera_feeder.h"
#include "mouse_sharing.h"
#include "windows_clipboard.h"
#include "loopback_source.h"
#include "microphone_feeder.h"
#include "pairing_store.h"
#include "stream_supervisor.h"
#include "virtual_camera.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <condition_variable>
#include <cstdio>
#include <exception>
#include <optional>
#include <system_error>
#include <utility>

namespace ghostmedia::win {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr uint16_t kPlayoutTargetMs = 120u; // Rides out ordinary Wi-Fi delays.
// Measured with 14 claps on 2026-12-22: the voice reached an app 111 ms after the picture.
constexpr auto kPictureDelay = milliseconds(110);
constexpr uintmax_t kMaxLogBytes = 2'000'000u;

// Offers the camera to Windows from a thread of its own. That can take seconds, and the
// sound must not wait for it.
class CameraInWindows {
public:
    explicit CameraInWindows(std::function<void(const std::string &)> log)
        : log_(std::move(log)), thread_([this] { run(); }) {}
    ~CameraInWindows() {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }
    CameraInWindows(const CameraInWindows &) = delete;
    CameraInWindows &operator=(const CameraInWindows &) = delete;

private:
    void run() {
        try {
            const VirtualCamera camera;
            log_("GhostMedia camera ready");
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return stop_; });
        } catch (const std::exception &error) {
            log_(std::string("continuing without the camera: ") + error.what());
        }
    }

    const std::function<void(const std::string &)> log_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool stop_ = false;
    std::thread thread_;
};

}

LogFile::LogFile(std::filesystem::path path) : path_(std::move(path)) {
    std::filesystem::create_directories(path_.parent_path());
    open();
}

void LogFile::open() {
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path_, error);
    file_.close();
    file_.clear();
    file_.open(path_, !error && size > kMaxLogBytes ? std::ios::trunc : std::ios::app);
}

void LogFile::write(const std::string &message) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char time[32];
    std::snprintf(time, sizeof(time), "%04u-%02u-%02u %02u:%02u:%02u.%03u ", now.wYear, now.wMonth, now.wDay, now.wHour,
                  now.wMinute, now.wSecond, now.wMilliseconds);
    const std::lock_guard lock(mutex_);
    if (file_.tellp() > static_cast<std::streamoff>(kMaxLogBytes)) {
        open();
    }
    file_ << time << message << std::endl;
}

Streamer::Streamer(std::string host, uint16_t port, SaveAddress save_address, bool share_mouse, bool allow_control,
                   bool share_clipboard, DeskKeeper &desk, LogFile &log)
    : host_(std::move(host)), port_(port), save_address_(std::move(save_address)), desk_(desk), log_(log),
      share_mouse_(share_mouse), allow_control_(allow_control), share_clipboard_(share_clipboard), thread_([this] { run(); }) {}

Streamer::~Streamer() {
    quit_ = true;
    thread_.join();
}

Streamer::Status Streamer::status() const {
    const std::lock_guard lock(mutex_);
    return status_;
}

bool Streamer::stop(milliseconds timeout) {
    quit_ = true;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!finished_ && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(milliseconds(20));
    }
    return finished_;
}

void Streamer::set_state(State state) {
    const std::lock_guard lock(mutex_);
    status_.state = state;
}

void Streamer::pause(milliseconds length) const {
    const auto end = std::chrono::steady_clock::now() + length;
    while (!quit_ && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(milliseconds(50));
    }
}

void Streamer::run() {
    std::string last_problem;
    while (!quit_) {
        try {
            stream_while_paired();
            last_problem.clear();
        } catch (const std::exception &error) {
            set_state(State::failed);
            if (error.what() != last_problem) {
                last_problem = error.what();
                log_.write("error: " + last_problem);
            }
            pause(seconds(5));
        }
    }
    finished_ = true;
}

// Returns when asked to quit, or when the pairing is missing or was removed.
void Streamer::stream_while_paired() {
    const PairingStore store = PairingStore::for_current_user();
    const std::optional<PairedServer> server = store.server();
    if (!server || !store.may_connect(server->digest)) {
        set_state(State::not_paired);
        desk_.close();
        pause(seconds(1));
        return;
    }
    {
        const std::lock_guard lock(mutex_);
        status_ = {State::connecting, server->label, false, false, false, false};
    }

    desk_.open(encode_peer_id(server->digest), server->label);

    const RuntimeIdentity client = store.load_or_create_identity();
    const auto log = [this](const std::string &message) { log_.write(message); };
    StreamConfig config;
    config.host = host_;
    config.port = port_;
    config.playout_target_ms = kPlayoutTargetMs;
    config.identity = client.get();
    config.server_digest = server->digest;
    config.accept_server_id = [&store, digest = server->digest](const std::string &server_id) {
        return store.accept_server_id(digest, server_id);
    };
    LoopbackSource source(log);
    MicrophoneFeeder microphone([] { return std::make_unique<MicrophoneDevice>(); }, kPlayoutTargetMs, log);
    config.microphone = &microphone;
    MouseSharing mouse(share_mouse_, allow_control_, desk_, log);
    config.input = &mouse;
    std::unique_ptr<WindowsClipboard> clipboard;
    try {
        clipboard = std::make_unique<WindowsClipboard>(share_clipboard_, identity_digest(client.get()), log);
        config.clipboard = clipboard.get();
    } catch (const std::exception &error) {
        log(std::string("continuing without the clipboard: ") + error.what());
    }
    // The sound works without the camera, for example before it is installed.
    std::unique_ptr<CameraFeeder> camera;
    std::unique_ptr<CameraInWindows> camera_in_windows;
    try {
        camera = std::make_unique<CameraFeeder>(kPictureDelay, log);
        camera_in_windows = std::make_unique<CameraInWindows>(log);
        config.camera = camera.get();
    } catch (const std::exception &error) {
        log(std::string("continuing without the camera: ") + error.what());
    }
    StreamSupervisor supervisor(config, log);
    supervisor.follow_server([](const std::atomic<bool> &stop) { return find_servers(seconds(3), stop); },
                             [this](const ServerAddress &address) {
                                 if (address != ServerAddress{host_, port_}) {
                                     host_ = address.host;
                                     port_ = address.port;
                                     save_address_(host_, port_);
                                     log_.write("the server's address is now " + host_ + ":" + std::to_string(port_));
                                 }
                             });

    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::thread watcher([&] {
        StreamStats last = supervisor.stats();
        StreamStats minute = last;
        CaptureStats minute_capture = source.stats();
        for (int second = 1; !done; ++second) {
            for (int step = 0; step < 20 && !done && !quit_; ++step) {
                std::this_thread::sleep_for(milliseconds(50));
            }
            bool paired = false;
            try {
                paired = store.may_connect(server->digest);
            } catch (const std::exception &error) {
                log_.write(std::string("error: ") + error.what());
            }
            if (!paired && !stop) {
                log_.write("the pairing was removed or replaced");
            }
            if (!paired || quit_) {
                stop = true;
            }
            const StreamStats now = supervisor.stats();
            {
                const std::lock_guard lock(mutex_);
                status_.state = now.packets_sent != last.packets_sent ? State::streaming : State::connecting;
                status_.microphone_in_use = status_.state == State::streaming && microphone.recording() != 0u;
                status_.camera_in_use = status_.state == State::streaming && config.camera != nullptr && camera->in_use() != 0u;
                status_.mouse_away = mouse.away();
                status_.controlled = mouse.controlled();
            }
            last = now;
            if (second % 60 == 0 && !quit_) {
                const CaptureStats captured = source.stats();
                const uint64_t skipped = now.packets_skipped - minute.packets_skipped;
                const uint64_t failed = now.send_failures - minute.send_failures;
                const uint64_t dropped = captured.frames_dropped - minute_capture.frames_dropped;
                if (skipped != 0u || failed != 0u || dropped != 0u) {
                    log_.write("last minute: skipped packets " + std::to_string(skipped) + ", failed sends " +
                               std::to_string(failed) + ", dropped frames " + std::to_string(dropped));
                }
                minute = now;
                minute_capture = captured;
            }
        }
    });
    struct Joiner {
        std::atomic<bool> &done;
        std::thread &thread;
        ~Joiner() {
            done = true;
            thread.join();
        }
    } joiner{done, watcher};
    supervisor.run(source, stop);
}

}
