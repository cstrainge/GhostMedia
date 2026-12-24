#include "member_network.h"

#include "stream_supervisor.h"

#include <algorithm>
#include <random>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr uint32_t kAcceptMs = 200u;
constexpr uint32_t kConnectMs = 2'000u;
constexpr uint32_t kUdpPollMs = 20u;
constexpr size_t kMaxStrangers = 8u; // Connections at once that have not become a session yet.
constexpr auto kHandOver = milliseconds(3'000);
constexpr auto kGoodbye = milliseconds(500);
constexpr auto kFirstMessage = milliseconds(2'000);

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

struct Destroy : DestroySocket {
    using DestroySocket::operator();
    void operator()(gm_runtime_udp_socket *value) const { gm_runtime_udp_socket_destroy(value); }
};

std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest_of(const MemberKey &key) {
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest{};
    require(gm_group_key_digest({key.data(), key.size()}, {digest.data(), digest.size()}), "hashing a key");
    return digest;
}

}

// One TCP connection, on a thread of its own, from the handshake to the end of its session.
struct MemberNetwork::Connection final : MemberHandler {
    MemberNetwork *network = nullptr;
    bool opener = false;
    std::unique_ptr<gm_runtime_tcp_socket, Destroy> socket; // Destroyed last.
    std::unique_ptr<gm_runtime_tls_session, Destroy> tls;
    std::unique_ptr<gm_runtime_udp_socket, Destroy> udp;
    Known other;
    std::string host;
    uint16_t port = 0u;
    std::unique_ptr<MemberChannel> channel;
    std::unique_ptr<MemberPeer> peer;
    bool duplicate = false; // This thread only.
    std::atomic<bool> retire{false}; // A newer connection takes the place.
    std::atomic<bool> finished{false};
    bool has_place = false; // Guarded by the network's mutex, like the next one.
    std::array<uint8_t, 16> boot_id{};
    std::thread thread;

    void ready() override {
        if (!network->take_place(*this)) {
            duplicate = true;
            return;
        }
        peer = network->config_.start({*channel, tls.get(), udp.get(), host, port, network->config_.identity, &network->points_, network->own_key_, other.key, network->own_digest_, other.digest});
        peer->ready();
    }
    void request(const gm_member_message &message) override {
        if (peer) {
            peer->request(message);
        } else {
            channel->refuse("STATE_CONFLICT", true);
        }
    }
    void event(const gm_member_message &message) override {
        if (peer) {
            peer->event(message);
        }
    }
    void ended(const std::vector<gm_session_stream> &streams) override {
        if (peer) {
            peer->ended(streams);
        }
    }
    void group_changed() override {
        if (peer) {
            peer->group_changed();
        }
    }
};

MemberNetwork::MemberNetwork(MemberNetworkConfig config, GroupHolder &groups)
    : config_(std::move(config)), groups_(groups), listener_(nullptr, gm_runtime_tcp_socket_destroy) {
    require(gm_runtime_identity_public_key(config_.identity, {own_key_.data(), own_key_.size()}), "reading the own key");
    own_digest_ = digest_of(own_key_);
    gm_runtime_tcp_socket *listener = nullptr;
    require(gm_runtime_tcp_listen_ipv4(config_.port, kAcceptMs, &listener), "listening");
    listener_.reset(listener);
    require(gm_runtime_tcp_local_port(listener, &port_), "reading the port");
    listening_ = std::thread([this] { listen_loop(); });
    dialing_ = std::thread([this] { dial_loop(); });
}

MemberNetwork::~MemberNetwork() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    listening_.join();
    dialing_.join();
    reap(true);
}

void MemberNetwork::log(const std::string &line) const {
    if (config_.log) {
        config_.log(line);
    }
}

void MemberNetwork::log_failure(const Connection &connection, const std::string &line) {
    {
        const std::lock_guard lock(mutex_);
        std::string &last = last_failure_[connection.other.key];
        if (std::exchange(last, line) == line) {
            return;
        }
    }
    log(line);
}

std::vector<MemberKey> MemberNetwork::connected() const {
    std::vector<MemberKey> keys;
    const std::lock_guard lock(mutex_);
    for (const auto &[key, connection] : places_) {
        keys.push_back(key);
    }
    return keys;
}

void MemberNetwork::look_now() {
    {
        const std::lock_guard lock(mutex_);
        look_now_ = true;
    }
    changed_.notify_all();
}

