#include "packet_pacer.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <avrt.h>

#include <stdexcept>
#include <string>

namespace ghostmedia::win {

PacketPacer::PacketPacer()
    : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_ALL_ACCESS)) {
    if (timer_ == nullptr) {
        throw std::runtime_error("high-resolution timer unavailable (" +
                                 std::to_string(GetLastError()) + ')');
    }
}

PacketPacer::~PacketPacer() {
    CloseHandle(timer_);
}

void PacketPacer::wait_until(Clock::time_point deadline) {
    using Ticks = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
    for (;;) {
        const auto remaining = std::chrono::ceil<Ticks>(deadline - Clock::now());
        if (remaining.count() <= 0) {
            return;
        }
        LARGE_INTEGER due{};
        due.QuadPart = -remaining.count();
        if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0) == 0 ||
            WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0) {
            throw std::runtime_error("packet timer failed (" + std::to_string(GetLastError()) + ')');
        }
    }
}

AudioThreadPriority::AudioThreadPriority() {
    DWORD task_index = 0;
    handle_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
}

AudioThreadPriority::~AudioThreadPriority() {
    if (handle_ != nullptr) {
        AvRevertMmThreadCharacteristics(handle_);
    }
}

}
