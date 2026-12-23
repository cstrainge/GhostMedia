#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "input_connection.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <utility>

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
// Little enough that a slow network merges movement here instead of delaying it there.
constexpr uint32_t kSendBufferBytes = 4'096u;

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

}

// Waits for a signal or a precise time. A condition variable would round 2 ms up to 15.
class InputConnection::Wake {
public:
    Wake()
        : signal_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
          timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {
        if (signal_ == nullptr || timer_ == nullptr) {
            close();
            throw std::runtime_error("cannot create the mouse connection's timer");
        }
    }
    ~Wake() { close(); }
    Wake(const Wake &) = delete;
    Wake &operator=(const Wake &) = delete;

    void signal() { SetEvent(signal_); }
    void wait(std::chrono::milliseconds limit) {
        LARGE_INTEGER due{};
        due.QuadPart = -limit.count() * 10'000;
        const bool timed = SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != FALSE;
        const HANDLE handles[]{signal_, timer_};
        WaitForMultipleObjects(timed ? 2u : 1u, handles, FALSE, static_cast<DWORD>(limit.count()) + 20u);
    }

private:
    void close() {
        for (const HANDLE handle : {signal_, timer_}) {
            if (handle != nullptr) {
                CloseHandle(handle);
            }
        }
    }
    HANDLE signal_;
    HANDLE timer_;
};

InputConnection::InputConnection(AttachTarget target, InputEndpoint &endpoint, Log log)
    : target_(std::move(target)), endpoint_(endpoint), log_(std::move(log)), wake_(std::make_unique<Wake>()), thread_([this] { run(); }) {}

InputConnection::~InputConnection() {
    cancel();
    thread_.join();
}

void InputConnection::cancel() {
    cancelled_ = true;
    wake_->signal();
}

void InputConnection::queue(const InputItem &item) {
    {
        const auto *const message = std::get_if<gm_input_message>(&item);
        const std::lock_guard lock(mutex_);
        // Totals make an unsent movement worthless once there is a newer one.
        const auto *const last = outgoing_.empty() ? nullptr : std::get_if<gm_input_message>(&outgoing_.back());
        if (message != nullptr && last != nullptr && message->kind == GM_INPUT_MOVE && last->kind == GM_INPUT_MOVE &&
            last->control == message->control) {
            outgoing_.back() = item;
        } else if (outgoing_.size() < kMaxQueued) {
            outgoing_.push_back(item);
        } else {
            overflowed_ = true; // A missing click would be worse than a new connection.
        }
    }
    wake_->signal();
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
    const AttachedLink link(target_, kSendBufferBytes);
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

    struct Delivery {
        Delivery(InputEndpoint &sink, InputEndpoint::Send send) : endpoint(sink) { endpoint.begin(std::move(send)); }
        ~Delivery() { endpoint.end(); }
        InputEndpoint &endpoint;
    };
    const Delivery delivery(endpoint_, [this](const InputItem &item) { queue(item); });
    log_("the mouse can cross to the other computer");

    uint32_t sent = 0u;
    uint32_t received = 0u;
    std::array<uint8_t, GM_INPUT_MESSAGE_BYTES> incoming{};
    size_t collected = 0u;
    std::vector<InputItem> batch;
    std::vector<uint8_t> wire;
    auto last_sent = Clock::now() - kActiveFor;
    while (!cancelled_) {
        wake_->wait(Clock::now() - last_sent < kActiveFor ? kActivePoll : kIdlePoll);
        batch.clear();
        {
            const std::lock_guard lock(mutex_);
            batch.swap(outgoing_);
            if (overflowed_) {
                throw std::runtime_error("the network is too slow");
            }
        }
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
            require(gm_runtime_tls_send_all(link.tls(), gm_bytes{wire.data(), wire.size()}), "send");
            last_sent = Clock::now();
        }
        while (!cancelled_) {
            size_t count = 0u;
            require(gm_runtime_tls_receive_within(
                        link.tls(), 0u, gm_mut_bytes{incoming.data() + collected, incoming.size() - collected}, &count),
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
                endpoint_.received(message);
            };
            if (incoming[0] >= GM_INPUT_MONITOR && incoming[0] <= GM_INPUT_PLACE) {
                deliver(gm_desk_message{}, gm_desk_decode_message);
            } else {
                deliver(gm_input_message{}, gm_input_decode_message);
            }
        }
        if (endpoint_.failed()) {
            throw std::runtime_error("the other computer broke the rules");
        }
    }
}

}
