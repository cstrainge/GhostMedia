#include "lock_screen.h"

#include <windows.h>

#include <atomic>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ghostmedia::win;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::cout << "FAIL: " << what << '\n';
        ++failures;
    }
}

template <typename Condition> bool soon(Condition condition) {
    for (int step = 0; step < 300; ++step) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

// A helper that only writes down what it is asked.
struct Helper {
    explicit Helper(std::wstring app = {}) {
        LockScreenServer server;
        server.pipe = pipe;
        server.system_only = false;
        server.app = std::move(app);
        server.go_on = [this] { return !stop; };
        server.act = [this](const LockScreenRequest &request) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            std::lock_guard lock(mutex);
            seen.push_back(request);
            return LockScreenReply{request.second == 99 ? 0u : 1u, 12, -34};
        };
        thread = std::thread([server] { (void)serve_lock_screen(server); });
    }
    ~Helper() {
        stop = true;
        thread.join();
    }
    bool saw(uint32_t kind, int32_t first, int32_t second, uint32_t down) {
        std::lock_guard lock(mutex);
        for (const auto &one : seen) {
            if (one.kind == kind && one.first == first && one.second == second && one.down == down) {
                return true;
            }
        }
        return false;
    }
    const std::wstring pipe = L"\\\\.\\pipe\\GhostMediaLockScreenTest" + std::to_wstring(GetCurrentProcessId());
    std::atomic<bool> stop{false};
    std::atomic<int> delay{0};
    std::mutex mutex;
    std::vector<LockScreenRequest> seen;
    std::thread thread;
};

void test_passes_input_and_releases_it() {
    Helper helper;
    {
        LockScreen app(helper.pipe, false);
        check(soon([&] { return app.attach(); }), "the app connects");
        const auto at = app.pointer();
        check(at && at->x == 12 && at->y == -34, "the pointer's place comes back");
        check(app.send(LockScreenRequest::move, -5, 7) && helper.saw(LockScreenRequest::move, -5, 7, 0u), "movement arrives");
        check(app.send(LockScreenRequest::key, 7, 4, true) && app.send(LockScreenRequest::key, 7, 4, false), "a key is pressed and released");
        check(!app.send(LockScreenRequest::key, 7, 99, true), "an unknown key is reported");
        check(app.send(LockScreenRequest::key, 7, 0xE1, true) && app.send(LockScreenRequest::button, 1, 0, true), "two things stay held");
        check(!helper.saw(LockScreenRequest::key, 7, 0xE1, 0u), "and nothing releases them yet");
    }
    check(soon([&] { return helper.saw(LockScreenRequest::key, 7, 0xE1, 0u) && helper.saw(LockScreenRequest::button, 1, 0, 0u); }),
          "both are released when the app goes away");
    LockScreen again(helper.pipe, false);
    check(soon([&] { return again.pointer().has_value(); }), "the app can connect again");
}

void test_trust() {
    {
        Helper helper;
        LockScreen app(helper.pipe);
        std::this_thread::sleep_for(300ms);
        check(!app.attach(), "a pipe that is not the system's gets no password");
    }
    Helper helper(L"C:\\Somewhere\\GhostMedia.exe");
    LockScreen app(helper.pipe, false);
    (void)soon([&] { return app.attach(); });
    check(!app.pointer() && !app.send(LockScreenRequest::key, 7, 4, true), "another program is refused");
    check(!helper.saw(LockScreenRequest::key, 7, 4, 1u), "and types nothing");
}

void test_never_waits_long() {
    Helper helper;
    LockScreen app(helper.pipe, false);
    check(soon([&] { return app.attach(); }), "the app connects to the slow helper");
    helper.delay = 600;
    const auto began = std::chrono::steady_clock::now();
    check(!app.pointer() && !app.attached(), "a helper that hangs is dropped");
    check(std::chrono::steady_clock::now() - began < 400ms, "without holding up the mouse");
}

}

int main() {
    test_passes_input_and_releases_it();
    test_trust();
    test_never_waits_long();
    std::cout << (failures == 0 ? "lock screen tests passed\n" : "lock screen tests failed\n");
    return failures == 0 ? 0 : 1;
}
