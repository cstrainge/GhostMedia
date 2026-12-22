#pragma once

#include "media_crypto.h"

#include <ghostmedia/gm_runtime.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace ghostmedia::win {

// What it takes to open a stream's own TLS connection (docs/03 sections 4.7 and 4.8).
struct AttachTarget {
    std::string host;
    uint16_t port = 0u;
    const gm_runtime_identity *identity = nullptr;
    SpkiDigest server_digest{};
    SessionId session_id{};
    uint32_t stream_id = 0u;
    std::string token; // Hex. Never log it.
    uint32_t silence_ms = 3'000u; // How long to wait for anything from the server.
};

// An authenticated connection, before the attach message.
class AttachedLink {
public:
    // Throws if it cannot be opened. A send buffer size also makes small messages leave at
    // once; 0 keeps the system's behaviour.
    explicit AttachedLink(const AttachTarget &target, uint32_t send_buffer_bytes = 0u);

    gm_runtime_tls_session *tls() const { return tls_.get(); }

private:
    struct Destroy {
        void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
        void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
    };
    std::unique_ptr<gm_runtime_tcp_socket, Destroy> tcp_;
    std::unique_ptr<gm_runtime_tls_session, Destroy> tls_; // Destroyed before tcp_.
};

std::array<uint8_t, 32> decode_attach_token(const std::string &hex);

}
