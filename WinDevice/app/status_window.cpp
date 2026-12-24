#include "status_window.h"

#include "pairing_store.h"
#include "route_picture.h"

#include <memory>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kClass[] = L"GhostMediaStatus";
constexpr COLORREF kBackground = RGB(246, 246, 249);
constexpr COLORREF kText = RGB(28, 28, 32);
constexpr COLORREF kQuiet = RGB(96, 96, 106);
constexpr UINT_PTR kRefresh = 1u;
constexpr int kWidth = 700;
constexpr int kHeight = 470;
constexpr const wchar_t *kRowNames[kStatusRows] = {L"Sound", L"Microphone", L"Camera", L"Mouse and keyboard", L"Control of this PC", L"Clipboard", L"Lost sound", L"Paired with"};

std::wstring wide(const std::string &text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

std::wstring other_name(const Streamer::Status &status) { return status.server.empty() ? L"the other computer" : wide(status.server); }

bool can_stop(int row) { return row == kSoundRow || row == kControlRow || row == kClipboardRow; }

bool stopped(const LocalStops &stops, int row) {
    return row == kSoundRow ? stops.sound : row == kControlRow ? stops.control : row == kClipboardRow && stops.clipboard;
}

}

std::wstring status_headline(const Streamer::Status &status, const LocalStops &stops) {
    const std::wstring other = other_name(status);
    switch (status.state) {
    case Streamer::State::streaming:
        if (status.controlled) {
            return other + L" is controlling this PC";
        }
        if (status.mouse_away) {
            return L"Your mouse and keyboard are on " + other;
        }
        return L"Connected to " + other + (stops.sound                                       ? L", sound paused"
                                           : status.microphone_in_use && status.camera_in_use ? L", microphone and camera in use"
                                           : status.microphone_in_use                         ? L", microphone in use"
                                           : status.camera_in_use                             ? L", camera in use"
                                                                                              : L"");
    case Streamer::State::not_paired: return L"Not paired with a computer";
    case Streamer::State::failed: return L"Stopped by an error; see the log";
    default: return L"Connecting to " + other;
    }
}

std::array<std::wstring, kStatusRows> status_rows(const Streamer::Status &status, const LocalStops &stops, const std::optional<Membership::View> &view) {
    std::array<std::wstring, kStatusRows> rows;
    const auto add = [&](StatusRow row, const std::wstring &text) { rows[row] += (rows[row].empty() ? L"" : L"; ") + text; };
    if (view && view->group) {
        const RoutePicture picture(*view);
        const uint32_t own = view->group->place_of(view->own);
        for (const RoutePicture::Line &line : picture.lines()) {
            const gm_route_port &from = picture.ports()[line.from].port, &to = picture.ports()[line.to].port;
            if (from.member != own && to.member != own) {
                continue;
            }
            const bool out = from.member == own;
            const std::wstring other = picture.name(out ? to.member : from.member);
            const std::wstring way = out ? L"To " + other : L"From " + other;
            const std::wstring more = line.state == GM_ROUTE_READY ? L"" : L" (" + line.condition + L")";
            switch (from.kind) {
            case GM_GROUP_SOUND: add(kSoundRow, way + more); break;
            case GM_GROUP_MICROPHONE: add(kMicrophoneRow, way + (status.microphone_in_use ? L", in use now" : more)); break;
            case GM_GROUP_CAMERA: add(kCameraRow, way + (status.camera_in_use ? L", in use now" : more)); break;
            case GM_GROUP_INPUT: add(out ? kInputRow : kControlRow, (out ? L"Can go to " : L"By ") + other + more); break;
            case GM_GROUP_CLIPBOARD: add(kClipboardRow, L"Shared with " + other + more); break;
            default: break;
            }
        }
    }
    if (status.mouse_away) {
        rows[kInputRow] = L"On " + other_name(status) + L" now";
    }
    if (status.controlled) {
        rows[kControlRow] = L"By " + other_name(status) + L" now";
    }
    for (int row = kSoundRow; row <= kClipboardRow; ++row) {
        if (stopped(stops, row)) {
            rows[row] = row == kSoundRow ? L"Paused on this PC" : L"Stopped on this PC";
        } else if (rows[row].empty()) {
            rows[row] = L"Not connected";
        }
    }
    const uint64_t lost = status.lost_frames / 48u;
    rows[kLostRow] = status.lost_frames == 0u ? L"None on this PC since it started" : lost == 0u ? L"Less than 1 ms on this PC since it started"
                                                                                                 : std::to_wstring(lost) + L" ms on this PC since it started";
    rows[kPairedRow] = status.state == Streamer::State::not_paired ? L"No computer yet" : other_name(status);
    return rows;
}

