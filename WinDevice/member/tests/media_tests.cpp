// The media keys and packets of one stream between two members, over loopback UDP.

#include "media_channel.h"

#include <crtdbg.h>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace ghostmedia::win;
using namespace std::chrono_literals;

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::cerr << "FAIL: " + what + "\n";
        ++failures;
    }
}

void require(gm_status status, const char *what) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(what) + ": " + gm_status_string(status) + ": " + gm_runtime_last_error());
    }
}

struct Destroy {
    void operator()(gm_runtime_identity *value) const { gm_runtime_identity_destroy(value); }
    void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
    void operator()(gm_runtime_udp_socket *value) const { gm_runtime_udp_socket_destroy(value); }
    void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
};
template <typename T> using Owned = std::unique_ptr<T, Destroy>;

struct Side {
    Owned<gm_runtime_identity> identity;
    Owned<gm_runtime_tcp_socket> tcp;
    Owned<gm_runtime_tls_session> tls;
    Owned<gm_runtime_udp_socket> udp;
    SpkiDigest digest{};
    uint16_t port = 0u;
    std::unique_ptr<MediaChannel> channel;

    Side() {
        gm_runtime_identity *made = nullptr;
        require(gm_runtime_identity_generate(&made), "identity");
        identity.reset(made);
        require(gm_runtime_identity_spki_sha256(made, {digest.data(), digest.size()}), "digest");
        gm_runtime_udp_socket *socket = nullptr;
        require(gm_runtime_udp_bind_ipv4(0u, 200u, &socket), "UDP");
        udp.reset(socket);
        require(gm_runtime_udp_local_port(socket, &port), "UDP port");
    }

    // Takes one datagram, whatever it is. Returns the epoch if it was audio or feedback.
    std::optional<uint32_t> take(std::vector<uint8_t> &payload, uint32_t *kind = nullptr) {
        std::array<uint8_t, GM_MEDIA_MAX_DATAGRAM_BYTES> bytes{};
        size_t size = 0u;
        char host[64]{};
        uint16_t from = 0u;
        if (gm_runtime_udp_receive_from(udp.get(), {bytes.data(), bytes.size()}, &size, host, sizeof(host), &from) != GM_OK) {
            return std::nullopt;
        }
        gm_media_header header{};
        header.struct_size = sizeof(header);
        if (gm_media_decode_header({bytes.data(), size}, &header) != GM_OK) {
            return std::nullopt;
        }
        if (kind != nullptr) {
            *kind = header.kind;
        }
        return channel->open({bytes.data(), size}, header, payload);
    }
};

void connect(Side &opener, Side &acceptor) {
    gm_runtime_tcp_socket *listener = nullptr, *client = nullptr, *server = nullptr;
    uint16_t port = 0u;
    require(gm_runtime_tcp_listen_ipv4(0u, 5000u, &listener), "listen");
    const Owned<gm_runtime_tcp_socket> owned(listener);
    require(gm_runtime_tcp_local_port(listener, &port), "port");
    require(gm_runtime_tcp_connect("127.0.0.1", port, 5000u, &client), "connect");
    opener.tcp.reset(client);
    require(gm_runtime_tcp_accept(listener, 5000u, &server), "accept");
    acceptor.tcp.reset(server);
    gm_runtime_tls_session *from = nullptr, *to = nullptr;
    require(gm_runtime_tls_client_create_any(client, opener.identity.get(), {acceptor.digest.data(), acceptor.digest.size()}, &from), "client");
    opener.tls.reset(from);
    require(gm_runtime_tls_server_create_any(server, acceptor.identity.get(), {opener.digest.data(), opener.digest.size()}, &to), "server");
    acceptor.tls.reset(to);
    gm_status accepted = GM_INTERNAL;
    std::thread other([&] { accepted = gm_runtime_tls_handshake(to); });
    const gm_status opened = gm_runtime_tls_handshake(from);
    other.join();
    require(opened, "handshake");
    require(accepted, "handshake");
}

