#pragma once

#include "attach_points.h"
#include "member_channel.h"
#include "server_browser.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

// What a session with one other member is made of. Valid as long as its MemberPeer.
struct MemberLink {
    MemberChannel &channel;
    gm_runtime_tls_session *tls = nullptr;
    gm_runtime_udp_socket *udp = nullptr; // This session's own.
    std::string host;                     // The other end's address.
    uint16_t port = 0u;                   // Where it listens, if this end opened the session.
    const gm_runtime_identity *identity = nullptr;
    AttachPoints *points = nullptr;
    MemberKey own{};
    MemberKey peer{};
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> own_digest{};
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> peer_digest{};
};

// Whatever runs in a session. It lives from the moment the session is ready until it ends, and
// there is never more than one for a member. All calls come from the session's thread.
class MemberPeer : public MemberHandler {
public:
    virtual void poll() {} // Every few milliseconds.
};

using KeyDigest = std::array<uint8_t, GM_SPKI_DIGEST_BYTES>; // What a pairing stores.

struct MemberNetworkConfig {
    const gm_runtime_identity *identity = nullptr;
    std::array<uint8_t, 16> boot_id{}; // New whenever the program starts.
    uint16_t port = 0u;                // 0 takes any.
    // Runs on the session's thread. Must not return nothing.
    std::function<std::unique_ptr<MemberPeer>(const MemberLink &)> start;
    // Addresses that may belong to members: only hints, and this computer's own may be among them.
    std::function<std::vector<ServerAddress>(const std::atomic<bool> &stop)> find;
    // The member was reached at this address, for the next time.
    std::function<void(const MemberKey &, const ServerAddress &)> reached;
    // Computers outside the group that the user has just approved. On a hub: the computers that may
    // join. On a computer without a group: the hub that it joins.
    std::function<std::vector<KeyDigest>()> approved;
    // On a hub: signs a configuration with this approved computer, and offers it to the holder.
    std::function<bool(const MemberKey &)> admit;
    std::function<void(const std::string &)> log;
    std::chrono::milliseconds io_timeout{5'000};
};

// Listens, connects to the members that have no session yet, and keeps one session with each
// (docs/14 section 2). It also passes on the connections that belong to a stream.
class MemberNetwork {
public:
    MemberNetwork(MemberNetworkConfig config, GroupHolder &groups);
    ~MemberNetwork(); // Closes every session in good order.
    MemberNetwork(const MemberNetwork &) = delete;
    MemberNetwork &operator=(const MemberNetwork &) = delete;

    uint16_t port() const { return port_; }
    std::vector<MemberKey> connected() const;
    // Looks for members now instead of after the present pause, for example after pairing.
    void look_now();

private:
    struct Connection;
    struct Known {
        MemberKey key{};
        KeyDigest digest{};
    };

    std::vector<KeyDigest> known() const;
    std::vector<KeyDigest> missing() const;
    static Known identify(const gm_runtime_tls_session *tls);
    void listen_loop();
    void dial_loop();
    void dial(const ServerAddress &address);
    void add(gm_runtime_tcp_socket *socket, gm_runtime_tls_session *tls, bool opener);
    void reap(bool all);
    void run(Connection &connection);
    bool pass_on(Connection &connection, std::vector<uint8_t> &begin);
    bool take_place(Connection &connection);
    void leave_place(Connection &connection);
    void log(const std::string &line) const;
    void log_failure(const Connection &connection, const std::string &line);

    const MemberNetworkConfig config_;
    GroupHolder &groups_;
    MemberKey own_key_{};
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> own_digest_{};
    uint16_t port_ = 0u;
    AttachPoints points_;
    std::unique_ptr<gm_runtime_tcp_socket, void (*)(gm_runtime_tcp_socket *)> listener_;

    std::atomic<bool> stop_{false};
    mutable std::mutex mutex_; // Guards the rest.
    std::condition_variable changed_;
    bool look_now_ = false;
    std::map<MemberKey, Connection *> places_; // The session with each member.
    std::map<MemberKey, std::string> last_failure_; // So that retries do not fill the log.
    std::list<std::unique_ptr<Connection>> connections_;
    std::thread listening_;
    std::thread dialing_;
};

}
