#include "server_announcer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>

#include <windows.h>

#include <windns.h>

#include <stdexcept>
#include <string>

namespace ghostmedia::win {
namespace {

constexpr DWORD kWaitMs = 3'000u;

void WINAPI on_done(DWORD, PVOID context, PDNS_SERVICE_INSTANCE instance) {
    if (instance != nullptr) {
        DnsServiceFreeInstance(instance);
    }
    SetEvent(static_cast<HANDLE>(context));
}

}

struct ServerAnnouncer::Impl {
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    PDNS_SERVICE_INSTANCE instance = nullptr;
    DNS_SERVICE_REGISTER_REQUEST request{};

    explicit Impl(uint16_t port) {
        wchar_t computer[256]{};
        DWORD size = ARRAYSIZE(computer);
        if (done == nullptr || !GetComputerNameExW(ComputerNameDnsHostname, computer, &size)) {
            throw std::runtime_error("this computer's network name is missing");
        }
        const std::wstring host = std::wstring(computer) + L".local"; // Windows answers for this name anyway.
        const wchar_t *keys[]{L"v"};
        const wchar_t *values[]{L"2"};
        instance = DnsServiceConstructInstance(L"GhostMedia on Windows._ghostmedia._tcp.local", host.c_str(), nullptr, nullptr, port, 0u, 0u, 1u, keys, values);
        if (instance == nullptr) {
            throw std::runtime_error("the announcement could not be made");
        }
        request.Version = DNS_QUERY_REQUEST_VERSION1;
        request.pServiceInstance = instance;
        request.pRegisterCompletionCallback = on_done;
        request.pQueryContext = done;
        if (const DWORD status = DnsServiceRegister(&request, nullptr); status != DNS_REQUEST_PENDING) {
            DnsServiceFreeInstance(instance);
            instance = nullptr;
            throw std::runtime_error("Windows did not take the announcement: error " + std::to_string(status));
        }
    }
    ~Impl() {
        bool idle = true; // Otherwise Windows may still use the event and the instance.
        if (instance != nullptr) {
            idle = WaitForSingleObject(done, kWaitMs) == WAIT_OBJECT_0;
            if (DnsServiceDeRegister(&request, nullptr) == DNS_REQUEST_PENDING) {
                idle = WaitForSingleObject(done, kWaitMs) == WAIT_OBJECT_0 && idle;
            }
        }
        if (idle) {
            if (instance != nullptr) {
                DnsServiceFreeInstance(instance);
            }
            if (done != nullptr) {
                CloseHandle(done);
            }
        }
    }
};

ServerAnnouncer::ServerAnnouncer(uint16_t port) : impl_(std::make_unique<Impl>(port)) {}
ServerAnnouncer::~ServerAnnouncer() = default;

}
