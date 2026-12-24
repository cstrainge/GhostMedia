// The GhostMedia tray app: streams this PC's audio to the paired server while it runs.

#include "desk_window.h"
#include "pair_window.h"
#include "pairing_store.h"
#include "release_guard.h"
#include "route_window.h"
#include "streamer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>

namespace {
using namespace ghostmedia::win;

const wchar_t *const kName = trial() ? L"GhostMedia trial" : L"GhostMedia";
const wchar_t *const kWindowClass = trial() ? L"GhostMediaTrialTray" : L"GhostMediaTray";
const wchar_t *const kSettingsKey = trial() ? L"Software\\GhostMedia trial" : L"Software\\GhostMedia";
const wchar_t *const kDesksKey = trial() ? L"Software\\GhostMedia trial\\Desks" : L"Software\\GhostMedia\\Desks"; // One value per paired computer.
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr UINT kTrayMessage = WM_APP + 1u;
constexpr UINT_PTR kRefreshTimer = 1u;
constexpr UINT kAutostart = 1u;
constexpr UINT kOpenLog = 2u;
constexpr UINT kQuit = 3u;  // Install-App.ps1 sends this too.
constexpr UINT kPair = 4u;
constexpr UINT kConnections = 5u;
constexpr UINT kArrange = 6u;
constexpr UINT kStopClipboard = 7u;
constexpr UINT kStopControl = 8u;
constexpr wchar_t kControlStopped[] = L"StopControl";
constexpr wchar_t kClipboardStopped[] = L"StopClipboard";
constexpr uint16_t kDefaultPort = 51837u;

std::unique_ptr<LogFile> log_file;
std::unique_ptr<DeskKeeper> desk;
std::unique_ptr<Streamer> streamer;
NOTIFYICONDATAW tray{};
UINT taskbar_created = 0u;

std::wstring widen(const std::string &text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

std::wstring read_text(const wchar_t *key, const wchar_t *name) {
    wchar_t text[4096]{};
    DWORD size = sizeof(text);
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, nullptr, text, &size);
    return status == ERROR_SUCCESS ? text : L"";
}

bool write_text(const wchar_t *key, const wchar_t *name, const std::wstring &text) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, text.c_str(),
                           static_cast<DWORD>((text.size() + 1u) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

void save_address(const std::string &host, uint16_t port) {
    if (!write_text(kSettingsKey, L"Host", widen(host)) || !write_text(kSettingsKey, L"Port", std::to_wstring(port))) {
        log_file->write("could not save the server's address");
    }
}

std::filesystem::path program_path() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

std::wstring start_command() { return L"\"" + program_path().wstring() + L"\""; }

bool starts_at_sign_in() { return read_text(kRunKey, kName) == start_command(); }

void set_start_at_sign_in(bool enabled) {
    const bool saved = enabled ? write_text(kRunKey, kName, start_command())
                               : RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kName) == ERROR_SUCCESS;
    log_file->write(!saved ? "could not change starting at sign-in"
                           : enabled ? "starts at sign-in from now on" : "no longer starts at sign-in");
}

// Something that the user of this PC has stopped, until they start it again.
bool stopped(const wchar_t *name) { return read_text(kSettingsKey, name) == L"1"; }

bool set_stopped(const wchar_t *name, bool stop) {
    if (!write_text(kSettingsKey, name, stop ? L"1" : L"0")) {
        log_file->write("could not save what is stopped on this PC");
        return false;
    }
    return true;
}

Streamer::OldChoices old_choices() {
    constexpr const wchar_t *kNames[] = {L"ShareMouse", L"AllowControl", L"ShareClipboard"};
    Streamer::OldChoices old;
    old.any = std::any_of(std::begin(kNames), std::end(kNames), [](const wchar_t *name) { return !read_text(kSettingsKey, name).empty(); });
    old.share_mouse = read_text(kSettingsKey, kNames[0]) == L"1";
    old.allow_control = read_text(kSettingsKey, kNames[1]) == L"1";
    old.share_clipboard = read_text(kSettingsKey, kNames[2]) == L"1";
    old.forget = [] {
        for (const wchar_t *const name : {L"ShareMouse", L"AllowControl", L"ShareClipboard"}) {
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kSettingsKey, name);
        }
    };
    return old;
}

void open_pairing(HWND window) {
    try {
        (void)open_pair_window(GetModuleHandleW(nullptr), PairingStore::for_current_user());
    } catch (const std::exception &error) { // Such as an identity that cannot be read.
        MessageBoxW(window, widen(error.what()).c_str(), kName, MB_ICONERROR);
    }
}

