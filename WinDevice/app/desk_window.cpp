#include "desk_window.h"

#include "desk_picture.h"
#include "monitors.h"

#include <windowsx.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kClass[] = L"GhostMediaDesk";
const LPCWSTR kArrow = MAKEINTRESOURCEW(32512); // IDC_ARROW and IDC_SIZEALL, as wide text.
const LPCWSTR kMove = MAKEINTRESOURCEW(32646);
constexpr UINT_PTR kRefresh = 1u;
constexpr int kShareBox = 100;
constexpr COLORREF kBackground = RGB(246, 246, 249);
constexpr COLORREF kText = RGB(28, 28, 32);

std::wstring wide(const std::string &text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

class DeskWindow {
public:
    DeskWindow(HINSTANCE instance, DeskKeeper &keeper, DeskWindowActions actions)
        : keeper_(keeper), actions_(std::move(actions)), own_(read_monitors()) {
        WNDCLASSW type{};
        type.lpfnWndProc = on_message;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, kArrow);
        type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        type.lpszClassName = kClass;
        RegisterClassW(&type); // Fails harmlessly the second time.
        const UINT dpi = GetDpiForSystem();
        window_ = CreateWindowExW(0u, kClass, L"Arrange monitors - GhostMedia", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                                  CW_USEDEFAULT, MulDiv(820, static_cast<int>(dpi), 96), MulDiv(560, static_cast<int>(dpi), 96), nullptr,
                                  nullptr, instance, this);
        if (window_ == nullptr) {
            return;
        }
        box_ = CreateWindowW(L"BUTTON", L"Share my mouse and keyboard", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 0, 0,
                             window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kShareBox)), instance, nullptr);
        set_fonts();
        refresh();
        SetTimer(window_, kRefresh, 250u, nullptr);
        ShowWindow(window_, SW_SHOWNORMAL);
    }
    ~DeskWindow() {
        if (window_ != nullptr) {
            SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
            DestroyWindow(window_);
        }
        DeleteObject(font_);
        DeleteObject(background_);
    }
    DeskWindow(const DeskWindow &) = delete;
    DeskWindow &operator=(const DeskWindow &) = delete;

    HWND window() const { return window_; }