// Everybody who may have a session with this computer at the moment.
std::vector<MemberNetwork::Known> MemberNetwork::known() const {
    std::vector<MemberKey> keys;
    if (const SignedGroup::Ptr group = groups_.current(); group && group->place_of(own_key_) != GM_GROUP_NOBODY) {
        for (size_t index = 0u; index < group->config().member_count; ++index) {
            MemberKey key{};
            std::copy_n(group->config().members[index].public_key, key.size(), key.begin());
            keys.push_back(key);
        }
    }
    if (config_.approved) {
        const std::vector<MemberKey> more = config_.approved();
        keys.insert(keys.end(), more.begin(), more.end());
    }
    std::vector<Known> result;
    for (const MemberKey &key : keys) {
        const bool seen = std::any_of(result.begin(), result.end(), [&](const Known &each) { return each.key == key; });
        if (key != own_key_ && !seen && result.size() < GM_RUNTIME_TLS_MAX_PEERS) {
            result.push_back({key, digest_of(key)});
        }
    }
    return result;
}

std::vector<MemberNetwork::Known> MemberNetwork::missing() const {
    std::vector<Known> all = known();
    const std::lock_guard lock(mutex_);
    std::erase_if(all, [&](const Known &each) { return places_.count(each.key) != 0u; });
    return all;
}

void MemberNetwork::listen_loop() {
    while (!stop_) {
        reap(false);
        gm_runtime_tcp_socket *made = nullptr;
        const auto began = Clock::now();
        if (gm_runtime_tcp_accept(listener_.get(), kAcceptMs, &made) != GM_OK) {
            if (Clock::now() - began < milliseconds(kAcceptMs / 2u)) {
                std::this_thread::sleep_for(milliseconds(kAcceptMs)); // An error, not the time limit.
            }
            continue;
        }
        std::unique_ptr<gm_runtime_tcp_socket, Destroy> socket(made);
        size_t strangers = 0u;
        {
            const std::lock_guard lock(mutex_);
            strangers = static_cast<size_t>(std::count_if(connections_.begin(), connections_.end(), [](const auto &each) { return !each->has_place; }));
        }
        // A computer without a group can only join, and it does that by connecting.
        if (strangers < kMaxStrangers && groups_.current() != nullptr) {
            add(socket.release(), nullptr, false);
        }
    }
}

void MemberNetwork::dial_loop() {
    std::minstd_rand engine(std::random_device{}());
    std::uniform_real_distribution<double> random(0.0, 1.0);
    ReconnectBackoff backoff;
    std::vector<MemberKey> before;
    while (!stop_) {
        try {
            const std::vector<Known> wanted = missing();
            std::vector<MemberKey> keys;
            for (const Known &each : wanted) {
                keys.push_back(each.key);
            }
            // Somebody new to look for: start again with short pauses.
            if (std::any_of(keys.begin(), keys.end(), [&](const MemberKey &key) { return std::find(before.begin(), before.end(), key) == before.end(); })) {
                backoff.reset();
            }
            before = keys;
            if (!wanted.empty() && config_.find) {
                for (const ServerAddress &address : config_.find(stop_)) {
                    if (stop_ || missing().empty()) {
                        break;
                    }
                    dial(address);
                }
            }
        } catch (const std::exception &error) {
            log(std::string("looking for the other computers: ") + error.what());
        }
        std::unique_lock lock(mutex_);
        const milliseconds pause = before.empty() ? milliseconds(500) : std::max(backoff.next(random(engine)), milliseconds(250));
        changed_.wait_for(lock, pause, [&] { return stop_ || look_now_; });
        look_now_ = false;
    }
}

