#include "pairing_store.h"
#include "protected_file.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr wchar_t kIdentityFile[] = L"identity.bin";
constexpr wchar_t kServerFile[] = L"paired-server.bin";
constexpr wchar_t kServerIdFile[] = L"paired-server-id.bin";
constexpr char kServerFormat[] = "ghostmedia-paired-server-1";

void require_runtime(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + ": " + gm_status_string(status));
    }
}

// Clears key material when it goes out of scope.
struct SecretBytes {
    Bytes value;
    ~SecretBytes() {
        if (!value.empty()) {
            SecureZeroMemory(value.data(), value.size());
        }
    }
};

gm_bytes as_bytes(const std::string &text) {
    return gm_bytes{reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

}

SpkiDigest identity_digest(const gm_runtime_identity *identity) {
    SpkiDigest digest{};
    require_runtime(gm_runtime_identity_spki_sha256(identity, gm_mut_bytes{digest.data(), digest.size()}),
                    "identity digest");
    return digest;
}

std::string encode_peer_id(const SpkiDigest &digest) {
    std::array<uint8_t, GM_PEER_ID_BASE32_BYTES + 1u> text{};
    size_t written = 0u;
    require_runtime(gm_identity_encode_peer_id(gm_bytes{digest.data(), digest.size()},
                                               gm_mut_bytes{text.data(), text.size()}, &written),
                    "peer ID");
    return std::string(text.begin(), text.end() - 1);
}

std::optional<SpkiDigest> decode_peer_id(std::string_view text) {
    constexpr std::string_view alphabet = "abcdefghijklmnopqrstuvwxyz234567";
    std::string normal;
    SpkiDigest digest{};
    size_t bytes = 0u;
    uint32_t buffer = 0u;
    uint32_t bits = 0u;
    for (char letter : text) {
        if (letter == ' ' || letter == '\t' || letter == '\r' || letter == '\n') {
            continue;
        }
        if (letter >= 'A' && letter <= 'Z') {
            letter = static_cast<char>(letter - 'A' + 'a');
        }
        const size_t value = alphabet.find(letter);
        if (value == std::string_view::npos || normal.size() == GM_PEER_ID_BASE32_BYTES) {
            return std::nullopt;
        }
        normal += letter;
        buffer = (buffer << 5u) | static_cast<uint32_t>(value);
        bits += 5u;
        if (bits >= 8u) {
            bits -= 8u;
            digest[bytes++] = static_cast<uint8_t>(buffer >> bits);
        }
    }
    // Encoding it again rejects a short ID and stray bits in the last letter.
    if (normal.size() != GM_PEER_ID_BASE32_BYTES || encode_peer_id(digest) != normal) {
        return std::nullopt;
    }
    return digest;
}

PairingStore::PairingStore(std::filesystem::path directory) : directory_(std::move(directory)) {}

bool trial() { return GetEnvironmentVariableW(L"GHOSTMEDIA_TRIAL", nullptr, 0u) != 0u; }

std::filesystem::path user_folder() {
    // Local, not roaming: the identity belongs to this machine.
    PWSTR folder = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &folder);
    const std::filesystem::path path = SUCCEEDED(result) ? std::filesystem::path(folder) : std::filesystem::path();
    CoTaskMemFree(folder);
    if (FAILED(result)) {
        throw std::runtime_error("could not find the local application data folder");
    }
    return path / (trial() ? L"GhostMedia trial" : L"GhostMedia");
}

PairingStore PairingStore::for_current_user() { return PairingStore(user_folder()); }

RuntimeIdentity PairingStore::load_or_create_identity() const {
    const std::filesystem::path path = directory_ / kIdentityFile;
    SecretBytes key;
    if (!read_protected(path, key.value)) {
        gm_runtime_identity *created = nullptr;
        require_runtime(gm_runtime_identity_generate(&created), "create identity");
        const RuntimeIdentity identity(created);
        SecretBytes encoded{Bytes(256u)};
        size_t size = 0u;
        require_runtime(gm_runtime_identity_private_key_pkcs8(
                            created, gm_mut_bytes{encoded.value.data(), encoded.value.size()}, &size),
                        "encode identity");
        // If another process created one first, use that one.
        (void)write_protected(path, gm_bytes{encoded.value.data(), size}, false);
        if (!read_protected(path, key.value)) {
            throw std::runtime_error("the new identity could not be read back");
        }
    }
    // Peers pin the key, not the certificate, so a fresh certificate each time avoids expiry.
    gm_runtime_identity *loaded = nullptr;
    require_runtime(
        gm_runtime_identity_renew_certificate(gm_bytes{key.value.data(), key.value.size()}, &loaded),
        "load identity");
    return RuntimeIdentity(loaded);
}

void PairingStore::approve(const SpkiDigest &digest, const std::string &label) const {
    if (label.empty() || label.find_first_of("\r\n") != std::string::npos) {
        throw std::invalid_argument("a paired server needs a one-line label");
    }
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    std::ostringstream record;
    record << kServerFormat << '\n'
           << encode_peer_id(digest) << '\n'
           << GM_TRUST_PERMISSION_CONNECT << '\n'
           << std::chrono::duration_cast<std::chrono::seconds>(now).count() << '\n'
           << label << '\n';
    const std::string text = record.str();
    remove_file(directory_ / kServerIdFile);
    (void)write_protected(directory_ / kServerFile, as_bytes(text), true);
}

std::optional<PairedServer> PairingStore::server() const {
    Bytes data;
    if (!read_protected(directory_ / kServerFile, data)) {
        return std::nullopt;
    }
    std::istringstream record(std::string(data.begin(), data.end()));
    std::string format;
    std::string peer_id;
    PairedServer server;
    if (!std::getline(record, format) || format != kServerFormat || !std::getline(record, peer_id) ||
        !(record >> server.permissions >> server.approved_at) || record.get() != '\n' ||
        !std::getline(record, server.label) || server.label.empty()) {
        throw std::runtime_error("the saved pairing is damaged");
    }
    const std::optional<SpkiDigest> digest = decode_peer_id(peer_id);
    if (!digest) {
        throw std::runtime_error("the saved pairing is damaged");
    }
    server.digest = *digest;
    return server;
}

bool PairingStore::may_connect(const SpkiDigest &digest) const {
    const std::optional<PairedServer> paired = server();
    if (!paired || paired->digest != digest) {
        return false;
    }
    gm_trust_record record{};
    record.struct_size = sizeof(record);
    record.abi_version = GM_ABI_VERSION;
    std::copy(digest.begin(), digest.end(), record.peer_spki_digest);
    record.permissions = paired->permissions;
    uint8_t authorized = 0u;
    require_runtime(gm_trust_record_authorizes(&record, GM_TRUST_PERMISSION_CONNECT, &authorized), "check pairing");
    return authorized != 0u;
}

void PairingStore::forget() const {
    remove_file(directory_ / kServerFile);
    remove_file(directory_ / kServerIdFile);
}

bool PairingStore::accept_server_id(const SpkiDigest &digest, const std::string &server_id) const {
    if (server_id.empty() || !may_connect(digest)) {
        return false;
    }
    // A separate file, so that saving this can never bring back a forgotten pairing.
    const std::filesystem::path path = directory_ / kServerIdFile;
    const std::string expected = encode_peer_id(digest) + '\n' + server_id;
    Bytes saved;
    if (!read_protected(path, saved)) {
        (void)write_protected(path, as_bytes(expected), false);
        if (!read_protected(path, saved)) {
            return false;
        }
    }
    return std::string(saved.begin(), saved.end()) == expected;
}

}
