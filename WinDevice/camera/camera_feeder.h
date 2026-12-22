#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

class VideoDecoder;

// Where a session delivers the Mac's camera.
class CameraSink {
public:
    virtual ~CameraSink() = default;
    // Identifies the current use of the camera by local apps, or 0 if there is none.
    virtual uint64_t in_use() const = 0;
    // The rest is called by one thread at a time. begin() precedes the first frame of
    // each connection, which is a keyframe.
    virtual void begin() = 0;
    // Returns false if the frame could not be decoded, so that a keyframe is needed.
    // Throws if the video is not what was agreed.
    virtual bool frame(std::span<const uint8_t> access_unit) = 0;
    virtual void end() = 0;
};

// Decodes the Mac's video and passes the pictures to the GhostMedia camera in Windows.
class CameraFeeder final : public CameraSink {
public:
    using Log = std::function<void(const std::string &)>;

    // The camera source connects to pipe_name. Tests use another name than the default.
    explicit CameraFeeder(Log log);
    CameraFeeder(std::wstring pipe_name, Log log);
    ~CameraFeeder() override;
    CameraFeeder(const CameraFeeder &) = delete;
    CameraFeeder &operator=(const CameraFeeder &) = delete;

    uint64_t in_use() const override { return in_use_; }
    void begin() override;
    bool frame(std::span<const uint8_t> access_unit) override;
    void end() override;

    // Passes on one NV12 picture without padding.
    void show(std::vector<uint8_t> picture);
    uint64_t pictures_shown() const { return shown_; }

private:
    void serve();
    void serve_client(void *pipe, void *io_event);
    bool write(void *pipe, void *io_event, const void *data, uint32_t bytes);
    void count_client(int change);

    const std::wstring pipe_name_;
    const Log log_;
    std::unique_ptr<VideoDecoder> decoder_;
    void *stop_event_;
    std::atomic<uint64_t> in_use_{0u};
    std::atomic<uint64_t> shown_{0u};

    std::mutex mutex_; // Guards everything below except threads_.
    std::condition_variable changed_;
    std::shared_ptr<const std::vector<uint8_t>> latest_;
    uint64_t number_ = 0u;
    int clients_ = 0;
    uint64_t uses_ = 0u;
    bool closing_ = false;
    bool problem_logged_ = false;
    std::vector<std::thread> threads_;
};

}