void test(uint32_t kind, bool from_opener) {
    Side opener, acceptor;
    connect(opener, acceptor);
    const uint32_t direction = from_opener ? GM_MEDIA_DIRECTION_WIN_TO_APPLE : GM_MEDIA_DIRECTION_APPLE_TO_WIN;
    const auto make = [&](Side &self, const Side &peer, uint32_t own) {
        MediaLink link;
        link.tls = self.tls.get();
        link.udp = self.udp.get();
        link.host = "127.0.0.1";
        link.port = peer.port;
        link.session_id.fill(3u);
        link.own_digest = self.digest;
        link.peer_digest = peer.digest;
        link.members = true;
        link.own_direction = own;
        link.refresh_interval = 25s;
        link.retry_interval = 1s;
        link.deadline = 5s;
        self.channel = std::make_unique<MediaChannel>(link, 4u, direction, 1u, kind);
    };
    make(opener, acceptor, GM_MEDIA_DIRECTION_WIN_TO_APPLE);
    make(acceptor, opener, GM_MEDIA_DIRECTION_APPLE_TO_WIN);
    Side &sender = from_opener ? opener : acceptor;
    Side &receiver = from_opener ? acceptor : opener;
    std::vector<uint8_t> payload;

    const auto prove = [&](const std::string &when) {
        check(sender.channel->poll_path(MediaChannel::Clock::now()), "the sender challenges " + when);
        check(!receiver.take(payload), "a challenge is no audio");
        check(!sender.take(payload) && sender.channel->ready() == (when == "first"), "the answer proves the path " + when);
    };
    check(!receiver.channel->peer_is_proved() && receiver.channel->poll_path(MediaChannel::Clock::now()), "the receiver waits");
    prove("first");
    check(receiver.channel->peer_is_proved(), "the receiver may answer now");

    std::vector<uint8_t> audio(kind == GM_GROUP_SOUND ? 960u : 480u);
    for (size_t index = 0u; index < audio.size(); ++index) {
        audio[index] = static_cast<uint8_t>(index * 7u);
    }
    const auto play = [&](uint32_t epoch) {
        require(sender.channel->send(*sender.channel->adopt_keys(), GM_MEDIA_KIND_AUDIO, 240u, {audio.data(), audio.size()}), "send");
        check(receiver.take(payload) == epoch && payload == audio, "audio arrives with epoch " + std::to_string(epoch));
    };
    play(1u);
    // The receiver cannot send audio on this stream, whatever its program does.
    require(receiver.channel->send(*receiver.channel->adopt_keys(), GM_MEDIA_KIND_AUDIO, 0u, {audio.data(), audio.size()}), "send");
    check(!sender.take(payload), "audio only goes one way");
    const std::vector<uint8_t> feedback(GM_FEEDBACK_PAYLOAD_BYTES, 5u);
    require(receiver.channel->send(*receiver.channel->adopt_keys(), GM_MEDIA_KIND_FEEDBACK, 0u, {feedback.data(), feedback.size()}), "send");
    check(sender.take(payload).has_value() == (kind == GM_GROUP_SOUND), "only sound has feedback");

    for (uint32_t epoch = 2u; epoch < 4u; ++epoch) {
        check(sender.channel->next_key_epoch() == epoch, "the next keys");
        receiver.channel->install_keys(epoch); // It answers the request, so it has them first.
        sender.channel->install_keys(epoch);
        play(epoch - 1u); // Until the new ones are proved.
        prove("with new keys");
        check(receiver.channel->rekeys() == epoch - 2u, "the receiver goes on with the old keys");
        play(epoch);
        check(sender.channel->rekeys() == epoch - 1u && receiver.channel->rekeys() == epoch - 1u && sender.channel->ready(), "both have changed");
    }
}

}

int main(int argc, char **argv) {
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
    try {
        for (const uint32_t kind : {uint32_t{GM_GROUP_SOUND}, uint32_t{GM_GROUP_MICROPHONE}}) {
            for (const bool from_opener : {true, false}) {
                const std::string name = std::string(kind == GM_GROUP_SOUND ? "sound" : "microphone") + (from_opener ? "_from_opener" : "_from_acceptor");
                if (argc < 2 || name == argv[1]) {
                    test(kind, from_opener);
                }
            }
        }
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        ++failures;
    }
    std::cout << (failures == 0 ? "member media tests passed\n" : "member media tests failed\n");
    return failures == 0 ? 0 : 1;
}
