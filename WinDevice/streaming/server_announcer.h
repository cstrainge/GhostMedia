#pragma once

#include <cstdint>
#include <memory>

namespace ghostmedia::win {

// Tells the local network that GhostMedia 0.3 listens here (docs/14 section 2), as long as it
// exists. The name says nothing about who this is. Throws if Windows does not take it.
class ServerAnnouncer {
public:
    explicit ServerAnnouncer(uint16_t port);
    ~ServerAnnouncer();
    ServerAnnouncer(const ServerAnnouncer &) = delete;
    ServerAnnouncer &operator=(const ServerAnnouncer &) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
