#pragma once

#include "attached_link.h"
#include "clipboard_exchange.h"
#include "stream_connection.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace ghostmedia::win {

// Where a session delivers the clipboard connection.
class ClipboardEndpoint : public ClipboardHost {
public:
    // Whether the user shares the clipboard now. Any thread may call it.
    virtual bool enabled() const = 0;
    virtual ClipboardGroup &group() = 0;
    // A connection is ready. The exchange may be used until, and harmlessly after, its end().
    // There can be one for each computer.
    virtual void begin(std::shared_ptr<ClipboardExchange> exchange) = 0;
    virtual void end(const std::shared_ptr<ClipboardExchange> &exchange) = 0;
};

// Shares the clipboard over a connection that is attached already, whoever opened it. Returns
// when it is cancelled, and throws when the connection ends or the other end breaks the rules.
void share_clipboard(gm_runtime_tls_session *tls, const ClipboardKey &peer, ClipboardEndpoint &endpoint, Wake &wake,
                     const std::atomic<bool> &cancelled);
// Little enough that a large image does not fill the network's queues ahead of the sound.
constexpr uint32_t kClipboardSendBufferBytes = 131'072u;

// The clipboard connection (docs/12 section 8). It never logs what is copied.
class ClipboardConnection final : public StreamConnection {
public:
    using Log = std::function<void(const std::string &)>;

    ClipboardConnection(AttachTarget target, ClipboardEndpoint &endpoint, Log log);
    // Can take the target's silence_ms if the server is not answering.
    ~ClipboardConnection() override;
    ClipboardConnection(const ClipboardConnection &) = delete;
    ClipboardConnection &operator=(const ClipboardConnection &) = delete;

    void cancel() override;
    bool finished() const override { return finished_; }

private:
    void run();
    void exchange();

    const AttachTarget target_;
    ClipboardEndpoint &endpoint_;
    const Log log_;
    Wake wake_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

}
