#pragma once

#include "key_map.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace ghostmedia::win {

// An ordinary program cannot reach the lock screen. While the PC is locked, the service in
// ../lockscreen runs a helper there as the system, and the app passes its input to it here.
inline constexpr wchar_t kLockScreenPipe[] = L"\\\\.\\pipe\\GhostMediaLockScreen";

struct LockScreenRequest {
    enum Kind : uint32_t { pointer = 1, place, move, button, wheel, key };
    uint32_t kind = pointer;
    int32_t first = 0;   // x, vertical, button, or a key's page.
    int32_t second = 0;  // y, horizontal, or a key's usage.
    uint32_t down = 0u;
};
struct LockScreenReply {
    uint32_t done = 0u; // 0 if the PC has no such key, or is not locked.
    int32_t x = 0;
    int32_t y = 0;
};

// The app's end. Use it from one thread. No call takes much longer than 100 ms.
class LockScreen {
public:
    struct Point {
        int32_t x;
        int32_t y;
    };
    // Passwords go through here, so only a pipe that belongs to the system is trusted.
    explicit LockScreen(std::wstring pipe = kLockScreenPipe, bool system_only = true);
    ~LockScreen();
    LockScreen(const LockScreen &) = delete;
    LockScreen &operator=(const LockScreen &) = delete;

    // Connects if it can. Returns false while there is no helper.
    bool attach();
    void detach();
    bool attached() const { return pipe_ != nullptr; }

    std::optional<Point> pointer();
    bool send(LockScreenRequest::Kind kind, int32_t first, int32_t second = 0, bool down = false);

private:
    std::optional<LockScreenReply> ask(const LockScreenRequest &request);

    const std::wstring name_;
    const bool system_only_;
    void *pipe_ = nullptr;
    void *done_ = nullptr;
    std::chrono::steady_clock::time_point next_{};
};

// The helper's end. Serves one app at a time until `go_on` returns false, which it asks about
// ten times a second. Releases whatever the app held down when it leaves.
struct LockScreenServer {
    std::wstring pipe = kLockScreenPipe;
    bool system_only = true;
    std::wstring app; // The only program that may connect, or empty for any.
    std::function<bool()> go_on;
    std::function<LockScreenReply(const LockScreenRequest &)> act;
};
// Returns false if the pipe could not be made.
bool serve_lock_screen(const LockScreenServer &server);

}
