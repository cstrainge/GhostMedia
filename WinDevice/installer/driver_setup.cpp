// Installs or removes the GhostMedia audio driver. GhostMedia.msi runs it as administrator.
//
//   install <folder>  trusts the test certificate in the folder, creates the device and
//                     installs the driver
//   undo              removes only what "install" added; for an installation that failed
//   quit              asks the running app to quit, as its menu does
//   remove            removes the device and driver, and the certificate if "install" added it
//
// It never changes boot settings. What it added is recorded under kStateKey, so that a
// certificate which was there before is left alone.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <initguid.h>

#include <cfgmgr32.h>
#include <devguid.h>
#include <devpkey.h>
#include <newdev.h>
#include <setupapi.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr wchar_t kHardwareId[] = L"ROOT\\GhostMediaAudio";
constexpr wchar_t kStateKey[] = L"SOFTWARE\\GhostMedia\\Setup";
constexpr wchar_t kAddedCertificate[] = L"AddedCertificate"; // Its SHA-1 hash, for each store.
constexpr wchar_t kAddedDevice[] = L"AddedDevice";
constexpr const wchar_t *kStores[] = {L"Root", L"TrustedPublisher"};

[[noreturn]] void fail(const char *what, DWORD error = GetLastError()) {
    char text[160];
    std::snprintf(text, sizeof(text), "%s failed: error 0x%08lx", what, error);
    throw std::runtime_error(text);
}

bool test_mode() {
    wchar_t options[1024]{};
    DWORD size = sizeof(options);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control", L"SystemStartOptions", RRF_RT_REG_SZ,
                        nullptr, options, &size) == ERROR_SUCCESS &&
           std::wstring_view(options).find(L"TESTSIGNING") != std::wstring_view::npos;
}

std::vector<BYTE> read_state(const std::wstring &name) {
    DWORD size = 0u;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kStateKey, name.c_str(), RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS) {
        return {};
    }
    std::vector<BYTE> value(size);
    return RegGetValueW(HKEY_LOCAL_MACHINE, kStateKey, name.c_str(), RRF_RT_REG_BINARY, nullptr, value.data(), &size) ==
                   ERROR_SUCCESS
               ? value
               : std::vector<BYTE>{};
}

void write_state(const std::wstring &name, const std::vector<BYTE> &value) {
    const LSTATUS status = RegSetKeyValueW(HKEY_LOCAL_MACHINE, kStateKey, name.c_str(), REG_BINARY, value.data(),
                                           static_cast<DWORD>(value.size()));
    if (status != ERROR_SUCCESS) {
        fail("recording the installation", static_cast<DWORD>(status));
    }
}

void forget_state(const std::wstring &name) { (void)RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kStateKey, name.c_str()); }

// Certificates

struct CloseStore {
    void operator()(void *store) const { CertCloseStore(store, 0u); }
};
struct FreeCertificate {
    void operator()(const CERT_CONTEXT *certificate) const { CertFreeCertificateContext(certificate); }
};
using Store = std::unique_ptr<void, CloseStore>;
using Certificate = std::unique_ptr<const CERT_CONTEXT, FreeCertificate>;

Store open_store(const wchar_t *name) {
    Store store(CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0u, 0u, CERT_SYSTEM_STORE_LOCAL_MACHINE, name));
    if (!store) {
        fail("opening a certificate store");
    }
    return store;
}

Certificate find_certificate(const Store &store, std::vector<BYTE> hash) {
    CRYPT_HASH_BLOB blob{static_cast<DWORD>(hash.size()), hash.data()};
    return Certificate(CertFindCertificateInStore(store.get(), X509_ASN_ENCODING, 0u, CERT_FIND_SHA1_HASH, &blob, nullptr));
}

void trust_certificate(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    const Certificate certificate(CertCreateCertificateContext(X509_ASN_ENCODING, reinterpret_cast<const BYTE *>(bytes.data()),
                                                               static_cast<DWORD>(bytes.size())));
    if (!certificate) {
        fail("reading the test certificate");
    }
    std::vector<BYTE> hash(20u);
    DWORD size = static_cast<DWORD>(hash.size());
    if (!CertGetCertificateContextProperty(certificate.get(), CERT_SHA1_HASH_PROP_ID, hash.data(), &size)) {
        fail("identifying the test certificate");
    }
    for (const wchar_t *name : kStores) {
        const Store store = open_store(name);
        if (find_certificate(store, hash)) {
            std::printf("the test certificate was already in %ls\n", name);
            continue;
        }
        write_state(std::wstring(kAddedCertificate) + name, hash); // First, so that it can always be undone.
        if (!CertAddCertificateContextToStore(store.get(), certificate.get(), CERT_STORE_ADD_NEW, nullptr)) {
            fail("trusting the test certificate");
        }
        std::printf("added the test certificate to %ls\n", name);
    }
}

void remove_added_certificate() {
    for (const wchar_t *name : kStores) {
        const std::wstring state = std::wstring(kAddedCertificate) + name;
        const std::vector<BYTE> hash = read_state(state);
        if (hash.empty()) {
            continue;
        }
        const Store store = open_store(name);
        if (Certificate certificate = find_certificate(store, hash)) {
            if (!CertDeleteCertificateFromStore(certificate.release())) { // Frees it too.
                fail("removing the test certificate");
            }
            std::printf("removed the test certificate from %ls\n", name);
        }
        forget_state(state);
    }
}

// The device

class Devices {
public:
    explicit Devices(HDEVINFO set) : set_(set) {
        if (set_ == INVALID_HANDLE_VALUE) {
            fail("listing devices");
        }
    }
    ~Devices() { SetupDiDestroyDeviceInfoList(set_); }
    Devices(const Devices &) = delete;
    Devices &operator=(const Devices &) = delete;
    HDEVINFO get() const { return set_; }

private:
    HDEVINFO set_;
};