void open_connections(HWND window) {
    RouteWindowActions actions;
    actions.view = [] { return streamer->group(); };
    actions.apply = [](const SignedGroup::Ptr &seen, const gm_route_edit &edit, const std::vector<gm_group_route> &moved) { return streamer->apply(seen, edit, moved); };
    actions.erase = [](const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes) { return streamer->erase(seen, routes); };
    actions.pair = [window] { open_pairing(window); };
    actions.arrange = [] { open_desk_window(GetModuleHandleW(nullptr), *desk); };
    (void)open_route_window(GetModuleHandleW(nullptr), std::move(actions));
}

std::wstring status_text() {
    const Streamer::Status status = streamer->status();
    const std::wstring server = status.server.empty() ? L"the server" : widen(status.server);
    switch (status.state) {
    case Streamer::State::streaming:
        if (status.controlled) {
            return server + L" is controlling this PC";
        }
        if (status.mouse_away) {
            return L"Your mouse and keyboard are on " + server;
        }
        return L"Streaming to " + server + (status.microphone_in_use && status.camera_in_use ? L"\nMicrophone and camera in use"
                                                    : status.microphone_in_use  ? L"\nMicrophone in use"
                                                    : status.camera_in_use      ? L"\nCamera in use"
                                                                                : L"");
    case Streamer::State::not_paired:
        return L"Not paired with a server";
    case Streamer::State::failed:
        return L"Stopped by an error; see the log";
    default:
        return L"Connecting to " + server;
    }
}

void refresh_tray() {
    const std::wstring tip = std::wstring(kName) + L"\n" + status_text();
    if (tip != tray.szTip) {
        lstrcpynW(tray.szTip, tip.c_str(), ARRAYSIZE(tray.szTip));
        Shell_NotifyIconW(NIM_MODIFY, &tray);
    }
}

void show_menu(HWND window) {
    std::wstring status = status_text();
    std::replace(status.begin(), status.end(), L'\n', L' ');
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0u, status.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0u, nullptr);
    if (!trial()) {
        AppendMenuW(menu, MF_STRING | (starts_at_sign_in() ? MF_CHECKED : 0u), kAutostart, L"Start when I sign in");
    }
    AppendMenuW(menu, MF_STRING | (stopped(kControlStopped) ? MF_CHECKED : 0u), kStopControl, L"Nobody controls this PC");
    AppendMenuW(menu, MF_STRING | (stopped(kClipboardStopped) ? MF_CHECKED : 0u), kStopClipboard, L"Keep this PC's clipboard private");
    AppendMenuW(menu, MF_SEPARATOR, 0u, nullptr);
    AppendMenuW(menu, MF_STRING, kConnections, L"Connections...");
    SetMenuDefaultItem(menu, kConnections, FALSE);
    AppendMenuW(menu, MF_STRING, kArrange, L"Arrange monitors...");
    AppendMenuW(menu, MF_STRING, kPair, L"Pair with a computer...");
    AppendMenuW(menu, MF_STRING, kOpenLog, L"Open log");
    AppendMenuW(menu, MF_SEPARATOR, 0u, nullptr);
    AppendMenuW(menu, MF_STRING, kQuit, L"Quit");
    POINT at{};
    GetCursorPos(&at);
    SetForegroundWindow(window);  // Otherwise the menu stays open when it loses focus.
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM wide, LPARAM lparam) {
    if (message == taskbar_created && message != 0u) {
        Shell_NotifyIconW(NIM_ADD, &tray);  // Explorer restarted.
        return 0;
    }
    switch (message) {
    case kTrayMessage:
        if (LOWORD(lparam) == WM_LBUTTONUP) {
            open_connections(window);
        } else if (LOWORD(lparam) == WM_RBUTTONUP) {
            show_menu(window);
        }
        return 0;
    case WM_TIMER:
        refresh_tray();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wide) == kAutostart) {
            set_start_at_sign_in(!starts_at_sign_in());
        } else if (LOWORD(wide) == kConnections) {
            open_connections(window);
        } else if (LOWORD(wide) == kStopControl) {
            if (const bool stop = !stopped(kControlStopped); set_stopped(kControlStopped, stop)) {
                streamer->stop_control(stop);
                log_file->write(stop ? "nobody may control this PC from now on" : "this PC may be controlled again");
            }
        } else if (LOWORD(wide) == kStopClipboard) {
            if (const bool stop = !stopped(kClipboardStopped); set_stopped(kClipboardStopped, stop)) {
                streamer->stop_clipboard(stop);
                log_file->write(stop ? "the clipboard stays on this PC from now on" : "the clipboard may be shared again");
            }
        } else if (LOWORD(wide) == kArrange) {
            open_desk_window(GetModuleHandleW(nullptr), *desk);
        } else if (LOWORD(wide) == kOpenLog) {
            ShellExecuteW(window, L"open", log_file->path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (LOWORD(wide) == kPair) {
            open_pairing(window);
        } else if (LOWORD(wide) == kQuit) {
            DestroyWindow(window);
        }
        return 0;
    case WM_ENDSESSION:
        if (wide != 0u && streamer) {
            (void)streamer->stop(std::chrono::seconds(2));
        }
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &tray);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wide, lparam);
    }
}

