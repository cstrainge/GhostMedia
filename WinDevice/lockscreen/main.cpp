// Two programs in one. The service waits for the PC to be locked, and then starts the helper
// on the locked screen, as the system. The helper does what GhostMedia.exe asks, and ends when
// the PC is unlocked. It never acts on an unlocked PC: there it could answer permission
// prompts for any program that got hold of it.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "injector.h"
#include "lock_screen.h"

#include <windows.h>

#include <wtsapi32.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <optional>
#include <string>

namespace {

using namespace ghostmedia::win;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

wchar_t kService[] = L"GhostMediaLockScreen";
constexpr wchar_t kHelper[] = L"--lock-screen";
constexpr DWORD kNoSession = 0xFFFF'FFFFu;

std::wstring own_path() {
    std::array<wchar_t, 32'768u> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    return length < path.size() ? std::wstring(path.data(), length) : std::wstring();
}

bool is_locked(DWORD session) {
    WTSINFOEXW *info = nullptr;
    DWORD size = 0u;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSSessionInfoEx, reinterpret_cast<LPWSTR *>(&info), &size)) {
        return false;
    }
    const bool locked = info->Level == 1u && info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK &&
                        info->Data.WTSInfoExLevel1.UserName[0] != L'\0';
    WTSFreeMemory(info);
    return locked;
}

// The helper.

// The picture and the password box can be on different desktops. Input goes to this thread's.
bool follow_desktop() {
    thread_local HDESK used = nullptr;
    const HDESK shown = OpenInputDesktop(0u, FALSE, GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE);
    if (shown == nullptr) {
        return false;
    }
    if (!SetThreadDesktop(shown)) {
        CloseDesktop(shown);
        return false;
    }
    if (used != nullptr) {
        CloseDesktop(used);
    }
    used = shown;
    return true;
}

LockScreenReply act(const LockScreenRequest &request) {
    LockScreenReply reply;
    if (!follow_desktop()) {
        return reply;
    }
    reply.done = 1u;
    switch (request.kind) {
    case LockScreenRequest::pointer: {
        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        reply.done = GetCursorInfo(&cursor) ? 1u : 0u;
        reply.x = cursor.ptScreenPos.x;
        reply.y = cursor.ptScreenPos.y;
        break;
    }
    case LockScreenRequest::place:
        SetThreadExecutionState(ES_DISPLAY_REQUIRED); // Once, for a display that is asleep.
        reply.done = SetCursorPos(request.first, request.second) ? 1u : 0u;
        break;
    case LockScreenRequest::move: inject_movement(request.first, request.second); break;
    case LockScreenRequest::wheel: inject_wheel(request.first, request.second); break;
    case LockScreenRequest::button: inject_button(static_cast<uint32_t>(request.first), request.down != 0u); break;
    case LockScreenRequest::key:
        reply.done = inject_key({static_cast<uint32_t>(request.first), static_cast<uint32_t>(request.second)}, request.down != 0u) ? 1u : 0u;
        break;
    default: reply.done = 0u; break;
    }
    return reply;
}

int run_helper() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // The app's pixels.
    const std::wstring path = own_path();
    const auto began = Clock::now();
    auto asked = Clock::time_point{};
    bool locked = false, was_locked = false;
    LockScreenServer server;
    server.app = path.substr(0u, path.find_last_of(L'\\') + 1u) + L"GhostMedia.exe";
    server.go_on = [&] {
        const auto now = Clock::now();
        if (now - asked >= 50ms) {
            asked = now;
            locked = is_locked(WTS_CURRENT_SESSION);
            was_locked = was_locked || locked;
        }
        return locked || (!was_locked && now - began < 3s); // Windows may be a moment late.
    };
    server.act = [&](const LockScreenRequest &request) {
        const bool lets_go = request.down == 0u && (request.kind == LockScreenRequest::button || request.kind == LockScreenRequest::key);
        return locked || lets_go ? act(request) : LockScreenReply{};
    };
    return serve_lock_screen(server) ? 0 : 1;
}

// The service.

SERVICE_STATUS_HANDLE status_handle = nullptr;
HANDLE changed = nullptr;
std::atomic<bool> stopping{false};
std::atomic<DWORD> locked_session{kNoSession};

void report(DWORD state) {
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE : 0u;
    status.dwWaitHint = 5000u;
    SetServiceStatus(status_handle, &status);
}

DWORD WINAPI control(DWORD code, DWORD event, LPVOID detail, LPVOID) {
    switch (code) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        report(SERVICE_STOP_PENDING);
        stopping = true;
        SetEvent(changed);
        return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE: {
        DWORD session = static_cast<const WTSSESSION_NOTIFICATION *>(detail)->dwSessionId;
        if (event == WTS_SESSION_LOCK || (event == WTS_CONSOLE_CONNECT && is_locked(session))) {
            locked_session = session;
        } else if (event == WTS_SESSION_UNLOCK || event == WTS_SESSION_LOGOFF || event == WTS_CONSOLE_DISCONNECT) {
            locked_session.compare_exchange_strong(session, kNoSession);
        }
        SetEvent(changed);
        return NO_ERROR;
    }
    case SERVICE_CONTROL_INTERROGATE: return NO_ERROR;
    default: return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

// This program again, still as the system, but in the user's session.
HANDLE start_helper(DWORD session) {
    HANDLE own = nullptr, token = nullptr;
    PROCESS_INFORMATION process{};
    const std::wstring path = own_path();
    std::wstring command = L"\"" + path + L"\" " + kHelper;
    wchar_t desktop[] = L"winsta0\\winlogon";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = desktop;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &own) &&
        DuplicateTokenEx(own, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &token) &&
        SetTokenInformation(token, TokenSessionId, &session, sizeof(session)) &&
        CreateProcessAsUserW(token, path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
    }
    if (token != nullptr) {
        CloseHandle(token);
    }
    if (own != nullptr) {
        CloseHandle(own);
    }
    return process.hProcess;
}

void WINAPI run_service(DWORD, LPWSTR *) {
    changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    status_handle = RegisterServiceCtrlHandlerExW(kService, control, nullptr);
    if (status_handle == nullptr || changed == nullptr) {
        return;
    }
    report(SERVICE_RUNNING);
    const DWORD console = WTSGetActiveConsoleSessionId();
    if (console != kNoSession && is_locked(console)) {
        locked_session = console;
    }
    HANDLE helper = nullptr;
    while (!stopping) {
        const DWORD session = locked_session;
        if (helper == nullptr && session != kNoSession && session == WTSGetActiveConsoleSessionId()) {
            helper = start_helper(session);
        }
        const HANDLE handles[]{changed, helper};
        const DWORD wait = helper == nullptr && session != kNoSession ? 1000u : INFINITE;
        if (WaitForMultipleObjects(helper != nullptr ? 2u : 1u, handles, FALSE, wait) == WAIT_OBJECT_0 + 1u) {
            CloseHandle(helper);
            helper = nullptr;
            WaitForSingleObject(changed, 250u); // Do not start it over and over if it cannot run.
        }
    }
    if (helper != nullptr) {
        TerminateProcess(helper, 0u);
        CloseHandle(helper);
    }
    report(SERVICE_STOPPED);
}

}

int wmain(int count, wchar_t **arguments) {
    if (count == 2 && std::wcscmp(arguments[1], kHelper) == 0) {
        return run_helper();
    }
    const SERVICE_TABLE_ENTRYW table[]{{kService, run_service}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