namespace {

class StatusWindow {
public:
    StatusWindow(HINSTANCE instance, StatusWindowActions actions, int show) : actions_(std::move(actions)) {
        WNDCLASSW type{};
        type.lpfnWndProc = on_message;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW, as wide text.
        type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        type.hbrBackground = background_;
        type.lpszClassName = kClass;
        UnregisterClassW(kClass, instance); // An earlier window's brush is gone.
        RegisterClassW(&type);
        const int dpi = static_cast<int>(GetDpiForSystem());
        RECT size{0, 0, MulDiv(kWidth, dpi, 96), MulDiv(kHeight, dpi, 96)};
        AdjustWindowRectExForDpi(&size, kStyle, FALSE, 0u, static_cast<UINT>(dpi));
        const wchar_t *const name = trial() ? L"GhostMedia trial" : L"GhostMedia";
        if (CreateWindowExW(0u, kClass, name, kStyle, CW_USEDEFAULT, CW_USEDEFAULT, size.right - size.left, size.bottom - size.top, nullptr,
                            nullptr, instance, this) == nullptr) {
            return;
        }
        icon_ = add(L"STATIC", L"", SS_ICON | SS_REALSIZECONTROL, -1);
        SendMessageW(icon_, STM_SETICON, reinterpret_cast<WPARAM>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 256, 256, LR_SHARED)), 0);
        title_ = add(L"STATIC", name, SS_NOPREFIX, -1);
        headline_ = add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, kStatusHeadline);
        for (int row = 0; row < kStatusRows; ++row) {
            names_[row] = add(L"STATIC", kRowNames[row], SS_NOPREFIX, -1);
            texts_[row] = add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, kStatusText + row);
            stops_[row] = can_stop(row) ? add(L"BUTTON", L"", WS_TABSTOP, kStatusStop + row) : nullptr;
        }
        autostart_ = actions_.autostart ? add(L"BUTTON", L"Start when I sign in", WS_TABSTOP | BS_CHECKBOX, kStatusAutostart) : nullptr;
        connections_ = add(L"BUTTON", L"Connections...", WS_TABSTOP, kStatusConnections);
        arrange_ = add(L"BUTTON", L"Arrange monitors...", WS_TABSTOP, kStatusArrange);
        pair_ = add(L"BUTTON", L"Pair with a computer...", WS_TABSTOP, kStatusPair);
        log_ = add(L"BUTTON", L"Open log", WS_TABSTOP, kStatusLog);
        lay_out();
        refresh();
        SetTimer(window_, kRefresh, 500u, nullptr);
        SetFocus(connections_);
        ShowWindow(window_, show);
    }
    ~StatusWindow() {
        if (window_ != nullptr) {
            SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
            DestroyWindow(window_);
        }
        DeleteObject(font_);
        DeleteObject(title_font_);
        DeleteObject(background_);
    }
    StatusWindow(const StatusWindow &) = delete;
    StatusWindow &operator=(const StatusWindow &) = delete;

    HWND window() const { return window_; }

