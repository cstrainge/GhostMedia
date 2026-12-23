#pragma once

#include <chrono>

namespace ghostmedia::win {

// A stream's own connection, running on its own thread until something ends it.
class StreamConnection {
public:
    virtual ~StreamConnection() = default;
    virtual void cancel() = 0;
    virtual bool finished() const = 0;
};

// Waits for a signal or a precise time. A condition variable would round 2 ms up to 15.
class Wake {
public:
    Wake();
    ~Wake();
    Wake(const Wake &) = delete;
    Wake &operator=(const Wake &) = delete;

    void signal();
    void wait(std::chrono::milliseconds limit);

private:
    void close();
    void *signal_;
    void *timer_;
};

}
