#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "lock_screen.h"

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

using namespace std::chrono_literals;

constexpr DWORD kAnswerMs = 100u;
constexpr DWORD kAskMs = 100u;
constexpr auto kRetry = 100ms;

void close(HANDLE &handle) {
    if (handle != nullptr) {
        CloseHandle(handle);
        handle = nullptr;
    }
}

bool belongs_to_system(HANDLE pipe) {
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR security = nullptr;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &security) != ERROR_SUCCESS) {
        return false;
    }
    const bool system = owner != nullptr && IsWellKnownSid(owner, WinLocalSystemSid);
    LocalFree(security);
    return system;
}

bool is_program(HANDLE pipe, const std::wstring &path) {
    ULONG id = 0u;
    if (!GetNamedPipeClientProcessId(pipe, &id)) {
        return false;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    std::array<wchar_t, 32'768u> name{};
    DWORD length = static_cast<DWORD>(name.size());
    const bool same = process != nullptr && QueryFullProcessImageNameW(process, 0u, name.data(), &length) &&
                      CompareStringOrdinal(name.data(), static_cast<int>(length), path.c_str(), static_cast<int>(path.size()), TRUE) == CSTR_EQUAL;
    close(process);
    return same;
}

}

LockScreen::LockScreen(std::wstring pipe, bool system_only) : name_(std::move(pipe)), system_only_(system_only) {}

LockScreen::~LockScreen() {
    detach();
    if (done_ != nullptr) {
        CloseHandle(done_);
    }
}

bool LockScreen::attach() {
    if (pipe_ != nullptr) {
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < next_) {
        return false;
    }
    next_ = now + kRetry;
    if (done_ == nullptr && (done_ = CreateEventW(nullptr, TRUE, FALSE, nullptr)) == nullptr) {
        return false;
    }
    HANDLE pipe = CreateFileW(name_.c_str(), GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES, 0u, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if ((system_only_ && !belongs_to_system(pipe)) || !SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        CloseHandle(pipe);
        return false;
    }
    pipe_ = pipe;
    return true;
}

void LockScreen::detach() {
    if (pipe_ != nullptr) {
        CloseHandle(std::exchange(pipe_, nullptr));
    }
}

std::optional<LockScreen::Point> LockScreen::pointer() {
    const auto reply = ask({});
    return reply && reply->done != 0u ? std::optional(Point{reply->x, reply->y}) : std::nullopt;
}

bool LockScreen::send(LockScreenRequest::Kind kind, int32_t first, int32_t second, bool down) {
    const auto reply = ask({kind, first, second, down ? 1u : 0u});
    return reply && reply->done != 0u;
}

std::optional<LockScreenReply> LockScreen::ask(const LockScreenRequest &request) {
    if (!attach()) {
        return std::nullopt;
    }
    LockScreenRequest sent = request;
    LockScreenReply reply;
    OVERLAPPED call{};
    call.hEvent = done_;
    DWORD size = 0u;
    bool ok = TransactNamedPipe(pipe_, &sent, sizeof(sent), &reply, sizeof(reply), nullptr, &call) != FALSE;
    if (ok || GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(done_, kAnswerMs) != WAIT_OBJECT_0) {
            CancelIoEx(pipe_, &call);
        }
        ok = GetOverlappedResult(pipe_, &call, &size, TRUE) != FALSE && size == sizeof(reply);
    }
    if (!ok) {
        detach();
        return std::nullopt;
    }
    return reply;
}

bool serve_lock_screen(const LockScreenServer &server) {
    // The system owns it. Someone signed in at this PC may connect, but not make another.
    PSECURITY_DESCRIPTOR security = nullptr;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, FALSE};
    if (server.system_only) {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:SYD:P(A;;GA;;;SY)(A;;0x12019b;;;IU)", SDDL_REVISION_1, &security, nullptr)) {
            return false;
        }
        attributes.lpSecurityDescriptor = security;
    }
    HANDLE pipe = CreateNamedPipeW(server.pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1u, 256u, 256u, 0u, &attributes);
    if (security != nullptr) {
        LocalFree(security);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // Waits for a call that has started. False if it failed, or it is time to stop.
    const auto finish = [&](BOOL at_once, OVERLAPPED &call, DWORD &size) {
        if (!at_once && GetLastError() != ERROR_IO_PENDING) {
            return GetLastError() == ERROR_PIPE_CONNECTED;
        }
        while (WaitForSingleObject(done, kAskMs) != WAIT_OBJECT_0) {
            if (!server.go_on()) {
                CancelIoEx(pipe, &call);
                break;
            }
        }
        return GetOverlappedResult(pipe, &call, &size, TRUE) != FALSE;
    };
    while (done != nullptr && server.go_on()) {
        OVERLAPPED call{};
        call.hEvent = done;
        DWORD size = 0u;
        ResetEvent(done);
        if (!finish(ConnectNamedPipe(pipe, &call), call, size)) {
            DisconnectNamedPipe(pipe);
            Sleep(10u);
            continue;
        }
        std::vector<LockScreenRequest> held;
        while ((server.app.empty() || is_program(pipe, server.app)) && server.go_on()) {
            LockScreenRequest request;
            call = {};
            call.hEvent = done;
            ResetEvent(done);
            if (!finish(ReadFile(pipe, &request, sizeof(request), nullptr, &call), call, size) || size != sizeof(request)) {
                break;
            }
            LockScreenReply reply = server.act(request);
            if (request.kind == LockScreenRequest::button || request.kind == LockScreenRequest::key) {
                std::erase_if(held, [&](const LockScreenRequest &one) {
                    return one.kind == request.kind && one.first == request.first && one.second == request.second;
                });
                if (request.down != 0u && reply.done != 0u) {
                    held.push_back(request);
                }
            }
            call = {};
            call.hEvent = done;
            ResetEvent(done);
            if (!finish(WriteFile(pipe, &reply, sizeof(reply), nullptr, &call), call, size)) {
                break;
            }
        }
        for (auto one = held.rbegin(); one != held.rend(); ++one) {
            one->down = 0u;
            (void)server.act(*one);
        }
        DisconnectNamedPipe(pipe);
    }
    close(done);
    CloseHandle(pipe);
    return true;
}

}
