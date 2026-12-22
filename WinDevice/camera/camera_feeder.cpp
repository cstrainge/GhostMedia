#include "camera_feeder.h"

#include "camera_pipe.h"
#include "video_decoder.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

using std::chrono::milliseconds;

// Windows shares one connection between apps. The second is for a new one that starts
// before the old one has ended.
constexpr DWORD kInstances = 2u;
constexpr DWORD kWriteTimeoutMs = 1'000u;
constexpr auto kDisconnectPoll = milliseconds(50);
constexpr size_t kMaxPictures = 30u; // More would mean that the delay is far too long.

// Only this user and the Windows camera service may use the pipe.
PSECURITY_DESCRIPTOR make_security() {
    HANDLE token = nullptr;
    alignas(TOKEN_USER) uint8_t buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size = 0u;
    LPWSTR sid = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size)) {
            (void)ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER *>(buffer)->User.Sid, &sid);
        }
        CloseHandle(token);
    }
    if (sid == nullptr) {
        throw std::runtime_error("could not read the current user");
    }
    const std::wstring rules = L"D:P(A;;GA;;;" + std::wstring(sid) + L")(A;;GR;;;LS)(A;;GR;;;SY)";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        throw std::runtime_error("could not protect the camera pipe");
    }
    return descriptor;
}

}

CameraFeeder::CameraFeeder(milliseconds delay, Log log) : CameraFeeder(kCameraPipeName, delay, std::move(log)) {}

CameraFeeder::CameraFeeder(std::wstring pipe_name, milliseconds delay, Log log)
    : pipe_name_(std::move(pipe_name)), delay_(delay), log_(std::move(log)), stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    if (stop_event_ == nullptr) {
        throw std::runtime_error("could not create an event");
    }
    for (DWORD index = 0u; index < kInstances; ++index) {
        threads_.emplace_back([this] {
            try {
                serve();
            } catch (const std::exception &error) {
                log_(std::string("the camera is unavailable: ") + error.what());
            }
        });
    }
}

CameraFeeder::~CameraFeeder() {
    {
        const std::lock_guard lock(mutex_);
        closing_ = true;
    }
    changed_.notify_all();
    SetEvent(stop_event_);
    for (std::thread &thread : threads_) {
        thread.join();
    }
    CloseHandle(stop_event_);
}

void CameraFeeder::begin() { decoder_ = std::make_unique<VideoDecoder>(kCameraWidth, kCameraHeight); }

bool CameraFeeder::frame(std::span<const uint8_t> access_unit) {
    std::vector<uint8_t> picture;
    switch (decoder_->decode(access_unit, picture)) {
    case VideoDecoder::Result::picture:
        show(std::move(picture));
        return true;
    case VideoDecoder::Result::nothing_yet:
        return true;
    default:
        return false;
    }
}

void CameraFeeder::end() {
    decoder_.reset();
    const std::lock_guard lock(mutex_);
    pictures_.clear(); // The next app must not see an old picture.
}

void CameraFeeder::show(std::vector<uint8_t> picture) {
    if (picture.size() != kCameraPictureBytes) {
        throw std::invalid_argument("a camera picture has the wrong size");
    }
    {
        const std::lock_guard lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        pictures_.push_back({now + delay_, ++number_, std::make_shared<const std::vector<uint8_t>>(std::move(picture))});
        while (pictures_.size() > kMaxPictures || (pictures_.size() > 1u && pictures_[1].due <= now)) {
            pictures_.pop_front();
        }
    }
    ++shown_;
    changed_.notify_all();
}

void CameraFeeder::count_client(int change) {
    const std::lock_guard lock(mutex_);
    clients_ += change;
    if (clients_ == 0) {
        in_use_ = 0u;
    } else if (in_use_ == 0u) {
        in_use_ = ++uses_;
    }
}

bool CameraFeeder::write(void *pipe, void *io_event, const void *data, uint32_t bytes) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = io_event;
    if (!WriteFile(pipe, data, bytes, nullptr, &overlapped) && GetLastError() != ERROR_IO_PENDING) {
        return false;
    }
    const HANDLE events[] = {stop_event_, io_event};
    const bool finished = WaitForMultipleObjects(2u, events, FALSE, kWriteTimeoutMs) == WAIT_OBJECT_0 + 1u;
    if (!finished) {
        CancelIoEx(pipe, &overlapped);
    }
    DWORD done = 0u;
    return GetOverlappedResult(pipe, &overlapped, &done, TRUE) && finished && done == bytes;
}

void CameraFeeder::serve_client(void *pipe, void *io_event) {
    const CameraPipeHeader header{kCameraPipeMagic, kCameraWidth, kCameraHeight,
                                  static_cast<uint32_t>(kCameraPictureBytes)};
    uint64_t sent = 0u;
    for (;;) {
        std::shared_ptr<const std::vector<uint8_t>> picture;
        {
            std::unique_lock lock(mutex_);
            const auto poll = std::chrono::steady_clock::now() + kDisconnectPoll;
            for (;;) {
                if (closing_) {
                    return;
                }
                const auto now = std::chrono::steady_clock::now();
                auto wake = poll;
                for (const Picture &next : pictures_) {
                    if (next.number <= sent) {
                        continue;
                    }
                    if (next.due > now) {
                        wake = std::min(wake, next.due);
                        break;
                    }
                    picture = next.data; // Skips any that this client was too slow for.
                    sent = next.number;
                }
                if (picture || now >= poll) {
                    break;
                }
                changed_.wait_until(lock, wake);
            }
        }
        if (!picture) {
            if (!PeekNamedPipe(pipe, nullptr, 0u, nullptr, nullptr, nullptr)) {
                return; // The camera was closed.
            }
        } else if (!write(pipe, io_event, &header, sizeof(header)) ||
                   !write(pipe, io_event, picture->data(), header.bytes)) {
            return;
        }
    }
}

void CameraFeeder::serve() {
    const std::unique_ptr<void, decltype(&LocalFree)> security(make_security(), &LocalFree);
    const std::unique_ptr<void, decltype(&CloseHandle)> io_event(CreateEventW(nullptr, TRUE, FALSE, nullptr), &CloseHandle);
    if (io_event == nullptr) {
        throw std::runtime_error("could not create an event");
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.get(), FALSE};
    while (WaitForSingleObject(stop_event_, 0u) == WAIT_TIMEOUT) {
        const HANDLE pipe = CreateNamedPipeW(pipe_name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                             PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, kInstances,
                                             static_cast<DWORD>(kCameraPictureBytes), 0u, 0u, &attributes);
        if (pipe == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            {
                const std::lock_guard lock(mutex_);
                if (!std::exchange(problem_logged_, true)) {
                    log_("could not create the camera pipe: error " + std::to_string(error));
                }
            }
            (void)WaitForSingleObject(stop_event_, 5'000u); // Another copy of the app may be ending.
            continue;
        }
        OVERLAPPED overlapped{};
        overlapped.hEvent = io_event.get();
        bool connected = ConnectNamedPipe(pipe, &overlapped) != FALSE;
        const DWORD error = connected ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (error == ERROR_IO_PENDING) {
            const HANDLE events[] = {stop_event_, io_event.get()};
            const bool finished = WaitForMultipleObjects(2u, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1u;
            if (!finished) {
                CancelIoEx(pipe, &overlapped);
            }
            DWORD ignored = 0u;
            connected = GetOverlappedResult(pipe, &overlapped, &ignored, TRUE) && finished;
        }
        if (connected) {
            count_client(1);
            serve_client(pipe, io_event.get());
            count_client(-1);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

}
