#include "picture_reader.h"

#include "camera_pipe.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>
#include <stdexcept>

namespace ghostmedia::win {
namespace {
constexpr DWORD kReconnectMs = 200u;
// The app repeats pictures at least every second, so this means that they have ended.
constexpr auto kStale = std::chrono::seconds(3);
}

PictureReader::PictureReader(const wchar_t *pipe_name)
    : pipe_name_(pipe_name), stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      read_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), latest_(kCameraPictureBytes) {
    if (stop_event_ == nullptr || read_event_ == nullptr) {
        throw std::runtime_error("could not create events");
    }
    thread_ = std::thread([this] { run(); });
}

PictureReader::~PictureReader() {
    cancel();
    SetEvent(stop_event_);
    thread_.join();
    CloseHandle(read_event_);
    CloseHandle(stop_event_);
}

void PictureReader::cancel() {
    {
        const std::lock_guard lock(mutex_);
        cancelled_ = true;
    }
    changed_.notify_all();
}

bool PictureReader::wait_for_picture(uint64_t &number, std::chrono::steady_clock::time_point until, uint8_t *output,
                                     long pitch) {
    std::unique_lock lock(mutex_);
    changed_.wait_until(lock, until, [&] { return cancelled_ || number_ > number; });
    if (number_ == 0u || std::chrono::steady_clock::now() - received_ > kStale) {
        return false;
    }
    for (unsigned row = 0u; row < kCameraHeight * 3u / 2u; ++row) {
        std::memcpy(output + static_cast<ptrdiff_t>(pitch) * row, latest_.data() + size_t{row} * kCameraWidth,
                    kCameraWidth);
    }
    number = number_;
    return true;
}

bool PictureReader::read(void *pipe, void *output, uint32_t bytes) {
    auto *next = static_cast<uint8_t *>(output);
    while (bytes != 0u) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = read_event_;
        DWORD done = 0u;
        if (!ReadFile(pipe, next, bytes, nullptr, &overlapped) && GetLastError() != ERROR_IO_PENDING) {
            return false;
        }
        const HANDLE events[] = {stop_event_, read_event_};
        const bool stopping = WaitForMultipleObjects(2u, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1u;
        if (stopping) {
            CancelIoEx(pipe, &overlapped);
        }
        if (!GetOverlappedResult(pipe, &overlapped, &done, TRUE) || done == 0u || stopping) {
            return false;
        }
        next += done;
        bytes -= done;
    }
    return true;
}

void PictureReader::run() {
    std::vector<uint8_t> incoming(kCameraPictureBytes);
    do {
        // The app may look at who connected, but must not be able to act as this service.
        const HANDLE pipe = CreateFileW(pipe_name_, GENERIC_READ, 0u, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            continue; // The app is not running, or is serving somebody else.
        }
        CameraPipeHeader header{};
        while (read(pipe, &header, sizeof(header)) && header.magic == kCameraPipeMagic && header.width == kCameraWidth &&
               header.height == kCameraHeight && header.bytes == kCameraPictureBytes &&
               read(pipe, incoming.data(), header.bytes)) {
            {
                const std::lock_guard lock(mutex_);
                latest_.swap(incoming);
                ++number_;
                received_ = std::chrono::steady_clock::now();
            }
            changed_.notify_all();
        }
        CloseHandle(pipe);
        const std::lock_guard lock(mutex_);
        received_ = {}; // Do not keep showing the last picture.
    } while (WaitForSingleObject(stop_event_, kReconnectMs) == WAIT_TIMEOUT);
}

}
