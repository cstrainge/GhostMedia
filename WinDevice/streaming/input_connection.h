#pragma once

#include "attached_link.h"
#include "input_endpoint.h"
#include "stream_connection.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ghostmedia::win {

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
    void queue(const InputItem &item);

    const AttachTarget target_;
    InputEndpoint &endpoint_;
    const Log log_;
    std::mutex mutex_;
    Wake wake_;
    std::vector<InputItem> outgoing_;
    bool overflowed_ = false;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

}