// Reads "--connect <ipv4> <port>", which is remembered for later starts.
bool save_address_from_command_line() {
    int count = 0;
    wchar_t **arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    bool valid = count == 1;
    if (count == 4 && std::wstring(arguments[1]) == L"--connect") {
        const std::wstring port = arguments[3];
        const bool digits = !port.empty() && port.size() <= 5u && port.find_first_not_of(L"0123456789") == port.npos;
        valid = digits && std::stoul(port) >= 1u && std::stoul(port) <= 65535u &&
                write_text(kSettingsKey, L"Host", arguments[2]) && write_text(kSettingsKey, L"Port", port);
    }
    LocalFree(arguments);
    return valid;
}

int run(HINSTANCE instance) {
    if (!save_address_from_command_line()) {
        MessageBoxW(nullptr, L"Usage: GhostMedia [--connect <ipv4> <port>]", kName, MB_ICONERROR);
        return 2;
    }
    // One instance per user session.
    const HANDLE only = CreateMutexW(nullptr, FALSE, trial() ? L"Local\\GhostMediaTrialApp" : L"Local\\GhostMediaApp");
    if (only == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    log_file = std::make_unique<LogFile>(user_folder() / L"ghostmedia.log");
    log_file->write("GhostMedia started");
    const std::wstring host = read_text(kSettingsKey, L"Host");
    const std::wstring port = read_text(kSettingsKey, L"Port");
    const bool known = !host.empty() && !port.empty(); // Otherwise it looks on the local network.
    desk = std::make_unique<DeskKeeper>(
        [](const std::string &key) {
            std::string text;
            for (const wchar_t letter : read_text(kDesksKey, widen(key).c_str())) {
                text += static_cast<char>(letter);  // Only ASCII is ever saved.
            }
            return text;
        },
        [](const std::string &key, const std::string &text) {
            if (!write_text(kDesksKey, widen(key).c_str(), widen(text))) {
                log_file->write("could not save the arrangement of the monitors");
            }
        });
    streamer = std::make_unique<Streamer>(known ? std::filesystem::path(host).string() : std::string(),
                                          known ? static_cast<uint16_t>(std::stoul(port)) : kDefaultPort, save_address,
                                          old_choices(), Streamer::Stops{stopped(kControlStopped), stopped(kClipboardStopped)}, *desk, *log_file);

    WNDCLASSW type{};
    type.lpfnWndProc = on_message;
    type.hInstance = instance;
    type.lpszClassName = kWindowClass;
    RegisterClassW(&type);
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    const HWND window = CreateWindowW(kWindowClass, kName, 0, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (window == nullptr) {
        return 1;
    }
    tray.cbSize = sizeof(tray);
    tray.hWnd = window;
    tray.uID = 1u;
    tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    tray.uCallbackMessage = kTrayMessage;
    tray.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), 0));
    lstrcpynW(tray.szTip, kName, ARRAYSIZE(tray.szTip));
    Shell_NotifyIconW(NIM_ADD, &tray);
    refresh_tray();
    SetTimer(window, kRefreshTimer, 1000u, nullptr);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0u, 0u) > 0) {
        if (pair_window_takes(message) || route_window_takes(message)) {
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    close_route_window();
    close_desk_window();
    close_pair_window();
    const bool clean = !streamer || streamer->stop(std::chrono::seconds(3));
    log_file->write(clean ? "GhostMedia stopped" : "GhostMedia stopped without closing the session");
    if (!clean) {
        // Still waiting for an unreachable Mac. Nothing needs saving, so do not make the user wait.
        TerminateProcess(GetCurrentProcess(), 0u);
    }
    streamer.reset();
    return 0;
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (const auto guard = ReleaseGuard::run_if_asked()) {
        return *guard;
    }
    try {
        return run(instance);
    } catch (const std::exception &error) {
        MessageBoxW(nullptr, widen(error.what()).c_str(), kName, MB_ICONERROR);
        return 1;
    }
}
