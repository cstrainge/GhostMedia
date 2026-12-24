#include "media_crypto.h"

#include <cstring>
#include <stdexcept>
#include <string>

namespace ghostmedia::win {
namespace {

void require_ok(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

uint8_t hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return static_cast<uint8_t>(character - '0');
    }
    if (character >= 'a' && character <= 'f') {
        return static_cast<uint8_t>(character - 'a' + 10);
    }
    throw std::runtime_error("session_id is not lowercase hexadecimal");
}

}

SessionId decode_session_id(std::string_view hex) {
    if (hex.size() != GM_CONTROL_SESSION_ID_HEX_BYTES) {
        throw std::runtime_error("session_id has the wrong length");
    }
    SessionId id{};
    for (size_t index = 0u; index < id.size(); ++index) {
        id[index] = static_cast<uint8_t>((hex_value(hex[index * 2u]) << 4u) |
                                         hex_value(hex[index * 2u + 1u]));
    }
    return id;
}

gm_directional_keys derive_stream_keys(gm_runtime_tls_session *tls, const SessionId &session_id,
                                       uint32_t stream_id, uint32_t direction, uint32_t key_epoch,
                                       const SpkiDigest &sender, const SpkiDigest &receiver, bool members) {
    gm_crypto_exporter_context_input input{};
    input.struct_size = sizeof(input);
    input.abi_version = GM_ABI_VERSION;
    input.stream_id = stream_id;
    input.direction = direction;
    input.key_epoch = key_epoch;
    std::memcpy(input.session_id, session_id.data(), session_id.size());
    std::memcpy(input.sender_spki_digest, sender.data(), sender.size());
    std::memcpy(input.receiver_spki_digest, receiver.data(), receiver.size());

    std::array<uint8_t, GM_TLS_EXPORTER_CONTEXT_BYTES> context{};
    size_t written = 0u;
    require_ok((members ? gm_member_exporter_context : gm_crypto_build_exporter_context)(
                   &input, gm_mut_bytes{context.data(), context.size()}, &written),
               "exporter context");
    std::array<uint8_t, GM_TLS_EXPORTER_OUTPUT_BYTES> output{};
    require_ok(gm_runtime_tls_export(tls, gm_bytes{context.data(), written},
                                     gm_mut_bytes{output.data(), output.size()}),
               "TLS exporter");
    gm_directional_keys keys{};
    keys.struct_size = sizeof(keys);
    require_ok(gm_crypto_split_exporter_output(gm_bytes{output.data(), output.size()}, &keys),
               "exporter key split");
    return keys;
}

std::vector<uint8_t> seal_datagram(gm_media_header header, gm_bytes payload, const uint8_t *key) {
    header.struct_size = sizeof(header);
    header.abi_version = GM_ABI_VERSION;
    header.payload_length = static_cast<uint32_t>(payload.size);

    std::vector<uint8_t> datagram(GM_MEDIA_HEADER_BYTES + payload.size + GM_MEDIA_TAG_BYTES);
    size_t written = 0u;
    require_ok(gm_media_encode_header(
                   &header, gm_mut_bytes{datagram.data(), GM_MEDIA_HEADER_BYTES}, &written),
               "media header");
    std::array<uint8_t, GM_MEDIA_NONCE_BYTES> nonce{};
    require_ok(gm_media_build_nonce(header.key_epoch, header.sequence,
                                    gm_mut_bytes{nonce.data(), nonce.size()}),
               "media nonce");
    uint8_t *ciphertext = datagram.data() + GM_MEDIA_HEADER_BYTES;
    require_ok(gm_runtime_aes256_gcm_encrypt(
                   gm_bytes{key, GM_CRYPTO_KEY_BYTES}, gm_bytes{nonce.data(), nonce.size()},
                   gm_bytes{datagram.data(), GM_MEDIA_HEADER_BYTES}, payload,
                   gm_mut_bytes{ciphertext, payload.size},
                   gm_mut_bytes{ciphertext + payload.size, GM_MEDIA_TAG_BYTES}),
               "media encryption");
    return datagram;
}

bool open_datagram(gm_bytes datagram, const gm_media_header &header, const uint8_t *key,
                   std::vector<uint8_t> &payload) {
    if (datagram.size != GM_MEDIA_HEADER_BYTES + header.payload_length + GM_MEDIA_TAG_BYTES) {
        return false;
    }
    std::array<uint8_t, GM_MEDIA_NONCE_BYTES> nonce{};
    if (gm_media_build_nonce(header.key_epoch, header.sequence,
                             gm_mut_bytes{nonce.data(), nonce.size()}) != GM_OK) {
        return false;
    }
    payload.resize(header.payload_length);
    const uint8_t *ciphertext = datagram.data + GM_MEDIA_HEADER_BYTES;
    return gm_runtime_aes256_gcm_decrypt(
               gm_bytes{key, GM_CRYPTO_KEY_BYTES}, gm_bytes{nonce.data(), nonce.size()},
               gm_bytes{datagram.data, GM_MEDIA_HEADER_BYTES},
               gm_bytes{ciphertext, header.payload_length},
               gm_bytes{ciphertext + header.payload_length, GM_MEDIA_TAG_BYTES},
               gm_mut_bytes{payload.data(), payload.size()}) == GM_OK;
}

}
