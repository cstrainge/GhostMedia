#pragma once

#include "attached_link.h"
#include "input_endpoint.h"
#include "stream_connection.h"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace ghostmedia::win {

// Little enough that a slow network merges movement here instead of delaying it there.
constexpr uint32_t kInputSendBufferBytes = 4'096u;

// Shares input over a connection that is attached already, whoever opened it. Returns soon
// after it is cancelled, which also signals wake, and throws when the connection ends or the
// other end breaks a rule.
void share_input(gm_runtime_tls_session *tls, const InputPeer &peer, InputEndpoint &endpoint, Wake &wake,
                 const std::atomic<bool> &cancelled, const std::function<void(const std::string &)> &log);

// The input connection (docs/12). It runs on its own thread and ends by itself when
// anything is wrong.
class InputConnection final : public StreamConnection {
public:
    using Log = std::function<void(const std::string &)>;

    InputConnection(AttachTarget target, InputEndpoint &endpoint, Log log);
    // Can take the target's silence_ms if the server is not answering.
    ~InputConnection() override;
    InputConnection(const InputConnection &) = delete;
    InputConnection &operator=(const InputConnection &) = delete;

    void cancel() override;
    bool finished() const override { return finished_; }

private:
    void run();
    void exchange();

    const AttachTarget target_;
    InputEndpoint &endpoint_;
    const Log log_;
    Wake wake_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

}
