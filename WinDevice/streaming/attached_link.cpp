#include "attached_link.h"

#include <stdexcept>

namespace ghostmedia::win {
namespace {

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

uint8_t hex_digit(char digit) { return static_cast<uint8_t>(digit <= '9' ? digit - '0' : digit - 'a' + 10); }

}

AttachedLink::AttachedLink(const AttachTarget &target, uint32_t send_buffer_bytes) {
    gm_runtime_tcp_socket *opened = nullptr;
    require(gm_runtime_tcp_connect(target.host.c_str(), target.port, target.silence_ms, &opened), "connect");
    tcp_.reset(opened);
    if (send_buffer_bytes != 0u) {
        require(gm_runtime_tcp_set_low_latency(tcp_.get(), send_buffer_bytes), "low latency");
    }
    gm_runtime_tls_session *created = nullptr;
    require(gm_runtime_tls_client_create(tcp_.get(), target.identity,
                                         gm_bytes{target.server_digest.data(), target.server_digest.size()}, &created),
            "TLS setup");
    tls_.reset(created);
    require(gm_runtime_tls_handshake(tls_.get()), "TLS handshake");
}

std::array<uint8_t, 32> decode_attach_token(const std::string &hex) {
    std::array<uint8_t, 32> token{};
    if (hex.size() != token.size() * 2u) {
        throw std::runtime_error("the attach token has the wrong size");
    }
    for (size_t index = 0u; index < token.size(); ++index) {
        token[index] = static_cast<uint8_t>(hex_digit(hex[index * 2u]) << 4u | hex_digit(hex[index * 2u + 1u]));
    }
    return token;
}

}