private:
    int scaled(int value) const { return MulDiv(value, static_cast<int>(GetDpiForWindow(window_)), 96); }

    void set_fonts() {
        DeleteObject(font_);
        font_ = CreateFontW(-scaled(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        SendMessageW(box_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        place_box();
    }

    void place_box() const {
        RECT area{};
        GetClientRect(window_, &area);
        MoveWindow(box_, scaled(20), area.bottom - scaled(44), scaled(320), scaled(28), TRUE);
    }

    // Shows a change made on the other computer, or by the connection.
    void refresh() {
        const LRESULT checked = actions_.shares() ? BST_CHECKED : BST_UNCHECKED;
        if (SendMessageW(box_, BM_GETCHECK, 0, 0) != checked) {
            SendMessageW(box_, BM_SETCHECK, static_cast<WPARAM>(checked), 0);
        }
        view_ = keeper_.view();
        const std::string shown = std::to_string(view_.paired) + std::to_string(view_.connected) + std::to_string(checked) + view_.server +
                                  "\n" + to_text(view_.desk);
        if (shown != shown_) {
            shown_ = shown;
            InvalidateRect(window_, nullptr, FALSE);
        }
    }

    RECT canvas() const {
        RECT area{};
        GetClientRect(window_, &area);
        return {scaled(20), scaled(56), area.right - scaled(20), area.bottom - scaled(92)};
    }

    std::unique_ptr<DeskPicture> picture() const {
        const RECT area = canvas();
        if (own_.empty() || view_.desk.monitors.empty() || area.right <= area.left || area.bottom <= area.top) {
            return nullptr;
        }
        try {
            return std::make_unique<DeskPicture>(DeskPicture::Scene{own_, view_.desk.monitors, view_.desk.place, wide(view_.server), view_.connected}, area);
        } catch (const std::exception &) {
            return nullptr;
        }
    }

    std::wstring status() const {
        const std::wstring server = view_.server.empty() ? L"the other computer" : wide(view_.server);
        if (!view_.paired) {
            return L"This PC is not paired with a computer yet.";
        }
        if (view_.connected) {
            return L"Your mouse and keyboard can cross at the highlighted edge.";
        }
        if (!actions_.shares()) {
            return L"Nothing crosses until you share your mouse and keyboard.";
        }
        return server + L" is not connected for sharing. It must be on and allow this PC to control it.";
    }

    void paint() {
        PAINTSTRUCT paint{};
        const HDC screen = BeginPaint(window_, &paint);
        RECT area{};
        GetClientRect(window_, &area);
        const HDC memory = CreateCompatibleDC(screen);
        const HBITMAP bitmap = CreateCompatibleBitmap(screen, std::max(1L, area.right), std::max(1L, area.bottom));
        const HGDIOBJ before = SelectObject(memory, bitmap);
        FillRect(memory, &area, background_);
        const HGDIOBJ font_before = SelectObject(memory, font_);
        SetBkMode(memory, TRANSPARENT);
        const auto write = [&](const std::wstring &text, RECT where, UINT format) {
            SetTextColor(memory, kText);
            DrawTextW(memory, text.c_str(), static_cast<int>(text.size()), &where, format | DT_NOPREFIX);
        };
        const auto shown = picture();
        write(shown ? L"Drag " + wide(view_.server) + L" to where it stands on your desk." : L"Your monitors",
              {scaled(20), scaled(18), area.right - scaled(20), scaled(48)}, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (shown) {
            shown->draw(memory, GetDpiForWindow(window_), drag_from_ ? std::optional<POINT>({drag_at_.x - drag_from_->x, drag_at_.y - drag_from_->y})
                                                                    : std::nullopt);
        } else {
            write(L"The other computer's monitors appear here once it has connected with sharing on.", canvas(), DT_CENTER | DT_WORDBREAK);
        }
        SelectObject(memory, font_);
        write(status(), {scaled(20), area.bottom - scaled(80), area.right - scaled(20), area.bottom - scaled(50)},
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        BitBlt(screen, 0, 0, area.right, area.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, font_before);
        SelectObject(memory, before);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(window_, &paint);
    }

    void arrange(const gm_desk_place &place) {
        keeper_.arrange(place);
        refresh();
        InvalidateRect(window_, nullptr, FALSE);
    }

    LRESULT handle(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_PAINT: paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            place_box();
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO: {
            auto &limits = *reinterpret_cast<MINMAXINFO *>(second);
            limits.ptMinTrackSize = {scaled(480), scaled(360)};
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT &next = *reinterpret_cast<const RECT *>(second);
            SetWindowPos(window_, nullptr, next.left, next.top, next.right - next.left, next.bottom - next.top, SWP_NOZORDER | SWP_NOACTIVATE);
            set_fonts();
            return 0;
        }
        case WM_DISPLAYCHANGE:
            if (auto now = read_monitors(); !now.empty()) {
                own_ = std::move(now);
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_TIMER:
            if (!drag_from_) { // What is being dragged must not change underneath.
                refresh();
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(first) == kShareBox && HIWORD(first) == BN_CLICKED) {
                actions_.set_share(SendMessageW(box_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                SetFocus(window_); // For the arrow keys.
                refresh();
            }
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkColor(reinterpret_cast<HDC>(first), kBackground);
            SetTextColor(reinterpret_cast<HDC>(first), kText);
            return reinterpret_cast<LRESULT>(background_);
        case WM_LBUTTONDOWN: {
            const POINT at{GET_X_LPARAM(second), GET_Y_LPARAM(second)};
            const auto shown = picture();
            if (shown && shown->over_other(at)) {
                drag_from_ = drag_at_ = at;
                SetCapture(window_);
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (drag_from_) {
                drag_at_ = {GET_X_LPARAM(second), GET_Y_LPARAM(second)};
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (drag_from_) {
                const POINT moved{GET_X_LPARAM(second) - drag_from_->x, GET_Y_LPARAM(second) - drag_from_->y};
                drag_from_.reset();
                ReleaseCapture();
                InvalidateRect(window_, nullptr, FALSE);
                const auto shown = picture();
                if (shown && (moved.x != 0 || moved.y != 0)) {
                    arrange(shown->dropped(moved.x, moved.y));
                }
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (drag_from_) { // Something else took the mouse, so nothing was dropped.
                drag_from_.reset();
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_SETCURSOR: {
            POINT at{};
            GetCursorPos(&at);
            ScreenToClient(window_, &at);
            const auto shown = picture();
            if (LOWORD(second) == HTCLIENT && shown && shown->over_other(at)) {
                SetCursor(LoadCursorW(nullptr, kMove));
                return TRUE;
            }
            break;
        }
        case WM_KEYDOWN: {
            const uint32_t edge = first == VK_LEFT ? GM_INPUT_EDGE_LEFT : first == VK_RIGHT ? GM_INPUT_EDGE_RIGHT
                                  : first == VK_UP ? GM_INPUT_EDGE_TOP : first == VK_DOWN ? GM_INPUT_EDGE_BOTTOM : 0u;
            const auto shown = edge != 0u && !drag_from_ ? picture() : nullptr;
            if (shown) {
                arrange(shown->beside(edge));
            } else if (first == VK_ESCAPE && drag_from_) {
                ReleaseCapture();
            }
            return 0;
        }
        default: break;
        }
        return DefWindowProcW(window_, message, first, second);
    }

    static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM first, LPARAM second);

    DeskKeeper &keeper_;
    const DeskWindowActions actions_;
    HWND window_ = nullptr;
    HWND box_ = nullptr;
    HFONT font_ = nullptr;
    HBRUSH background_ = CreateSolidBrush(kBackground);
    std::vector<gm_monitor> own_;
    DeskKeeper::View view_;
    std::string shown_;
    std::optional<POINT> drag_from_;
    POINT drag_at_{};
};

std::unique_ptr<DeskWindow> open_window;

LRESULT CALLBACK DeskWindow::on_message(HWND window, UINT message, WPARAM first, LPARAM second) {
    if (message == WM_NCCREATE) {
        auto *const self = static_cast<DeskWindow *>(reinterpret_cast<const CREATESTRUCTW *>(second)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *const self = reinterpret_cast<DeskWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(window, message, first, second);
    }
    if (message == WM_CLOSE) {
        open_window.reset(); // Destroys the window.
        return 0;
    }
    return self->handle(message, first, second);
}

}

void open_desk_window(HINSTANCE instance, DeskKeeper &keeper, DeskWindowActions actions) {
    if (!open_window) {
        open_window = std::make_unique<DeskWindow>(instance, keeper, std::move(actions));
        if (open_window->window() == nullptr) {
            open_window.reset();
            return;
        }
    }
    if (IsIconic(open_window->window())) {
        ShowWindow(open_window->window(), SW_RESTORE);
    }
    SetForegroundWindow(open_window->window());
}

void close_desk_window() { open_window.reset(); }

}
