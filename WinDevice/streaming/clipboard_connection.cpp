#include "clipboard_connection.h"

#include <array>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;

// How often to look for messages from the server: soon after anything happened, and otherwise.
constexpr std::chrono::milliseconds kActivePoll{2};
constexpr std::chrono::milliseconds kIdlePoll{50};
constexpr std::chrono::milliseconds kActiveFor{1'000};

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

// Collects one message at a time, without waiting for any.
class Reader {
public:
    explicit Reader(gm_runtime_tls_session *tls) : tls_(tls), bytes_(GM_CLIPBOARD_HEADER_BYTES) {}

    // Returns whether anything arrived.
    bool read(ClipboardExchange &exchange) {
        if (collected_ < bytes_.size()) {
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(tls_, 0u, gm_mut_bytes{bytes_.data() + collected_, bytes_.size() - collected_}, &count),
                    "receive");
            collected_ += count;
            if (count == 0u || collected_ < bytes_.size()) {
                return count != 0u;
            }
        }
        if (!in_payload_) {
            header_ = {};
            header_.struct_size = sizeof(header_);
            require(gm_clipboard_decode_header(gm_bytes{bytes_.data(), bytes_.size()}, &header_), "reading a clipboard message");
            if (header_.length != 0u) {
                in_payload_ = true;
                collect(header_.length); // The decoder has checked it.
                return true;
            }
            bytes_.clear();
        }
        in_payload_ = false;
        std::vector<uint8_t> payload = std::move(bytes_);
        collect(GM_CLIPBOARD_HEADER_BYTES);
        exchange.received(header_, std::move(payload), Clock::now());
        return true;
    }

private:
    void collect(size_t size) {
        bytes_.assign(size, 0u);
        collected_ = 0u;
    }

    gm_runtime_tls_session *tls_;
    std::vector<uint8_t> bytes_;
    size_t collected_ = 0u;
    gm_clipboard_header header_{};
    bool in_payload_ = false;
};

}

void share_clipboard(gm_runtime_tls_session *tls, const ClipboardKey &peer, ClipboardEndpoint &endpoint, Wake &wake,
                     const std::atomic<bool> &cancelled) {
    const auto exchange = std::make_shared<ClipboardExchange>(endpoint, endpoint.group(), peer, [&wake] { wake.signal(); });
    struct Delivery {
        Delivery(ClipboardEndpoint &to, std::shared_ptr<ClipboardExchange> with) : endpoint(to), exchange(std::move(with)) {
            endpoint.begin(exchange);
        }
        ~Delivery() {
            exchange->end(); // First, so that an app that pastes is let go.
            endpoint.end(exchange);
        }
        ClipboardEndpoint &endpoint;
        const std::shared_ptr<ClipboardExchange> exchange;
    };
    const Delivery delivery(endpoint, exchange);

    Reader reader(tls);
    auto active_until = Clock::now();
    while (!cancelled) {
        exchange->work();
        const std::vector<uint8_t> wire = exchange->next(Clock::now());
        if (!wire.empty()) {
            require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), wire.size()}), "send");
        }
        const bool arrived = reader.read(*exchange);
        const auto now = Clock::now();
        if (arrived || !wire.empty()) {
            active_until = now + kActiveFor;
        } else {
            wake.wait(now < active_until ? kActivePoll : kIdlePoll);
        }
    }
}

ClipboardConnection::ClipboardConnection(AttachTarget target, ClipboardEndpoint &endpoint, Log log)
    : target_(std::move(target)), endpoint_(endpoint), log_(std::move(log)), thread_([this] { run(); }) {}

ClipboardConnection::~ClipboardConnection() {
    cancel();
    thread_.join();
}

void ClipboardConnection::cancel() {
    cancelled_ = true;
    wake_.signal();
}

void ClipboardConnection::run() {
    try {
        exchange();
    } catch (const std::exception &error) {
        if (!cancelled_) {
            log_(std::string("the clipboard's connection ended: ") + error.what());
        }
    }
    finished_ = true;
}

void ClipboardConnection::exchange() {
    const AttachedLink link(target_, kClipboardSendBufferBytes);
    gm_clipboard_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = target_.stream_id;
    std::memcpy(attach.session_id, target_.session_id.data(), sizeof(attach.session_id));
    const auto token = decode_attach_token(target_.token);
    static_assert(sizeof(attach.token) == sizeof(token));
    std::memcpy(attach.token, token.data(), token.size());
    std::array<uint8_t, GM_CLIPBOARD_ATTACH_BYTES> hello{};
    require(gm_clipboard_encode_attach(&attach, gm_mut_bytes{hello.data(), hello.size()}), "attach");
    require(gm_runtime_tls_send_all(link.tls(), gm_bytes{hello.data(), hello.size()}), "attach");

    log_("the clipboard is shared with the other computer");
    share_clipboard(link.tls(), target_.server_digest, endpoint_, wake_, cancelled_);
}

}
