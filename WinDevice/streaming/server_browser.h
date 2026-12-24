#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace ghostmedia::win {

struct ServerAddress {
    std::string host; // IPv4.
    uint16_t port = 0u;
    bool operator==(const ServerAddress &) const = default;
};

// Whether an IPv4 address, in host byte order, can belong to a computer on a home or
// office network (docs/02 section 3).
bool is_local_network_address(uint32_t address);

// Looks for announced GhostMedia servers on the local network. A result is only a hint
// about where to connect: it proves nothing about who answers there.
std::vector<ServerAddress> find_servers(std::chrono::milliseconds timeout, const std::atomic<bool> &stop);

// The same for computers with GhostMedia 0.3 (docs/14 section 2), this one included. It takes
// the whole time, because nobody knows how many there are.
std::vector<ServerAddress> find_members(std::chrono::milliseconds timeout, const std::atomic<bool> &stop);

}