// Nobody can say who is at an address before the handshake.
void MemberNetwork::dial(const ServerAddress &address) {
    const std::vector<Known> allowed = known();
    if (allowed.empty()) {
        return;
    }
    gm_runtime_tcp_socket *made = nullptr;
    if (gm_runtime_tcp_connect(address.host.c_str(), address.port, kConnectMs, &made) != GM_OK) {
        return;
    }
    std::unique_ptr<gm_runtime_tcp_socket, Destroy> socket(made);
    if (gm_runtime_tcp_set_timeout(made, static_cast<uint32_t>(config_.io_timeout.count())) != GM_OK) {
        return;
    }
    std::vector<uint8_t> digests;
    for (const Known &each : allowed) {
        digests.insert(digests.end(), each.digest.begin(), each.digest.end());
    }
    gm_runtime_tls_session *session = nullptr;
    if (gm_runtime_tls_client_create_any(made, config_.identity, {digests.data(), digests.size()}, &session) != GM_OK) {
        return;
    }
    std::unique_ptr<gm_runtime_tls_session, Destroy> tls(session);
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest{};
    if (gm_runtime_tls_handshake(session) != GM_OK || gm_runtime_tls_peer_spki(session, {digest.data(), digest.size()}) != GM_OK) {
        return; // A stranger, an older version, or this computer itself.
    }
    const std::vector<Known> wanted = missing();
    const auto found = std::find_if(wanted.begin(), wanted.end(), [&](const Known &each) { return each.digest == digest; });
    if (found == wanted.end()) {
        return; // There is a session with it already.
    }
    if (config_.reached) {
        config_.reached(found->key, address);
    }
    add(socket.release(), tls.release(), true);
}

void MemberNetwork::add(gm_runtime_tcp_socket *socket, gm_runtime_tls_session *tls, bool opener) {
    auto connection = std::make_unique<Connection>();
    connection->network = this;
    connection->opener = opener;
    connection->socket.reset(socket);
    connection->tls.reset(tls);
    Connection &made = *connection;
    const std::lock_guard lock(mutex_);
    connections_.push_back(std::move(connection));
    made.thread = std::thread([this, &made] {
        run(made);
        made.finished = true;
    });
}

void MemberNetwork::reap(bool all) {
    std::list<std::unique_ptr<Connection>> done;
    {
        const std::lock_guard lock(mutex_);
        for (auto each = connections_.begin(); each != connections_.end();) {
            const auto next = std::next(each);
            if (all || (*each)->finished) {
                done.splice(done.end(), connections_, each);
            }
            each = next;
        }
    }
    for (const auto &connection : done) {
        connection->thread.join();
    }
}

void MemberNetwork::run(Connection &connection) {
    std::string name = "another computer";
    try {
        gm_runtime_tcp_socket *socket = connection.socket.get();
        const std::vector<Known> allowed = known();
        if (!connection.tls) {
            if (allowed.empty()) {
                return;
            }
            require(gm_runtime_tcp_set_timeout(socket, static_cast<uint32_t>(config_.io_timeout.count())), "setting a time limit");
            std::vector<uint8_t> digests;
            for (const Known &each : allowed) {
                digests.insert(digests.end(), each.digest.begin(), each.digest.end());
            }
            gm_runtime_tls_session *made = nullptr;
            require(gm_runtime_tls_server_create_any(socket, config_.identity, {digests.data(), digests.size()}, &made), "TLS");
            connection.tls.reset(made);
            if (gm_runtime_tls_handshake(made) != GM_OK) {
                return; // A stranger, or only a test of the port. Not worth a line each.
            }
        }
        std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest{};
        require(gm_runtime_tls_peer_spki(connection.tls.get(), {digest.data(), digest.size()}), "reading the other key");
        const std::vector<Known> now = known(); // The group may have changed during the handshake.
        const auto found = std::find_if(now.begin(), now.end(), [&](const Known &each) { return each.digest == digest; });
        if (found == now.end()) {
            return;
        }
        connection.other = *found;
        char host[64]{};
        uint16_t port = 0u;
        require(gm_runtime_tcp_peer_ipv4(socket, host, sizeof(host), &port), "reading the address");
        connection.host = host;
        connection.port = port;
        name = connection.host;
        if (const SignedGroup::Ptr group = groups_.current()) {
            if (const uint32_t place = group->place_of(connection.other.key); place != GM_GROUP_NOBODY) {
                name = group->config().members[place].label;
            }
        }
        MemberChannelConfig config;
        if (!connection.opener && !pass_on(connection, config.received)) {
            return;
        }
        gm_runtime_udp_socket *udp = nullptr;
        require(gm_runtime_udp_bind_ipv4(0u, kUdpPollMs, &udp), "UDP bind");
        connection.udp.reset(udp);

        config.opener = connection.opener;
        config.own_key = own_key_;
        config.peer_key = connection.other.key;
        config.boot_id = config_.boot_id;
        require(gm_runtime_udp_local_port(udp, &config.udp_port), "reading the UDP port");
        config.admit = [this](const MemberKey &key) {
            const std::vector<MemberKey> approved = config_.approved ? config_.approved() : std::vector<MemberKey>{};
            return config_.admit && std::find(approved.begin(), approved.end(), key) != approved.end() && config_.admit(key);
        };
        config.log = [this, name](const std::string &line) { log(name + ": " + line); };
        connection.channel = std::make_unique<MemberChannel>(connection.tls.get(), config, groups_, connection);

        std::optional<Clock::time_point> leaving;
        while (connection.channel->work(milliseconds(2))) {
            if (connection.peer) {
                connection.peer->poll();
            }
            if (!leaving && (stop_ || connection.retire || connection.duplicate)) {
                // The devices are free before the goodbye, so that a new session need not wait.
                connection.peer.reset();
                connection.channel->drop_answers();
                leave_place(connection);
                connection.channel->close(stop_ ? "goodbye" : "duplicate");
                leaving = Clock::now() + kGoodbye;
            }
            if (leaving && Clock::now() >= *leaving) {
                break;
            }
        }
        if (!leaving && connection.channel->end_reason() != "duplicate") {
            log_failure(connection, name + ": the session ended" + (connection.channel->end_reason().empty() ? "" : ": " + connection.channel->end_reason()));
        }
    } catch (const std::exception &error) {
        if (!stop_ && !connection.retire && !connection.duplicate) {
            log_failure(connection, name + ": " + error.what());
        }
    }
    try {
        connection.peer.reset();
    } catch (...) {
    }
    leave_place(connection);
    connection.channel.reset();
    // The other end sees at once that it is over.
    connection.tls.reset();
    connection.socket.reset();
}

