#include "pairing_store.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr wchar_t kIdentityFile[] = L"identity.bin";
constexpr wchar_t kServerFile[] = L"paired-server.bin";
constexpr wchar_t kServerIdFile[] = L"paired-server-id.bin";
constexpr char kServerFormat[] = "ghostmedia-paired-server-1";
constexpr DWORD kLargestFile = 16u * 1024u;

[[noreturn]] void fail(const char *operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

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

struct FileHandle {
    HANDLE value;
    ~FileHandle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

DATA_BLOB blob(const uint8_t *data, size_t size) {
    return DATA_BLOB{static_cast<DWORD>(size), const_cast<BYTE *>(data)};
}

// Binding the file name into the encryption stops one file standing in for another.
DATA_BLOB purpose(const std::filesystem::path &path, std::wstring &name) {
    name = L"GhostMedia/1/" + path.filename().wstring();
    return blob(reinterpret_cast<const uint8_t *>(name.data()), name.size() * sizeof(wchar_t));
}

// Returns false if the file does not exist.
bool read_protected(const std::filesystem::path &path, Bytes &output) {
    const FileHandle file{CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        fail("open pairing data", error);
    }
    Bytes encrypted(kLargestFile);
    DWORD size = 0u;
    if (!ReadFile(file.value, encrypted.data(), kLargestFile, &size, nullptr)) {
        fail("read pairing data");
    }
    std::wstring name;
    DATA_BLOB entropy = purpose(path, name);
    DATA_BLOB input = blob(encrypted.data(), size);
    DATA_BLOB plain{};
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
        fail("decrypt pairing data");
    }
    output.assign(plain.pbData, plain.pbData + plain.cbData);
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return true;
}

// Writes a complete file or none. Returns false if it exists and may not be replaced.
bool write_protected(const std::filesystem::path &path, gm_bytes data, bool replace) {
    std::wstring name;
    DATA_BLOB entropy = purpose(path, name);
    DATA_BLOB input = blob(data.data, data.size);
    DATA_BLOB encrypted{};
    if (!CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
        fail("encrypt pairing data");
    }
    const Bytes contents(encrypted.pbData, encrypted.pbData + encrypted.cbData);
    LocalFree(encrypted.pbData);

    std::filesystem::create_directories(path.parent_path());
    const std::filesystem::path temporary = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                                            std::to_wstring(GetCurrentThreadId()) + L".tmp";
    {
        const FileHandle file{CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                          FILE_ATTRIBUTE_NORMAL, nullptr)};
        DWORD written = 0u;
        if (file.value == INVALID_HANDLE_VALUE ||
            !WriteFile(file.value, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) ||
            written != contents.size() || !FlushFileBuffers(file.value)) {
            fail("write pairing data");
        }
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0u))) {
        const DWORD error = GetLastError();
        DeleteFileW(temporary.c_str());
        if (!replace && (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)) {
            return false;
        }
        fail("save pairing data", error);
    }
    return true;
}

void remove_file(const std::filesystem::path &path) {
    if (!DeleteFileW(path.c_str())) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            fail("remove pairing data", error);
        }
    }
}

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

PairingStore PairingStore::for_current_user() {
    // Local, not roaming: the identity belongs to this machine.
    PWSTR folder = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &folder);
    const std::filesystem::path path = SUCCEEDED(result) ? std::filesystem::path(folder) : std::filesystem::path();
    CoTaskMemFree(folder);
    if (FAILED(result)) {
        throw std::runtime_error("could not find the local application data folder");
    }
    return PairingStore(path / L"GhostMedia");
}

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
