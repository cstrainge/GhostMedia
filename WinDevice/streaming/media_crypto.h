#pragma once

#include <ghostmedia/gm_core.h>
#include <ghostmedia/gm_runtime.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace ghostmedia::win {

using SessionId = std::array<uint8_t, GM_SESSION_ID_BYTES>;
using SpkiDigest = std::array<uint8_t, GM_SPKI_DIGEST_BYTES>;

SessionId decode_session_id(std::string_view hex);

// members: with the context of ghostmedia/2 (docs/14 section 7).
gm_directional_keys derive_stream_keys(gm_runtime_tls_session *tls, const SessionId &session_id,
                                       uint32_t stream_id, uint32_t direction, uint32_t key_epoch,
                                       const SpkiDigest &sender, const SpkiDigest &receiver, bool members = false);

// Fills in the header's payload length and returns a complete GMA/1 datagram.
std::vector<uint8_t> seal_datagram(gm_media_header header, gm_bytes payload, const uint8_t *key);

// Expects a header already decoded from this datagram. Returns false if the
// datagram does not authenticate.
bool open_datagram(gm_bytes datagram, const gm_media_header &header, const uint8_t *key,
                   std::vector<uint8_t> &payload);

}
