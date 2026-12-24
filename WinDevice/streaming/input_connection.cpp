#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "input_connection.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

using Clock = std::chrono::steady_clock;

// How often to look for messages from the server: soon after sending one, and otherwise.
// During control something is sent at least every 250 ms.
constexpr std::chrono::milliseconds kActivePoll{2};
constexpr std::chrono::milliseconds kIdlePoll{50};
constexpr std::chrono::milliseconds kActiveFor{1'000};
// Far more than control can gather before it times out, because movement is merged.
constexpr size_t kMaxQueued = 1'024u;

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

// What waits to be sent.
class Outbox {
public:
    explicit Outbox(Wake &wake) : wake_(wake) {}

    void add(const InputItem &item) {
        {
            const auto *const message = std::get_if<gm_input_message>(&item);
            const std::lock_guard lock(mutex_);
            // Totals make an unsent movement worthless once there is a newer one.
            const auto *const last = items_.empty() ? nullptr : std::get_if<gm_input_message>(&items_.back());
            if (message != nullptr && last != nullptr && message->kind == GM_INPUT_MOVE && last->kind == GM_INPUT_MOVE &&
                last->control == message->control) {
                items_.back() = item;
            } else if (items_.size() < kMaxQueued) {
                items_.push_back(item);
            } else {
                overflowed_ = true; // A missing click would be worse than a new connection.
            }
        }
        wake_.signal();
    }

    void take(std::vector<InputItem> &batch) {
        batch.clear();
        const std::lock_guard lock(mutex_);
        if (overflowed_) {
            throw std::runtime_error("the network is too slow");
        }
        batch.swap(items_);
    }

private:
    Wake &wake_;
    std::mutex mutex_;
    std::vector<InputItem> items_;
    bool overflowed_ = false;
};

}

void share_input(gm_runtime_tls_session *tls, const InputPeer &peer, InputEndpoint &endpoint, Wake &wake,
                 const std::atomic<bool> &cancelled, const std::function<void(const std::string &)> &log) {
    struct Delivery {
        Delivery(InputEndpoint &sink, const InputPeer &with, InputEndpoint::Send send) : endpoint(sink) { endpoint.begin(with, std::move(send)); }
        ~Delivery() { endpoint.end(); }
        InputEndpoint &endpoint;
    };
    Outbox outbox(wake);
    const Delivery delivery(endpoint, peer, [&outbox](const InputItem &item) { outbox.add(item); });
    log("the mouse can cross to the other computer");

    uint32_t sent = 0u;
    uint32_t received = 0u;
    std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> incoming{};
    size_t collected = 0u;
    std::vector<InputItem> batch;
    std::vector<uint8_t> wire;
    auto last_sent = Clock::now() - kActiveFor;
    while (!cancelled) {
        wake.wait(Clock::now() - last_sent < kActiveFor ? kActivePoll : kIdlePoll);
        outbox.take(batch);
        if (!batch.empty()) {
            wire.resize(batch.size() * GM_INPUT_MESSAGE_BYTES);
            for (size_t index = 0u; index < batch.size(); ++index) {
                const gm_mut_bytes output{wire.data() + index * GM_INPUT_MESSAGE_BYTES, GM_INPUT_MESSAGE_BYTES};
                std::visit([&](auto &message) { message.sequence = ++sent; }, batch[index]);
                const auto *const desk = std::get_if<gm_desk_message>(&batch[index]);
                require(desk != nullptr ? gm_desk_encode_message(desk, output)
                                        : gm_input_encode_message(&std::get<gm_input_message>(batch[index]), output),
                        "encoding input");
            }
            require(gm_runtime_tls_send_all(tls, gm_bytes{wire.data(), wire.size()}), "send");
            last_sent = Clock::now();
        }
        while (!cancelled) {
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(
                        tls, 0u, gm_mut_bytes{incoming.data() + collected, incoming.size() - collected}, &count),
                    "receive");
            if (count == 0u) {
                break;
            }
            collected += count;
            if (collected < incoming.size()) {
                continue;
            }
            collected = 0u;
            const auto deliver = [&](auto message, auto decode) {
                message.struct_size = sizeof(message);
                require(decode(gm_bytes{incoming.data(), incoming.size()}, &message), "reading input");
                if (message.sequence != ++received) {
                    throw std::runtime_error("a message is missing");
                }
                endpoint.received(message);
            };
            if (incoming[0] >= GM_INPUT_MONITOR && incoming[0] <= GM_INPUT_PLACE) {
                deliver(gm_desk_message{}, gm_desk_decode_message);
            } else {
                deliver(gm_input_message{}, gm_input_decode_message);
            }
        }
        if (endpoint.failed()) {
            throw std::runtime_error("the other computer broke the rules");
        }
    }
}

InputConnection::InputConnection(AttachTarget target, InputEndpoint &endpoint, Log log)
    : target_(std::move(target)), endpoint_(endpoint), log_(std::move(log)), thread_([this] { run(); }) {}

InputConnection::~InputConnection() {
    cancel();
    thread_.join();
}

void InputConnection::cancel() {
    cancelled_ = true;
    wake_.signal();
}

void InputConnection::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    try {
        exchange();
    } catch (const std::exception &error) {
        if (!cancelled_) {
            log_(std::string("the mouse's connection ended: ") + error.what());
        }
    }
    finished_ = true;
}

void InputConnection::exchange() {
    const AttachedLink link(target_, kInputSendBufferBytes);
    gm_input_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = target_.stream_id;
    std::memcpy(attach.session_id, target_.session_id.data(), sizeof(attach.session_id));
    const auto token = decode_attach_token(target_.token);
    static_assert(sizeof(attach.token) == sizeof(token));
    std::memcpy(attach.token, token.data(), token.size());
    std::array<uint8_t, GM_INPUT_ATTACH_BYTES> hello{};
    require(gm_input_encode_attach(&attach, gm_mut_bytes{hello.data(), hello.size()}), "attach");
    require(gm_runtime_tls_send_all(link.tls(), gm_bytes{hello.data(), hello.size()}), "attach");

    share_input(link.tls(), InputPeer{}, endpoint_, wake_, cancelled_, log_);
}

}
