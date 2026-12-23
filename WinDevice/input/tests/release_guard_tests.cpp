// Holds F14, which ordinary apps ignore, in a process that is then killed, as in a crash.
// Run it by hand: it presses a real key.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "injector.h"
#include "release_guard.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

using namespace ghostmedia::win;

namespace {

constexpr KeyUsage kF14{0x07u, 0x69u};

bool f14_is(bool down) {
    for (int wait = 0; wait < 400; ++wait) {
        if (((GetAsyncKeyState(VK_F14) & 0x8000) != 0) == down) {
            return true;
        }
        Sleep(5);
    }
    return false;
}

bool ends(const char *how, bool guarded) {
    char path[MAX_PATH]{};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string command = "\"" + std::string(path) + "\" " + (guarded ? "hold" : "hold-unguarded");
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, 0u, nullptr, nullptr, &startup, &process)) {
        return false;
    }
    const bool held = f14_is(true);
    Sleep(100);
    TerminateProcess(process.hProcess, 3u);
    const ULONGLONG begin = GetTickCount64();
    const bool released = f14_is(false);
    std::printf("  %s: held %d, released %d after %llu ms\n", how, held, released, GetTickCount64() - begin);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return held && released;
}

}

int main(int count, char **arguments) {
    if (const auto result = ReleaseGuard::run_if_asked()) {
        return *result;
    }
    if (count == 2) {
        ReleaseGuard guard;
        if (std::strcmp(arguments[1], "hold") == 0 && !guard.start()) {
            return 1;
        }
        guard.key(kF14, true);
        (void)inject_key(kF14, true);
        Sleep(10'000);
        return 1;
    }
    const bool guarded = ends("a killed program with the guard", true);
    const bool unguarded = ends("without it, to prove that the test can fail", false);
    (void)inject_key(kF14, false);
    const bool passed = guarded && !unguarded && f14_is(false);
    std::puts(passed ? "all release guard tests passed" : "release guard tests FAILED");
    return passed ? 0 : 1;
}
