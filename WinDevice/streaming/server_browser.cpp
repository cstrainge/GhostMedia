#include "server_browser.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>

#include <windows.h>

#include <windns.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr size_t kMaxServers = 8u; // Limits what a hostile network can make us do.

struct Found {
    bool members = false; // Looks for 0.3 instead of 0.2.
    std::mutex mutex;
    std::vector<std::wstring> names;
    std::vector<ServerAddress> servers;
    std::vector<std::pair<std::wstring, uint16_t>> hosts; // Windows gave an address of another network.

    // Under the mutex.
    bool add(uint32_t address, uint16_t port) {
        if (!is_local_network_address(address)) {
            return false;
        }
        const ServerAddress server{std::to_string(address >> 24u) + '.' + std::to_string(address >> 16u & 255u) + '.' +
                                       std::to_string(address >> 8u & 255u) + '.' + std::to_string(address & 255u),
                                   port};
        if (servers.size() < kMaxServers && std::find(servers.begin(), servers.end(), server) == servers.end()) {
            servers.push_back(server);
        }
        return true;
    }
};

// Windows can call back until it reports the cancellation, so each request keeps its
// own reference until then.
using Reference = std::shared_ptr<Found>;

void WINAPI on_browse(DWORD status, PVOID context, PDNS_RECORD records) {
    auto *reference = static_cast<Reference *>(context);
    if (status == ERROR_SUCCESS) {
        const std::lock_guard lock((*reference)->mutex);
        std::vector<std::wstring> &names = (*reference)->names;
        // The records are always wide, whatever the header's default type says.
        for (auto *record = reinterpret_cast<const DNS_RECORDW *>(records); record != nullptr; record = record->pNext) {
            if (record->wType == DNS_TYPE_PTR && record->dwTtl != 0u && names.size() < kMaxServers &&
                std::find(names.begin(), names.end(), record->Data.PTR.pNameHost) == names.end()) {
                names.emplace_back(record->Data.PTR.pNameHost);
            }
        }
    }
    if (records != nullptr) {
        DnsRecordListFree(records, DnsFreeRecordList);
    }
    if (status == ERROR_CANCELLED) {
        delete reference;
    }
}

bool has_property(const DNS_SERVICE_INSTANCE &instance, std::wstring_view key, std::wstring_view value) {
    for (DWORD index = 0u; index < instance.dwPropertyCount; ++index) {
        if (instance.keys[index] != nullptr && instance.values[index] != nullptr && key == instance.keys[index] &&
            value == instance.values[index]) {
            return true;
        }
    }
    return false;
}

void WINAPI on_resolve(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE instance) {
    auto *reference = static_cast<Reference *>(context);
    if (status == ERROR_SUCCESS && instance != nullptr && instance->ip4Address != nullptr && instance->wPort != 0u &&
        ((*reference)->members ? has_property(*instance, L"v", L"2")
                               : has_property(*instance, L"v", L"1") && has_property(*instance, L"caps", L"audio-out"))) {
        const std::lock_guard lock((*reference)->mutex);
        auto &hosts = (*reference)->hosts;
        const std::pair<std::wstring, uint16_t> host{instance->pszHostName != nullptr ? instance->pszHostName : L"", instance->wPort};
        if (!(*reference)->add(ntohl(*instance->ip4Address), instance->wPort) && !host.first.empty() && hosts.size() < kMaxServers &&
            std::find(hosts.begin(), hosts.end(), host) == hosts.end()) {
            hosts.push_back(host);
        }
    }
    if (instance != nullptr) {
        DnsServiceFreeInstance(instance);
    }
    if (status == ERROR_CANCELLED) {
        delete reference;
    }
}

// A computer with a VPN has several addresses, and Windows tells only one of them.
void look_up(Found &found, const std::pair<std::wstring, uint16_t> &host) {
    ADDRINFOW wanted{};
    wanted.ai_family = AF_INET;
    wanted.ai_socktype = SOCK_STREAM;
    ADDRINFOW *all = nullptr;
    if (GetAddrInfoW(host.first.c_str(), nullptr, &wanted, &all) != 0) {
        return;
    }
    {
        const std::lock_guard lock(found.mutex);
        for (const ADDRINFOW *each = all; each != nullptr; each = each->ai_next) {
            (void)found.add(ntohl(reinterpret_cast<const sockaddr_in *>(each->ai_addr)->sin_addr.s_addr), host.second);
        }
    }
    FreeAddrInfoW(all);
}

std::vector<ServerAddress> find(bool members, std::chrono::milliseconds timeout, const std::atomic<bool> &stop) {
    struct Sockets {
        WSADATA data{};
        const bool open = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        ~Sockets() {
            if (open) {
                WSACleanup();
            }
        }
    } const sockets;
    const auto found = std::make_shared<Found>();
    found->members = members;
    DNS_SERVICE_BROWSE_REQUEST browse{};
    browse.Version = DNS_QUERY_REQUEST_VERSION1;
    browse.QueryName = L"_ghostmedia._tcp.local";
    browse.pBrowseCallback = on_browse;
    browse.pQueryContext = new Reference(found);
    DNS_SERVICE_CANCEL browsing{};
    if (DnsServiceBrowse(&browse, &browsing) != DNS_REQUEST_PENDING) {
        delete static_cast<Reference *>(browse.pQueryContext);
        return {};
    }

    std::vector<std::unique_ptr<DNS_SERVICE_CANCEL>> resolving;
    std::vector<std::wstring> asked;
    size_t looked_up = 0u;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!stop && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::wstring> names;
        std::vector<std::pair<std::wstring, uint16_t>> hosts;
        {
            const std::lock_guard lock(found->mutex);
            names.assign(found->names.begin() + static_cast<std::ptrdiff_t>(asked.size()), found->names.end());
            hosts.assign(found->hosts.begin() + static_cast<std::ptrdiff_t>(looked_up), found->hosts.end());
            if (!members && !found->servers.empty() && found->servers.size() >= found->names.size()) {
                break;
            }
        }
        for (const auto &host : hosts) {
            ++looked_up;
            look_up(*found, host);
        }
        for (std::wstring &name : names) {
            asked.push_back(name);
            DNS_SERVICE_RESOLVE_REQUEST resolve{};
            resolve.Version = DNS_QUERY_REQUEST_VERSION1;
            resolve.QueryName = name.data();
            resolve.pResolveCompletionCallback = on_resolve;
            resolve.pQueryContext = new Reference(found);
            auto cancel = std::make_unique<DNS_SERVICE_CANCEL>();
            if (DnsServiceResolve(&resolve, cancel.get()) == DNS_REQUEST_PENDING) {
                resolving.push_back(std::move(cancel));
            } else {
                delete static_cast<Reference *>(resolve.pQueryContext);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    for (const auto &cancel : resolving) {
        DnsServiceResolveCancel(cancel.get());
    }
    DnsServiceBrowseCancel(&browsing);
    const std::lock_guard lock(found->mutex);
    return found->servers;
}

}

bool is_local_network_address(uint32_t address) {
    return address >> 24u == 10u || address >> 20u == 0xac1u || address >> 16u == 0xc0a8u || address >> 16u == 0xa9feu;
}

std::vector<ServerAddress> find_servers(std::chrono::milliseconds timeout, const std::atomic<bool> &stop) { return find(false, timeout, stop); }
std::vector<ServerAddress> find_members(std::chrono::milliseconds timeout, const std::atomic<bool> &stop) { return find(true, timeout, stop); }

}
