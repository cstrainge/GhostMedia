#include "camera_connection.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

// Describes the video for the log, once a minute and when the connection ends.
class Report {
public:
    explicit Report(const CameraConnection::Log &log) : log_(log) {}
    ~Report() { write(); }
    Report(const Report &) = delete;
    Report &operator=(const Report &) = delete;

    void frame(uint64_t capture_time_us, size_t bytes) {
        const auto now = Clock::now();
        if (last_time_ != 0u) {
            capture_gap_ = std::max(capture_gap_, capture_time_us - last_time_);
            arrival_gap_ = std::max(arrival_gap_, now - last_arrival_);
        }
        last_time_ = capture_time_us;
        last_arrival_ = now;
        ++frames_;
        bytes_ += bytes;
        if (now - began_ >= std::chrono::minutes(1)) {
            write();
        }
    }
    void failed() { ++failures_; }
    void discarded() { ++discarded_; }

private:
    void write() {
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - began_).count();
        if (frames_ != 0u && seconds > 0.0) {
            char text[256];
            std::snprintf(text, sizeof(text),
                          "camera: %llu frames in %.1f s, %.2f Mbit/s, longest gap %llu ms captured and %lld ms arriving, "
                          "%llu undecodable, %llu discarded",
                          static_cast<unsigned long long>(frames_), seconds, static_cast<double>(bytes_) * 8e-6 / seconds,
                          static_cast<unsigned long long>(capture_gap_ / 1000u),
                          static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(arrival_gap_).count()),
                          static_cast<unsigned long long>(failures_), static_cast<unsigned long long>(discarded_));
            log_(text);
        }
        began_ = now;
        frames_ = bytes_ = capture_gap_ = failures_ = discarded_ = 0u;
        arrival_gap_ = {};
    }

    const CameraConnection::Log &log_;
    Clock::time_point began_ = Clock::now();
    Clock::time_point last_arrival_{};
    Clock::duration arrival_gap_{};
    uint64_t last_time_ = 0u;
    uint64_t capture_gap_ = 0u;
    uint64_t frames_ = 0u;
    uint64_t bytes_ = 0u;
    uint64_t failures_ = 0u;
    uint64_t discarded_ = 0u;
};

}

void receive_camera(gm_runtime_tls_session *tls, CameraSink &sink, std::atomic<bool> &needs_keyframe,
                    const std::atomic<bool> &cancelled, std::chrono::milliseconds silence,
                    const std::function<void(const std::string &)> &log) {
    const auto began = Clock::now();
    auto last_arrival = began;
    // Returns false if it was cancelled.
    const auto receive = [&](std::span<uint8_t> into) {
        size_t done = 0u;
        while (done < into.size() && !cancelled) {
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(tls, 50u, gm_mut_bytes{into.data() + done, into.size() - done}, &count), "receive");
            const auto now = Clock::now();
            if (count != 0u) {
                last_arrival = now;
            } else if (now - last_arrival > silence) {
                throw std::runtime_error("no video arrived");
            }
            done += count;
        }
        return !cancelled.load();
    };
    struct Delivery {
        explicit Delivery(CameraSink &camera) : sink(camera) { sink.begin(); }
        ~Delivery() { sink.end(); }
        CameraSink &sink;
    };
    std::unique_ptr<Delivery> delivery;
    Report report(log);
    std::vector<uint8_t> payload;
    uint64_t last_time = 0u;
    while (!cancelled) {
        std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> bytes{};
        if (!receive(bytes)) {
            return;
        }
        gm_video_frame_header header{};
        header.struct_size = sizeof(header);
        require(gm_video_decode_frame_header(gm_bytes{bytes.data(), bytes.size()}, delivery ? 0u : 1u, &header),
                "reading a frame header");
        if (delivery && header.capture_time_us <= last_time) {
            throw std::runtime_error("the capture time did not increase");
        }
        last_time = header.capture_time_us;
        payload.resize(header.payload_length);
        if (!receive(payload)) {
            return;
        }
        if (!delivery) {
            delivery = std::make_unique<Delivery>(sink);
            log("first camera frame after " +
                 std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()) + " ms");
        }
        report.frame(header.capture_time_us, bytes.size() + payload.size());
        if (needs_keyframe && (header.flags & GM_VIDEO_FRAME_KEYFRAME) == 0u) {
            report.discarded();
            continue;
        }
        needs_keyframe = !sink.frame(payload);
        if (needs_keyframe) {
            report.failed();
        }
    }
}

CameraConnection::CameraConnection(Target target, CameraSink &sink, Log log)
    : target_(std::move(target)), sink_(sink), log_(std::move(log)), thread_([this] { run(); }) {}

CameraConnection::~CameraConnection() {
    cancel();
    thread_.join();
}

void CameraConnection::run() {
    try {
        receive();
    } catch (const std::exception &error) {
        if (!cancelled_) {
            log_(std::string("the camera's connection ended: ") + error.what());
        }
    }
    finished_ = true;
}

void CameraConnection::receive() {
    const AttachedLink link(target_);
    gm_video_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = target_.stream_id;
    std::memcpy(attach.session_id, target_.session_id.data(), sizeof(attach.session_id));
    const auto token = decode_attach_token(target_.token);
    static_assert(sizeof(attach.token) == sizeof(token));
    std::memcpy(attach.token, token.data(), token.size());
    std::array<uint8_t, GM_VIDEO_ATTACH_BYTES> hello{};
    require(gm_video_encode_attach(&attach, gm_mut_bytes{hello.data(), hello.size()}), "attach");
    require(gm_runtime_tls_send_all(link.tls(), gm_bytes{hello.data(), hello.size()}), "attach");

    receive_camera(link.tls(), sink_, needs_keyframe_, cancelled_, std::chrono::milliseconds(target_.silence_ms), log_);
}

}
