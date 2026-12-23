#pragma once

#include <ghostmedia/gm_core.h>

#include <functional>
#include <variant>

namespace ghostmedia::win {

// Everything that the input connection carries.
using InputItem = std::variant<gm_input_message, gm_desk_message>;

// Where a session delivers the input connection. Called by one thread at a time, except
// enabled(), which any thread may call.
class InputEndpoint {
public:
    // Only queues the message, so it never waits. Its sequence number is filled in later.
    using Send = std::function<void(const InputItem &)>;

    virtual ~InputEndpoint() = default;
    // Whether the user shares the mouse now.
    virtual bool enabled() const = 0;
    // A connection is ready. send may be called from any thread until end() returns.
    virtual void begin(Send send) = 0;
    virtual void received(const InputItem &item) = 0;
    // True after the other computer broke the rules. The connection is then closed.
    virtual bool failed() const = 0;
    virtual void end() = 0;
};

}