// A session begins with the length of its first message, and that starts with a zero. Returns
// false if the connection is for a stream or says nothing.
bool MemberNetwork::pass_on(Connection &connection, std::vector<uint8_t> &begin) {
    gm_runtime_tls_session *const tls = connection.tls.get();
    const auto collect = [&](size_t size) {
        const auto deadline = Clock::now() + kFirstMessage;
        while (begin.size() < size && Clock::now() < deadline && !stop_) {
            const size_t before = begin.size();
            begin.resize(size);
            size_t count = 0u;
            const gm_status status = gm_runtime_tls_receive_within(tls, 50u, {begin.data() + before, size - before}, &count);
            begin.resize(before + count);
            if (status != GM_OK) {
                return false;
            }
        }
        return begin.size() == size;
    };
    if (!collect(GM_CONTROL_FRAME_HEADER_BYTES)) {
        return false;
    }
    if (begin[0] == 0u) {
        return true;
    }
    AttachMessage message;
    if (collect(kAttachBytes) && decode_attach(begin, message)) {
        AttachedSocket socket{std::unique_ptr<gm_runtime_tcp_socket, DestroySocket>(connection.socket.release()),
                              std::unique_ptr<gm_runtime_tls_session, DestroySocket>(connection.tls.release())};
        (void)points_.attach(connection.other.key, message, std::move(socket));
    }
    return false;
}

bool MemberNetwork::take_place(Connection &connection) {
    std::unique_lock lock(mutex_);
    connection.boot_id = connection.channel->peer_boot_id();
    const MemberKey &key = connection.other.key;
    if (stop_) {
        return false;
    }
    if (const auto found = places_.find(key); found != places_.end()) {
        Connection &old = *found->second;
        if (gm_session_replaces(old.opener ? 1u : 0u, connection.opener ? 1u : 0u, old.boot_id == connection.boot_id ? 1u : 0u,
                                {own_key_.data(), own_key_.size()}, {key.data(), key.size()}) == 0u) {
            return false;
        }
        old.retire = true;
        if (!changed_.wait_for(lock, kHandOver, [&] { return places_.count(key) == 0u; })) {
            return false;
        }
    }
    places_[key] = &connection;
    last_failure_.erase(key);
    connection.has_place = true;
    return true;
}

void MemberNetwork::leave_place(Connection &connection) {
    {
        const std::lock_guard lock(mutex_);
        const auto found = places_.find(connection.other.key);
        if (found == places_.end() || found->second != &connection) {
            return;
        }
        places_.erase(found);
        connection.has_place = false;
    }
    changed_.notify_all();
}

}