std::vector<SP_DEVINFO_DATA> find_devices(const Devices &devices) {
    std::vector<SP_DEVINFO_DATA> found;
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    for (DWORD index = 0u; SetupDiEnumDeviceInfo(devices.get(), index, &device); ++index) {
        wchar_t ids[1024]{}; // Several strings, each ending in a zero.
        if (!SetupDiGetDeviceRegistryPropertyW(devices.get(), &device, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE *>(ids),
                                               sizeof(ids) - 2u * sizeof(wchar_t), nullptr)) {
            continue;
        }
        for (const wchar_t *id = ids; *id != L'\0'; id += std::wstring_view(id).size() + 1u) {
            if (_wcsicmp(id, kHardwareId) == 0) {
                found.push_back(device);
                break;
            }
        }
    }
    return found;
}

void create_device() {
    const Devices devices(SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_MEDIA, nullptr));
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    if (!SetupDiCreateDeviceInfoW(devices.get(), L"MEDIA", &GUID_DEVCLASS_MEDIA, nullptr, nullptr, DICD_GENERATE_ID, &device)) {
        fail("creating the device");
    }
    wchar_t ids[ARRAYSIZE(kHardwareId) + 1u]{}; // Ends in two zeros.
    std::copy(std::begin(kHardwareId), std::end(kHardwareId), ids);
    if (!SetupDiSetDeviceRegistryPropertyW(devices.get(), &device, SPDRP_HARDWAREID, reinterpret_cast<const BYTE *>(ids),
                                           sizeof(ids))) {
        fail("describing the device");
    }
    write_state(kAddedDevice, {1u});
    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices.get(), &device)) {
        fail("registering the device");
    }
    std::puts("created the device");
}

bool remove_devices() {
    bool restart = false;
    std::vector<std::wstring> packages;
    {
        const Devices devices(SetupDiGetClassDevsW(&GUID_DEVCLASS_MEDIA, nullptr, nullptr, 0u));
        for (SP_DEVINFO_DATA device : find_devices(devices)) {
            wchar_t package[MAX_PATH]{};
            DEVPROPTYPE type = 0u;
            if (SetupDiGetDevicePropertyW(devices.get(), &device, &DEVPKEY_Device_DriverInfPath, &type,
                                          reinterpret_cast<BYTE *>(package), sizeof(package) - sizeof(wchar_t), nullptr, 0u) &&
                type == DEVPROP_TYPE_STRING && std::find(packages.begin(), packages.end(), package) == packages.end()) {
                packages.push_back(package);
            }
            BOOL needed = FALSE;
            if (!DiUninstallDevice(nullptr, devices.get(), &device, 0u, &needed)) {
                fail("removing the device");
            }
            restart = restart || needed;
            std::puts("removed the device");
        }
    }
    for (const std::wstring &package : packages) {
        if (_wcsnicmp(package.c_str(), L"oem", 3u) != 0) {
            continue; // Not a package that was added to Windows.
        }
        if (SetupUninstallOEMInfW(package.c_str(), SUOI_FORCEDELETE, nullptr)) {
            std::printf("removed the driver package %ls\n", package.c_str());
        } else {
            std::printf("could not remove the driver package %ls: error 0x%08lx\n", package.c_str(), GetLastError());
        }
    }
    forget_state(kAddedDevice);
    return restart;
}

// Like Install-App.ps1. The window class and the command are in app/main.cpp.
void quit_app() {
    const HWND window = FindWindowW(L"GhostMediaTray", L"GhostMedia");
    DWORD process_id = 0u;
    if (window == nullptr || GetWindowThreadProcessId(window, &process_id) == 0u) {
        return;
    }
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, process_id);
    PostMessageW(window, WM_COMMAND, 3u, 0);
    if (process != nullptr) {
        (void)WaitForSingleObject(process, 10'000u);
        CloseHandle(process);
    }
}

void install(const std::filesystem::path &folder) {
    if (!test_mode()) {
        throw std::runtime_error("this PC is not in Windows test mode, so it would not load the driver");
    }
    trust_certificate(folder / L"GhostMediaTest.cer");
    const bool present = !find_devices(Devices(SetupDiGetClassDevsW(&GUID_DEVCLASS_MEDIA, nullptr, nullptr, 0u))).empty();
    if (!present) {
        create_device();
    }
    const std::wstring inf = (folder / L"GhostMediaAudio.inf").wstring();
    BOOL restart = FALSE;
    if (UpdateDriverForPlugAndPlayDevicesW(nullptr, kHardwareId, inf.c_str(), INSTALLFLAG_NONINTERACTIVE, &restart)) {
        std::puts("installed the driver");
    } else if (const DWORD error = GetLastError(); error == ERROR_NO_MORE_ITEMS && present) {
        std::puts("the installed driver is already this one or newer");
    } else {
        fail("installing the driver", error);
    }
    if (restart) {
        std::puts("Windows needs a restart to finish");
    }
}

}

int wmain(int count, wchar_t **arguments) {
    const std::wstring_view command = count >= 2 ? arguments[1] : L"";
    try {
        if (command == L"install" && count == 3) {
            install(std::filesystem::absolute(arguments[2]));
        } else if (command == L"quit" && count == 2) {
            quit_app();
        } else if ((command == L"undo" || command == L"remove") && count == 2) {
            if (command == L"remove" || !read_state(kAddedDevice).empty()) {
                if (remove_devices()) {
                    std::puts("Windows needs a restart to finish");
                }
            }
            remove_added_certificate();
        } else {
            std::fputs("usage: GhostMediaSetup install <folder> | undo | remove | quit\n", stderr);
            return 2;
        }
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
