#pragma once

#include "signed_group.h"

#include <ghostmedia/gm_runtime.h>

#include <array>
#include <chrono>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>

namespace ghostmedia::win {

struct DestroySocket {
    void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
    void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
};

// An authenticated connection of its own for one stream.
struct AttachedSocket {
    std::unique_ptr<gm_runtime_tcp_socket, DestroySocket> tcp;
    std::unique_ptr<gm_runtime_tls_session, DestroySocket> tls; // Destroyed before tcp.
};

using SessionIdBytes = std::array<uint8_t, GM_SESSION_ID_BYTES>;
using AttachToken = std::array<uint8_t, GM_VIDEO_TOKEN_BYTES>; // Never log one.

// The first message on such a connection. The camera, input and clipboard differ only in how
// it begins.
constexpr size_t kAttachBytes = GM_VIDEO_ATTACH_BYTES;
static_assert(GM_INPUT_ATTACH_BYTES == kAttachBytes && GM_CLIPBOARD_ATTACH_BYTES == kAttachBytes);
struct AttachMessage {
    uint32_t kind = 0u; // gm_group_kind
    uint32_t stream_id = 0u;
    SessionIdBytes session_id{};
    AttachToken token{};
};
std::array<uint8_t, kAttachBytes> encode_attach(const AttachMessage &message);
bool decode_attach(std::span<const uint8_t> bytes, AttachMessage &message);

// The connections that the sessions of this computer wait for. Any thread may call it.
class AttachPoints {
public:
    using Clock = std::chrono::steady_clock;
    // Called at most once, on another thread. It must be quick, and not call back.
    using Take = std::function<void(AttachedSocket)>;

    // Returns a token for one connection within 5 seconds. It replaces the stream's last one.
    AttachToken expect(const MemberKey &peer, uint32_t kind, const SessionIdBytes &session, uint32_t stream, Take take);
    // Afterwards the callback does not run any more, and is not running.
    void forget(const SessionIdBytes &session, uint32_t stream);
    // Hands the connection over if somebody waits for exactly this one.
    bool attach(const MemberKey &peer, const AttachMessage &message, AttachedSocket &&socket);

private:
    struct Waiting {
        MemberKey peer{};
        AttachMessage message;
        Clock::time_point until;
        Take take;
    };
    std::mutex mutex_;
    std::list<Waiting> waiting_;
};

}
