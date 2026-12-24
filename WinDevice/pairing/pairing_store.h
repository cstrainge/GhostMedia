#pragma once

#include "media_crypto.h"

#include <ghostmedia/gm_runtime.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace ghostmedia::win {

struct RuntimeIdentityDeleter {
    void operator()(gm_runtime_identity *identity) const { gm_runtime_identity_destroy(identity); }
};
using RuntimeIdentity = std::unique_ptr<gm_runtime_identity, RuntimeIdentityDeleter>;

SpkiDigest identity_digest(const gm_runtime_identity *identity);

// The 52-character peer ID of docs/02 section 4. Decoding ignores spaces, line breaks
// and letter case, and returns nothing unless the ID is complete and canonical.
std::string encode_peer_id(const SpkiDigest &digest);
std::optional<SpkiDigest> decode_peer_id(std::string_view text);

// The Apple output server that a local user approved.
struct PairedServer {
    SpkiDigest digest{};
    uint32_t permissions = 0u;
    int64_t approved_at = 0;  // Unix time.
    std::string label;
};

// With GHOSTMEDIA_TRIAL set in the environment, a new version runs beside the installed one, for
// tests: with files, settings, a port and a pairing of its own.
bool trial();

// Where GhostMedia keeps the files of the present user.
std::filesystem::path user_folder();

// This PC's identity and its one paired server, encrypted with DPAPI for the current
// Windows user on this machine. Anything unreadable throws; it is never replaced
// silently, because that would change the identity or the trust decision.
class PairingStore {
public:
    explicit PairingStore(std::filesystem::path directory);
    static PairingStore for_current_user();

    RuntimeIdentity load_or_create_identity() const;

    // Only for a server that the local user has just compared and approved.
    void approve(const SpkiDigest &digest, const std::string &label) const;
    std::optional<PairedServer> server() const;
    bool may_connect(const SpkiDigest &digest) const;
    void forget() const;

    // Remembers the server_id of the first authenticated connection after pairing and
    // accepts only that value afterwards.
    bool accept_server_id(const SpkiDigest &digest, const std::string &server_id) const;

private:
    std::filesystem::path directory_;
};

}
