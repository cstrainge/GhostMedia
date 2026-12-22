#pragma once

#include <ghostmedia/gm_core.h>

#include <functional>

namespace ghostmedia::win {

// Where a session delivers the input connection. Called by one thread at a time, except
// enabled(), which any thread may call.
class InputEndpoint {
public:
    // Only queues the message, so it never waits. Its sequence number is filled in later.
    using Send = std::function<void(const gm_input_message &)>;

    virtual ~InputEndpoint() = default;
    // Whether the user shares the mouse now.
    virtual bool enabled() const = 0;
    // A connection is ready. send may be called from any thread until end() returns.
    virtual void begin(Send send) = 0;
    virtual void received(const gm_input_message &message) = 0;
    // True after the other computer broke the rules. The connection is then closed.
    virtual bool failed() const = 0;
    virtual void end() = 0;
};

}