private:
    static constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;

    HWND add(const wchar_t *type, const wchar_t *text, DWORD style, int id) const {
        return CreateWindowExW(0u, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                               nullptr, nullptr);
    }

    void lay_out() {
        const int dpi = static_cast<int>(GetDpiForWindow(window_));
        const auto scaled = [dpi](int value) { return MulDiv(value, dpi, 96); };
        const auto font = [&](int size, int weight) {
            return CreateFontW(-scaled(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        const HFONT before[] = {font_, title_font_};
        font_ = font(15, FW_NORMAL);
        title_font_ = font(20, FW_SEMIBOLD);
        const auto place = [&](HWND control, HFONT with, int left, int top, int width, int height) {
            if (control != nullptr) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(with), TRUE);
                MoveWindow(control, scaled(left), scaled(top), scaled(width), scaled(height), TRUE);
            }
        };
        place(icon_, font_, 24, 20, 48, 48);
        place(title_, title_font_, 88, 18, 588, 28);
        place(headline_, font_, 88, 46, 588, 24);
        for (int row = 0; row < kStatusRows; ++row) {
            const int top = 92 + row * 36 + (row >= kLostRow ? 8 : 0);
            place(names_[row], font_, 24, top + 4, 170, 24);
            place(texts_[row], font_, 200, top + 4, 360, 24);
            place(stops_[row], font_, 576, top, 100, 30);
        }
        place(autostart_, font_, 24, 392, 300, 24);
        place(connections_, font_, 24, 424, 140, 32);
        place(arrange_, font_, 174, 424, 170, 32);
        place(pair_, font_, 354, 424, 190, 32);
        place(log_, font_, 576, 424, 100, 32);
        for (const HFONT old : before) {
            DeleteObject(old);
        }
    }

    // Only what has changed, so that nothing flickers and a screen reader stays quiet.
    static void set_text(HWND control, const std::wstring &text) {
        std::wstring now(static_cast<size_t>(GetWindowTextLengthW(control)), L'\0');
        GetWindowTextW(control, now.data(), static_cast<int>(now.size() + 1u));
        if (now != text) {
            SetWindowTextW(control, text.c_str());
        }
    }

    void refresh() {
        const Streamer::Status status = actions_.status();
        const LocalStops stops = actions_.stops();
        const std::array<std::wstring, kStatusRows> rows = status_rows(status, stops, actions_.view());
        set_text(headline_, status_headline(status, stops));
        for (int row = 0; row < kStatusRows; ++row) {
            set_text(texts_[row], rows[row]);
            if (stops_[row] != nullptr) {
                const bool off = stopped(stops, row);
                set_text(stops_[row], row == kSoundRow ? (off ? L"Start" : L"Pause") : off ? L"Use again" : L"Stop");
            }
        }
        if (autostart_ != nullptr) {
            const WPARAM wanted = actions_.autostart() ? BST_CHECKED : BST_UNCHECKED;
            if (static_cast<WPARAM>(SendMessageW(autostart_, BM_GETCHECK, 0, 0)) != wanted) {
                SendMessageW(autostart_, BM_SETCHECK, wanted, 0);
            }
        }
    }

    void act(int control) {
        if (control >= kStatusStop && control < kStatusStop + kStatusRows) {
            const auto row = static_cast<StatusRow>(control - kStatusStop);
            actions_.stop(row, !stopped(actions_.stops(), row));
            refresh();
        } else if (control == kStatusAutostart) {
            actions_.set_autostart(!actions_.autostart());
            refresh();
        } else if (control == kStatusConnections) {
            actions_.connections();
        } else if (control == kStatusArrange) {
            actions_.arrange();
        } else if (control == kStatusPair) {
            actions_.pair();
        } else if (control == kStatusLog) {
            actions_.log();
        }
    }

    LRESULT handle(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_TIMER: refresh(); return 0;
        case WM_COMMAND:
            if (HIWORD(first) == BN_CLICKED) {
                act(LOWORD(first));
            }
            return 0;
        case WM_CTLCOLORSTATIC: {
            bool quiet = reinterpret_cast<HWND>(second) == headline_;
            for (const HWND name : names_) {
                quiet = quiet || reinterpret_cast<HWND>(second) == name;
            }
            SetBkColor(reinterpret_cast<HDC>(first), kBackground);
            SetTextColor(reinterpret_cast<HDC>(first), quiet ? kQuiet : kText);
            return reinterpret_cast<LRESULT>(background_);
        }
        case WM_DPICHANGED: {
            const RECT &next = *reinterpret_cast<const RECT *>(second);
            SetWindowPos(window_, nullptr, next.left, next.top, next.right - next.left, next.bottom - next.top, SWP_NOZORDER | SWP_NOACTIVATE);
            lay_out();
            return 0;
        }
        default: return DefWindowProcW(window_, message, first, second);
        }
    }

    static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM first, LPARAM second);

    const StatusWindowActions actions_;
    HWND window_ = nullptr, icon_ = nullptr, title_ = nullptr, headline_ = nullptr;
    std::array<HWND, kStatusRows> names_{}, texts_{}, stops_{};
    HWND autostart_ = nullptr, connections_ = nullptr, arrange_ = nullptr, pair_ = nullptr, log_ = nullptr;
    HFONT font_ = nullptr;
    HFONT title_font_ = nullptr;
    HBRUSH background_ = CreateSolidBrush(kBackground);
};

std::unique_ptr<StatusWindow> open_window;

LRESULT CALLBACK StatusWindow::on_message(HWND window, UINT message, WPARAM first, LPARAM second) {
    if (message == WM_NCCREATE) {
        auto *const self = static_cast<StatusWindow *>(reinterpret_cast<const CREATESTRUCTW *>(second)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *const self = reinterpret_cast<StatusWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(window, message, first, second);
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(first) == IDCANCEL)) {
        open_window.reset(); // Destroys the window.
        return 0;
    }
    return self->handle(message, first, second);
}

}

HWND open_status_window(HINSTANCE instance, StatusWindowActions actions, int show) {
    if (!open_window) {
        open_window = std::make_unique<StatusWindow>(instance, std::move(actions), show);
        if (open_window->window() == nullptr) {
            open_window.reset();
            return nullptr;
        }
    }
    const HWND window = open_window->window();
    if (show == SW_SHOWNORMAL) {
        if (IsIconic(window)) {
            ShowWindow(window, SW_RESTORE);
        }
        SetForegroundWindow(window);
    }
    return window;
}

void close_status_window() { open_window.reset(); }

bool status_window_takes(MSG &message) { return open_window && IsDialogMessageW(open_window->window(), &message); }

}
