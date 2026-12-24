#include "protected_file.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dpapi.h>

#include <string>
#include <system_error>

namespace ghostmedia::win {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr LONGLONG kLargestFile = 4 * 1024 * 1024;

[[noreturn]] void fail(const char *operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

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

}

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
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.value, &length)) {
        fail("read pairing data");
    }
    if (length.QuadPart > kLargestFile) {
        fail("read pairing data", ERROR_FILE_TOO_LARGE);
    }
    Bytes encrypted(static_cast<size_t>(length.QuadPart));
    DWORD size = 0u;
    if (!ReadFile(file.value, encrypted.data(), static_cast<DWORD>(encrypted.size()), &size, nullptr)) {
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

}
