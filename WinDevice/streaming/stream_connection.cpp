#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "stream_connection.h"

#include <windows.h>

#include <stdexcept>

namespace ghostmedia::win {

Wake::Wake()
    : signal_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {
    if (signal_ == nullptr || timer_ == nullptr) {
        close();
        throw std::runtime_error("cannot create a connection's timer");
    }
}

Wake::~Wake() { close(); }

void Wake::signal() { SetEvent(signal_); }

void Wake::wait(std::chrono::milliseconds limit) {
    LARGE_INTEGER due{};
    due.QuadPart = -limit.count() * 10'000;
    const bool timed = SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != FALSE;
    const HANDLE handles[]{signal_, timer_};
    WaitForMultipleObjects(timed ? 2u : 1u, handles, FALSE, static_cast<DWORD>(limit.count()) + 20u);
}

void Wake::close() {
    for (const HANDLE handle : {signal_, timer_}) {
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }
}

}
