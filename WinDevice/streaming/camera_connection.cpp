#include "camera_connection.h"

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;

struct Destroy {
    void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
    void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
};

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

uint8_t hex_digit(char digit) { return static_cast<uint8_t>(digit <= '9' ? digit - '0' : digit - 'a' + 10); }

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
    const auto began = Clock::now();
    gm_runtime_tcp_socket *opened = nullptr;
    require(gm_runtime_tcp_connect(target_.host.c_str(), target_.port, target_.silence_ms, &opened), "connect");
    const std::unique_ptr<gm_runtime_tcp_socket, Destroy> tcp(opened);
    gm_runtime_tls_session *created = nullptr;
    require(gm_runtime_tls_client_create(tcp.get(), target_.identity,
                                         gm_bytes{target_.server_digest.data(), target_.server_digest.size()}, &created),
            "TLS setup");
    const std::unique_ptr<gm_runtime_tls_session, Destroy> tls(created); // Destroyed before tcp.
    require(gm_runtime_tls_handshake(tls.get()), "TLS handshake");

    gm_video_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = target_.stream_id;
    std::memcpy(attach.session_id, target_.session_id.data(), sizeof(attach.session_id));
    if (target_.token.size() != GM_VIDEO_TOKEN_HEX_BYTES) {
        throw std::runtime_error("the attach token has the wrong size");
    }
    for (size_t index = 0u; index < sizeof(attach.token); ++index) {
        attach.token[index] = static_cast<uint8_t>(hex_digit(target_.token[index * 2u]) << 4u |
                                                   hex_digit(target_.token[index * 2u + 1u]));
    }
    std::array<uint8_t, GM_VIDEO_ATTACH_BYTES> hello{};
    require(gm_video_encode_attach(&attach, gm_mut_bytes{hello.data(), hello.size()}), "attach");
    require(gm_runtime_tls_send_all(tls.get(), gm_bytes{hello.data(), hello.size()}), "attach");

    struct Delivery {
        explicit Delivery(CameraSink &camera) : sink(camera) { sink.begin(); }
        ~Delivery() { sink.end(); }
        CameraSink &sink;
    };
    std::unique_ptr<Delivery> delivery;
    std::vector<uint8_t> payload;
    uint64_t last_time = 0u;
    while (!cancelled_) {
        std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> bytes{};
        require(gm_runtime_tls_receive_exact(tls.get(), gm_mut_bytes{bytes.data(), bytes.size()}), "receive");
        gm_video_frame_header header{};
        header.struct_size = sizeof(header);
        require(gm_video_decode_frame_header(gm_bytes{bytes.data(), bytes.size()}, delivery ? 0u : 1u, &header),
                "reading a frame header");
        if (delivery && header.capture_time_us <= last_time) {
            throw std::runtime_error("the capture time did not increase");
        }
        last_time = header.capture_time_us;
        payload.resize(header.payload_length);
        require(gm_runtime_tls_receive_exact(tls.get(), gm_mut_bytes{payload.data(), payload.size()}), "receive");
        if (cancelled_) {
            return;
        }
        if (!delivery) {
            delivery = std::make_unique<Delivery>(sink_);
            log_("first camera frame after " +
                 std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()) + " ms");
        }
        if (needs_keyframe_ && (header.flags & GM_VIDEO_FRAME_KEYFRAME) == 0u) {
            continue;
        }
        needs_keyframe_ = !sink_.frame(payload);
    }
}

}
