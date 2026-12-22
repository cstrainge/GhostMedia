#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace ghostmedia::win {

// Receives pictures from the GhostMedia app for as long as it exists. Used inside the
// Windows camera service, so it accepts only one fixed size and never waits for the app.
class PictureReader {
public:
    explicit PictureReader(const wchar_t *pipe_name);
    ~PictureReader();
    PictureReader(const PictureReader &) = delete;
    PictureReader &operator=(const PictureReader &) = delete;

    // Waits until there is a picture newer than number or the time has passed. Then copies
    // the newest one as NV12 and updates number. Returns false when the app is gone or has
    // sent nothing for a while; nothing is copied then.
    bool wait_for_picture(uint64_t &number, std::chrono::steady_clock::time_point until, uint8_t *output, long pitch);
    // Ends any wait early.
    void cancel();

private:
    void run();
    bool read(void *pipe, void *output, uint32_t bytes);

    const wchar_t *const pipe_name_;
    void *stop_event_;
    void *read_event_;
    std::mutex mutex_; // Guards everything below except thread_.
    std::condition_variable changed_;
    std::vector<uint8_t> latest_;
    uint64_t number_ = 0u;
    std::chrono::steady_clock::time_point received_{};
    bool cancelled_ = false;
    std::thread thread_;
};

}
