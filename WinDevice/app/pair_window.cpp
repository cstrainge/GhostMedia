#include "pair_window.h"

#include <exception>
#include <memory>
#include <optional>
#include <string>

// Gives this program's buttons and boxes the present look of Windows.
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace ghostmedia::win {
namespace {

constexpr wchar_t kClass[] = L"GhostMediaPairing";
constexpr int kCopy = 105;
constexpr int kStatus = 106;
constexpr COLORREF kBackground = RGB(246, 246, 249);
constexpr COLORREF kText = RGB(28, 28, 32);
constexpr int kWidth = 560;
constexpr int kHeight = 440;

std::wstring wide(const std::string &text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

std::wstring in_groups(const std::string &id) {
    std::wstring text;
    for (size_t index = 0u; index < id.size(); index += 4u) {
        text += (index == 0u ? L"" : L" ") + wide(id.substr(index, 4u));
    }
    return text;
}

class PairWindow {
public:
    PairWindow(HINSTANCE instance, const PairingStore &store, int show)
        : store_(store), own_(identity_digest(store.load_or_create_identity().get())) {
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
        if (CreateWindowExW(0u, kClass, trial() ? L"Pair computers - GhostMedia trial" : L"Pair computers - GhostMedia", kStyle,
                            CW_USEDEFAULT, CW_USEDEFAULT, size.right - size.left, size.bottom - size.top, nullptr, nullptr, instance,
                            this) == nullptr) {
            return;
        }
        own_title_ = add(L"STATIC", L"This PC's ID", 0u, 0);
        own_id_ = add(L"EDIT", in_groups(encode_peer_id(own_)), ES_MULTILINE | ES_READONLY, kPairOwnId);
        copy_ = add(L"BUTTON", L"Copy", WS_TABSTOP, kCopy);
        other_title_ = add(L"STATIC", L"The other computer's ID", 0u, 0);
        help_ = add(L"STATIC", L"Paste the ID that GhostMedia shows there. Enter this PC's ID there too.", 0u, 0);
        other_id_ = add(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | WS_BORDER | WS_TABSTOP, kPairOtherId);
        hint_ = add(L"STATIC", L"", 0u, kPairHint);
        status_ = add(L"STATIC", L"", 0u, kStatus);
        forget_ = add(L"BUTTON", L"Forget", WS_TABSTOP, kPairForget);
        accept_ = add(L"BUTTON", L"Pair", WS_TABSTOP | BS_DEFPUSHBUTTON, kPairAccept);
        SendMessageW(other_id_, EM_SETLIMITTEXT, 512u, 0);
        lay_out();
        refresh();
        SetFocus(other_id_);
        ShowWindow(window_, show);
    }
    ~PairWindow() {
        if (window_ != nullptr) {
            SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
            DestroyWindow(window_);
        }
        DeleteObject(font_);
        DeleteObject(title_font_);
        DeleteObject(id_font_);
        DeleteObject(background_);
    }
    PairWindow(const PairWindow &) = delete;
    PairWindow &operator=(const PairWindow &) = delete;

    HWND window() const { return window_; }

private:
    static constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;

    HWND add(const wchar_t *type, const std::wstring &text, DWORD style, int id) const {
        return CreateWindowExW(0u, type, text.c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    }

    void lay_out() {
        const int dpi = static_cast<int>(GetDpiForWindow(window_));
        const auto scaled = [dpi](int value) { return MulDiv(value, dpi, 96); };
        const auto font = [&](int size, int weight, const wchar_t *name) {
            return CreateFontW(-scaled(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, name);
        };
        const HFONT before[] = {font_, title_font_, id_font_};
        font_ = font(15, FW_NORMAL, L"Segoe UI");
        title_font_ = font(16, FW_SEMIBOLD, L"Segoe UI");
        id_font_ = font(16, FW_NORMAL, L"Consolas");
        const auto place = [&](HWND control, HFONT with, int left, int top, int width, int height) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(with), TRUE);
            MoveWindow(control, scaled(left), scaled(top), scaled(width), scaled(height), TRUE);
        };
        place(own_title_, title_font_, 24, 22, 380, 24);
        place(own_id_, id_font_, 24, 54, 400, 48);
        place(copy_, font_, 440, 54, 96, 32);
        place(other_title_, title_font_, 24, 128, 512, 24);
        place(help_, font_, 24, 156, 512, 24);
        place(other_id_, id_font_, 24, 188, 512, 56);
        place(hint_, font_, 24, 254, 512, 48);
        place(accept_, font_, 416, 312, 120, 34);
        place(status_, font_, 24, 380, 400, 48);
        place(forget_, font_, 440, 380, 96, 32);
        for (const HFONT old : before) {
            DeleteObject(old);
        }
    }

    std::string entered() const {
        std::wstring text(static_cast<size_t>(GetWindowTextLengthW(other_id_)), L'\0');
        GetWindowTextW(other_id_, text.data(), static_cast<int>(text.size() + 1u));
        std::string plain;
        for (const wchar_t letter : text) {
            plain += letter < 128 ? static_cast<char>(letter) : letter == 0xa0 ? ' ' : '?'; // An ID is plain letters and digits.
        }
        return plain;
    }

    void refresh() {
        const std::string text = entered();
        const bool empty = text.find_first_not_of(" \t\r\n") == std::string::npos;
        const std::optional<SpkiDigest> digest = empty ? std::nullopt : decode_peer_id(text);
        const std::optional<PairedServer> paired = store_.server();
        candidate_ = digest && *digest != own_ && (!paired || paired->digest != *digest) ? digest : std::nullopt;
        SetWindowTextW(hint_, empty                         ? L""
                              : !digest                     ? L"This isn't a complete ID yet. It has 52 letters and digits."
                              : *digest == own_             ? L"This is this PC's own ID. Copy the one shown on the other computer."
                              : !candidate_                 ? L"This PC is already paired with this computer."
                              : paired                      ? L"Check that the other computer shows exactly this ID. It replaces the present pairing."
                                                            : L"Check that the other computer shows exactly this ID.");
        EnableWindow(accept_, candidate_.has_value());
        SetWindowTextW(status_, paired ? (L"Paired with " + wide(paired->label) + L", whose ID starts with " +
                                          in_groups(encode_peer_id(paired->digest).substr(0u, 8u)) + L".")
                                             .c_str()
                                       : L"Not paired with a computer yet.");
        ShowWindow(forget_, paired ? SW_SHOWNA : SW_HIDE);
    }

    void copy_own_id() const {
        const std::wstring text = in_groups(encode_peer_id(own_));
        const size_t size = (text.size() + 1u) * sizeof(wchar_t);
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
        if (memory == nullptr) {
            return;
        }
        memcpy(GlobalLock(memory), text.c_str(), size);
        GlobalUnlock(memory);
        bool copied = false;
        if (OpenClipboard(window_)) {
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
            CloseClipboard();
        }
        if (!copied) {
            GlobalFree(memory);
        }
        SetWindowTextW(copy_, copied ? L"Copied" : L"Try again");
    }

    void act(int control, int event) {
        if (control == kPairOtherId && event == EN_CHANGE) {
            refresh();
        } else if (control == kCopy) {
            copy_own_id();
        } else if (control == kPairAccept && candidate_) {
            store_.approve(*candidate_, "the other computer");
            SetWindowTextW(other_id_, L"");
            refresh();
            SetWindowTextW(hint_, L"Paired. They connect by themselves once the other computer has this PC's ID too.");
        } else if (control == kPairForget) {
            const std::optional<PairedServer> paired = store_.server();
            store_.forget();
            // The ID stays in the box, so that pairing again takes one click.
            SetWindowTextW(other_id_, paired ? in_groups(encode_peer_id(paired->digest)).c_str() : L"");
            refresh();
        }
    }

    LRESULT handle(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_COMMAND:
            try {
                act(LOWORD(first), HIWORD(first));
            } catch (const std::exception &error) {
                SetWindowTextW(hint_, wide(error.what()).c_str());
            }
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkColor(reinterpret_cast<HDC>(first), kBackground);
            SetTextColor(reinterpret_cast<HDC>(first), kText);
            return reinterpret_cast<LRESULT>(background_);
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

    const PairingStore store_;
    const SpkiDigest own_;
    std::optional<SpkiDigest> candidate_;
    HWND window_ = nullptr;
    HWND own_title_ = nullptr;
    HWND own_id_ = nullptr;
    HWND copy_ = nullptr;
    HWND other_title_ = nullptr;
    HWND help_ = nullptr;
    HWND other_id_ = nullptr;
    HWND hint_ = nullptr;
    HWND status_ = nullptr;
    HWND forget_ = nullptr;
    HWND accept_ = nullptr;
    HFONT font_ = nullptr;
    HFONT title_font_ = nullptr;
    HFONT id_font_ = nullptr;
    HBRUSH background_ = CreateSolidBrush(kBackground);
};

std::unique_ptr<PairWindow> open_window;

LRESULT CALLBACK PairWindow::on_message(HWND window, UINT message, WPARAM first, LPARAM second) {
    if (message == WM_NCCREATE) {
        auto *const self = static_cast<PairWindow *>(reinterpret_cast<const CREATESTRUCTW *>(second)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *const self = reinterpret_cast<PairWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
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

HWND open_pair_window(HINSTANCE instance, const PairingStore &store, int show) {
    if (!open_window) {
        open_window = std::make_unique<PairWindow>(instance, store, show);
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

void close_pair_window() { open_window.reset(); }

bool pair_window_takes(MSG &message) { return open_window && IsDialogMessageW(open_window->window(), &message); }

}
