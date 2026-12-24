#include "route_window.h"

#include "route_picture.h"

#include <objidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

namespace Gdiplus { // Its headers expect these.
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kClass[] = L"GhostMediaRoutes";
constexpr wchar_t kCanvasClass[] = L"GhostMediaRoutesCanvas";
constexpr UINT_PTR kRefresh = 1u;
constexpr COLORREF kBackground = RGB(246, 246, 249);
constexpr COLORREF kText = RGB(28, 28, 32);
const LPCWSTR kArrow = MAKEINTRESOURCEW(32512); // IDC_ARROW and IDC_HAND, as wide text.
const LPCWSTR kHand = MAKEINTRESOURCEW(32649);

std::wstring wide(const char *text) { return {text, text + std::char_traits<char>::length(text)}; } // Only ASCII.

bool same(const gm_group_route &a, const gm_group_route &b) {
    return a.kind == b.kind && a.from == b.from && a.to == b.to && a.from_device == b.from_device && a.to_device == b.to_device;
}

// Everything that the window shows, to see whether it has changed.
std::string signature(const std::optional<Membership::View> &view) {
    if (!view || !view->group) {
        return view ? "waiting" : "nothing";
    }
    std::string all(view->group->bytes().begin(), view->group->bytes().end());
    all += view->hub ? 'h' : 'm';
    for (const Membership::Known &each : view->members) {
        all += each.reached ? 'r' : 'a';
        all += each.listed ? 'l' : 'u';
        all += std::to_string(each.devices.input_state) + std::to_string(each.devices.clipboard_state);
        for (const gm_member_device &device : each.devices.devices) {
            all += std::to_string(device.id) + "," + std::to_string(device.kind) + "," + std::to_string(device.part) + "," + std::to_string(device.state) + device.label + "\n";
        }
    }
    return all;
}

class RouteWindow {
public:
    RouteWindow(HINSTANCE instance, RouteWindowActions actions, int show) : actions_(std::move(actions)) {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&gdiplus_, &input, nullptr);
        WNDCLASSW type{};
        type.lpfnWndProc = on_message;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, kArrow);
        type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        type.lpszClassName = kClass;
        RegisterClassW(&type); // Fails harmlessly the second time.
        type.lpfnWndProc = on_canvas;
        type.hIcon = nullptr;
        type.lpszClassName = kCanvasClass;
        RegisterClassW(&type);
        const int dpi = static_cast<int>(GetDpiForSystem());
        window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"GhostMedia", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                  MulDiv(900, dpi, 96), MulDiv(820, dpi, 96), nullptr, nullptr, instance, this);
        if (window_ == nullptr) {
            return;
        }
        const auto add = [&](const wchar_t *kind, const wchar_t *text, DWORD style, int id) {
            return CreateWindowExW(0u, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   instance, this);
        };
        canvas_ = add(kCanvasClass, L"Picture of the connections", WS_VSCROLL, kRouteCanvas);
        hint_ = add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, kRouteHint);
        list_name_ = add(L"STATIC", L"Connections", SS_LEFT, -1); // A screen reader reads it for the list.
        list_ = add(L"LISTBOX", L"", WS_TABSTOP | WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_WANTKEYBOARDINPUT, kRouteList);
        disconnect_ = add(L"BUTTON", L"Disconnect", WS_TABSTOP, kRouteDisconnect);
        from_name_ = add(L"STATIC", L"From", SS_LEFT, -1);
        from_ = add(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kRouteFrom);
        to_name_ = add(L"STATIC", L"To", SS_LEFT, -1);
        to_ = add(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kRouteTo);
        connect_ = add(L"BUTTON", L"Connect", WS_TABSTOP, kRouteConnect);
        pair_ = add(L"BUTTON", L"Pair with a computer...", WS_TABSTOP, kRoutePair);
        arrange_ = add(L"BUTTON", L"Arrange monitors...", WS_TABSTOP, kRouteArrange);
        set_fonts();
        refresh();
        SetTimer(window_, kRefresh, 250u, nullptr);
        ShowWindow(window_, show);
    }
    ~RouteWindow() {
        if (window_ != nullptr) {
            SetWindowLongPtrW(canvas_, GWLP_USERDATA, 0);
            SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
            DestroyWindow(window_);
        }
        DeleteObject(font_);
        DeleteObject(heading_);
        DeleteObject(background_);
        Gdiplus::GdiplusShutdown(gdiplus_);
    }
    RouteWindow(const RouteWindow &) = delete;
    RouteWindow &operator=(const RouteWindow &) = delete;

    HWND window() const { return window_; }

private:
    int scaled(int value) const { return MulDiv(value, static_cast<int>(GetDpiForWindow(window_)), 96); }

    void set_fonts() {
        const auto make = [&](int size, int weight) {
            return CreateFontW(-scaled(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        const HFONT text = make(14, FW_NORMAL), heading = make(15, FW_SEMIBOLD);
        for (const HWND each : {hint_, list_name_, list_, disconnect_, from_name_, from_, to_name_, to_, connect_, pair_, arrange_}) {
            SendMessageW(each, WM_SETFONT, reinterpret_cast<WPARAM>(text), TRUE);
        }
        DeleteObject(std::exchange(font_, text));
        DeleteObject(std::exchange(heading_, heading));
        lay_out();
    }

    void lay_out() {
        RECT area{};
        GetClientRect(window_, &area);
        const int margin = scaled(16), width = area.right - 2 * margin, line = scaled(30);
        const int bottom = area.bottom - margin - line;                  // Pair and Arrange.
        const int connect = bottom - scaled(12) - line;                  // From, To and Connect.
        const int names = editable() ? connect - scaled(24) : connect + line;
        const int list_height = std::clamp(static_cast<int>(area.bottom) / 6, scaled(64), scaled(150));
        const int list = names - (editable() ? scaled(10) : 0) - list_height;
        const int hint = list - scaled(24) - scaled(28);
        const auto put = [](HWND control, int x, int y, int w, int h) { MoveWindow(control, x, y, std::max(0, w), std::max(0, h), TRUE); };
        put(canvas_, 0, scaled(8), area.right, hint - scaled(12));
        put(hint_, margin, hint, width, scaled(22));
        put(list_name_, margin, list - scaled(24), width, scaled(20));
        const int button = scaled(120), gap = scaled(10);
        put(list_, margin, list, width - (editable() ? button + gap : 0), list_height);
        put(disconnect_, margin + width - button, list, button, line);
        const int box = (width - button - 2 * gap) / 2;
        put(from_name_, margin, names, box, scaled(20));
        put(to_name_, margin + box + gap, names, box, scaled(20));
        put(from_, margin, connect, box, scaled(320)); // With its open list.
        put(to_, margin + box + gap, connect, box, scaled(320));
        put(connect_, margin + width - button, connect, button, line);
        put(pair_, margin, bottom, scaled(190), line);
        put(arrange_, margin + scaled(190) + gap, bottom, scaled(190), line);
        arrange_picture();
    }

    void arrange_picture() {
        RECT area{};
        GetClientRect(canvas_, &area);
        int height = picture_ ? picture_->lay_out(area.right, GetDpiForWindow(window_)) : 0;
        SCROLLINFO info{sizeof(info), SIF_PAGE | SIF_RANGE, 0, std::max(0, height - 1), static_cast<UINT>(std::max(1L, area.bottom)), 0, 0};
        SetScrollInfo(canvas_, SB_VERT, &info, TRUE);
        GetClientRect(canvas_, &area); // The scroll bar may have come or gone.
        if (picture_) {
            height = picture_->lay_out(area.right, GetDpiForWindow(window_));
        }
        scroll_ = std::clamp(scroll_, 0, std::max(0, height - static_cast<int>(area.bottom)));
        SetScrollPos(canvas_, SB_VERT, scroll_, TRUE);
        InvalidateRect(canvas_, nullptr, FALSE);
    }

    bool editable() const { return picture_ && picture_->view().group && picture_->view().hub && !picture_->view().moving; }

    void refresh() {
        std::optional<Membership::View> view = actions_.view();
        std::string now = signature(view);
        if (picture_ && now == shown_) {
            return;
        }
        shown_ = std::move(now);
        std::vector<gm_group_route> chosen;
        if (picture_ && selected_) {
            chosen = picture_->lines()[*selected_].routes;
        }
        paired_ = view.has_value();
        picture_ = std::make_unique<RoutePicture>(view ? std::move(*view) : Membership::View{});
        // The positions of the computers stay when one joins only if the order of the keys does.
        selected_.reset();
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list_, LB_RESETCONTENT, 0, 0);
        for (size_t index = 0u; index < picture_->lines().size(); ++index) {
            const RoutePicture::Line &line = picture_->lines()[index];
            SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.text.c_str()));
            if (!chosen.empty() && same(chosen.front(), line.routes.front())) {
                selected_ = index;
            }
        }
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, TRUE);
        select(selected_);
        fill_from();
        for (const HWND each : {disconnect_, from_name_, from_, to_name_, to_, connect_}) {
            ShowWindow(each, editable() ? SW_SHOWNA : SW_HIDE);
        }
        lay_out();
        problem_.clear();
        show_hint();
    }

    std::wstring general_hint() const {
        const Membership::View &view = picture_->view();
        if (!view.group) {
            return paired_ ? L"Getting ready..." : L"This PC is not paired with a computer yet.";
        }
        const gm_group_config &config = view.group->config();
        if (view.moving) {
            for (uint32_t index = 0u; index < config.member_count; ++index) {
                if (config.members[index].role == GM_GROUP_BACKUP) {
                    return picture_->name(index) + L" is becoming the hub. Nothing can be changed until then.";
                }
            }
        }
        if (!view.hub) {
            return L"These connections are changed on " + picture_->name(gm_group_hub(&config)) + L", the hub.";
        }
        return config.member_count == 1u ? L"Pair with another computer to connect its devices with these."
                                         : L"Drag from what one computer sends to the same thing on another. Drag a line to move it, or to an empty place to disconnect it.";
    }

    void show_hint(const std::wstring &special = {}) {
        const std::wstring text = !special.empty() ? special : !problem_.empty() ? problem_ : general_hint();
        wchar_t now[512]{};
        GetWindowTextW(hint_, now, 512);
        if (text != now) {
            SetWindowTextW(hint_, text.c_str());
        }
    }

    void select(std::optional<size_t> line) {
        selected_ = line;
        SendMessageW(list_, LB_SETCURSEL, line ? static_cast<WPARAM>(*line) : static_cast<WPARAM>(-1), 0);
        EnableWindow(disconnect_, line && editable());
        InvalidateRect(canvas_, nullptr, FALSE);
    }

    static std::optional<size_t> chosen(HWND box) {
        const LRESULT at = SendMessageW(box, CB_GETCURSEL, 0, 0);
        return at == CB_ERR ? std::nullopt : std::optional(static_cast<size_t>(SendMessageW(box, CB_GETITEMDATA, static_cast<WPARAM>(at), 0)));
    }

    void add_choice(HWND box, size_t port) {
        const LRESULT at = SendMessageW(box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(picture_->describe(picture_->ports()[port]).c_str()));
        SendMessageW(box, CB_SETITEMDATA, static_cast<WPARAM>(at), static_cast<LPARAM>(port));
    }

    void fill_from() {
        const LRESULT before = SendMessageW(from_, CB_GETCURSEL, 0, 0);
        SendMessageW(from_, CB_RESETCONTENT, 0, 0);
        for (size_t index = 0u; index < picture_->ports().size(); ++index) {
            if (picture_->ports()[index].left) {
                add_choice(from_, index);
            }
        }
        SendMessageW(from_, CB_SETCURSEL, static_cast<WPARAM>(before), 0);
        fill_to();
    }

    void fill_to() {
        SendMessageW(to_, CB_RESETCONTENT, 0, 0);
        if (const std::optional<size_t> from = chosen(from_)) {
            for (size_t index = 0u; index < picture_->ports().size(); ++index) {
                const RoutePicture::Port &port = picture_->ports()[index];
                if ((!port.left || port.port.kind == GM_GROUP_CLIPBOARD) && picture_->join(*from, index).add_count != 0u) {
                    add_choice(to_, index);
                }
            }
        }
        const bool any = SendMessageW(to_, CB_GETCOUNT, 0, 0) > 0;
        SendMessageW(to_, CB_SETCURSEL, any ? 0u : static_cast<WPARAM>(-1), 0);
        EnableWindow(to_, any);
        EnableWindow(connect_, any && editable());
    }

    void tell(gm_status status) {
        refresh();
        problem_ = status == GM_OK               ? L""
                   : status == GM_STATE_CONFLICT ? L"The group had just changed. Please try again."
                                                 : L"That could not be saved: " + wide(gm_status_string(status));
        show_hint();
    }

    void connect(size_t a, size_t b, std::optional<size_t> moved = {}) {
        const gm_route_edit edit = picture_->join(a, b, moved);
        if (edit.add_count == 0u) {
            problem_ = picture_->remark(edit);
            show_hint();
            return;
        }
        const std::vector<gm_group_route> old = moved ? picture_->lines()[*moved].routes : std::vector<gm_group_route>();
        tell(actions_.apply(picture_->view().group, edit, old));
    }

    void disconnect() {
        if (selected_ && editable()) {
            const std::vector<gm_group_route> routes = picture_->lines()[*selected_].routes;
            tell(actions_.erase(picture_->view().group, routes));
        }
    }

    // A line that was pressed. It comes loose only when the mouse moves, so that a click just chooses it.
    struct Grip {
        size_t line = 0u;
        POINT pressed{};
        size_t loose = 0u; // The port that it leaves.
    };

    std::optional<size_t> moved() const { return dragged_ && grip_ ? std::optional(grip_->line) : std::nullopt; }

    bool over_canvas(LPARAM where) const {
        RECT area{};
        GetClientRect(canvas_, &area);
        return PtInRect(&area, {GET_X_LPARAM(where), GET_Y_LPARAM(where)}) != FALSE;
    }

    // What letting go at this place would do, in words.
    std::wstring outcome(std::optional<size_t> port, bool inside) const {
        if (port && port != dragged_ && !(grip_ && port == grip_->loose)) {
            return picture_->remark(picture_->join(*dragged_, *port, moved()));
        }
        return grip_ && !port && inside ? L"Let go here to disconnect." : L"";
    }

    void drop(std::optional<size_t> port, bool inside) {
        const size_t from = *dragged_;
        const std::optional<Grip> grip = std::exchange(grip_, std::nullopt);
        dragged_.reset();
        ReleaseCapture();
        InvalidateRect(canvas_, nullptr, FALSE);
        if (port && port != from && !(grip && port == grip->loose)) {
            connect(from, *port, grip ? std::optional(grip->line) : std::nullopt);
        } else if (grip && !port && inside) {
            tell(actions_.erase(picture_->view().group, std::vector<gm_group_route>(picture_->lines()[grip->line].routes)));
        } else {
            show_hint();
        }
    }

    POINT in_picture(LPARAM where) const { return {GET_X_LPARAM(where), GET_Y_LPARAM(where) + scroll_}; }

    void scroll_to(int position) {
        SCROLLINFO info{sizeof(info), SIF_POS, 0, 0, 0u, position, 0};
        SetScrollInfo(canvas_, SB_VERT, &info, TRUE);
        info.fMask = SIF_POS;
        GetScrollInfo(canvas_, SB_VERT, &info); // Within its limits.
        scroll_ = info.nPos;
        InvalidateRect(canvas_, nullptr, FALSE);
    }

    void paint_canvas() {
        PAINTSTRUCT paint{};
        const HDC screen = BeginPaint(canvas_, &paint);
        RECT area{};
        GetClientRect(canvas_, &area);
        const HDC memory = CreateCompatibleDC(screen);
        const HBITMAP bitmap = CreateCompatibleBitmap(screen, std::max(1L, area.right), std::max(1L, area.bottom));
        const HGDIOBJ before = SelectObject(memory, bitmap);
        FillRect(memory, &area, background_);
        if (picture_) {
            picture_->draw(memory, {selected_, dragged_, moved(), mouse_, scroll_}, font_, heading_);
        }
        BitBlt(screen, 0, 0, area.right, area.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, before);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(canvas_, &paint);
    }

    LRESULT handle_canvas(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_PAINT: paint_canvas(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_VSCROLL: {
            SCROLLINFO info{sizeof(info), SIF_ALL, 0, 0, 0u, 0, 0};
            GetScrollInfo(canvas_, SB_VERT, &info);
            const int step = LOWORD(first) == SB_LINEUP     ? -scaled(36)
                             : LOWORD(first) == SB_LINEDOWN ? scaled(36)
                             : LOWORD(first) == SB_PAGEUP   ? -static_cast<int>(info.nPage)
                             : LOWORD(first) == SB_PAGEDOWN ? static_cast<int>(info.nPage)
                                                            : 0;
            scroll_to(LOWORD(first) == SB_THUMBTRACK || LOWORD(first) == SB_THUMBPOSITION ? info.nTrackPos : scroll_ + step);
            return 0;
        }
        case WM_MOUSEWHEEL: scroll_to(scroll_ - MulDiv(GET_WHEEL_DELTA_WPARAM(first), scaled(72), WHEEL_DELTA)); return 0;
        case WM_LBUTTONDOWN: {
            const POINT at = in_picture(second);
            if (const std::optional<size_t> line = picture_->grip_at(at, selected_)) {
                problem_.clear();
                select(line);
                SetFocus(list_); // For the Delete key.
                if (editable()) {
                    grip_ = {*line, at, picture_->loose_end(*line, at)};
                    SetCapture(canvas_);
                }
            } else if (const std::optional<size_t> port = picture_->port_at(at)) {
                problem_.clear();
                if (editable()) {
                    dragged_ = port;
                    mouse_ = at;
                    SetCapture(canvas_);
                }
                select(std::nullopt);
            } else {
                select(std::nullopt);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            const POINT at = in_picture(second);
            const std::optional<size_t> port = picture_->port_at(at);
            if (grip_ && !dragged_ && std::max(std::abs(at.x - grip_->pressed.x), std::abs(at.y - grip_->pressed.y)) > scaled(5)) {
                const RoutePicture::Line &line = picture_->lines()[grip_->line];
                dragged_ = grip_->loose == line.from ? line.to : line.from;
            }
            if (dragged_) {
                mouse_ = at;
                show_hint(outcome(port, over_canvas(second)));
                InvalidateRect(canvas_, nullptr, FALSE);
            } else {
                const std::optional<size_t> line = port ? std::nullopt : picture_->line_at(at);
                show_hint(line ? picture_->lines()[*line].text : std::wstring());
                SetCursor(LoadCursorW(nullptr, (port && editable()) || line ? kHand : kArrow));
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (dragged_) {
                drop(picture_->port_at(in_picture(second)), over_canvas(second));
            } else if (grip_) { // Only a click.
                grip_.reset();
                ReleaseCapture();
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (dragged_ || grip_) { // Something else took the mouse, so nothing was dropped.
                dragged_.reset();
                grip_.reset();
                InvalidateRect(canvas_, nullptr, FALSE);
                show_hint();
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(second) == HTCLIENT) {
                return TRUE; // Moving the mouse sets it.
            }
            break;
        default: break;
        }
        return DefWindowProcW(canvas_, message, first, second);
    }

    LRESULT handle(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_ERASEBKGND: {
            RECT area{};
            GetClientRect(window_, &area);
            FillRect(reinterpret_cast<HDC>(first), &area, background_);
            return 1;
        }
        case WM_SIZE:
            if (picture_) {
                lay_out();
                InvalidateRect(window_, nullptr, TRUE);
            }
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO *>(second)->ptMinTrackSize = {scaled(620), scaled(520)};
            return 0;
        case WM_DPICHANGED: {
            const RECT &next = *reinterpret_cast<const RECT *>(second);
            SetWindowPos(window_, nullptr, next.left, next.top, next.right - next.left, next.bottom - next.top, SWP_NOZORDER | SWP_NOACTIVATE);
            set_fonts();
            return 0;
        }
        case WM_TIMER:
            // What the user is choosing from must not change underneath.
            if (!dragged_ && !grip_ && SendMessageW(from_, CB_GETDROPPEDSTATE, 0, 0) == 0 && SendMessageW(to_, CB_GETDROPPEDSTATE, 0, 0) == 0) {
                refresh();
            }
            return 0;
        case WM_MOUSEWHEEL: return SendMessageW(canvas_, message, first, second);
        case WM_VKEYTOITEM:
            if (LOWORD(first) == VK_DELETE) {
                disconnect();
                return -2;
            }
            return -1;
        case WM_CTLCOLORSTATIC:
            SetBkColor(reinterpret_cast<HDC>(first), kBackground);
            SetTextColor(reinterpret_cast<HDC>(first), kText);
            return reinterpret_cast<LRESULT>(background_);
        case WM_COMMAND:
            switch (LOWORD(first)) {
            case kRouteList:
                if (HIWORD(first) == LBN_SELCHANGE) {
                    const LRESULT at = SendMessageW(list_, LB_GETCURSEL, 0, 0);
                    select(at == LB_ERR ? std::nullopt : std::optional(static_cast<size_t>(at)));
                }
                return 0;
            case kRouteFrom:
                if (HIWORD(first) == CBN_SELCHANGE) {
                    fill_to();
                }
                return 0;
            case kRouteConnect:
                if (const auto from = chosen(from_), to = chosen(to_); from && to) {
                    connect(*from, *to);
                }
                return 0;
            case kRouteDisconnect: disconnect(); return 0;
            case kRoutePair: actions_.pair(); return 0;
            case kRouteArrange: actions_.arrange(); return 0;
            case IDCANCEL:
                if (dragged_ || grip_) {
                    ReleaseCapture();
                } else {
                    PostMessageW(window_, WM_CLOSE, 0, 0);
                }
                return 0;
            default: return 0;
            }
        default: break;
        }
        return DefWindowProcW(window_, message, first, second);
    }

    static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM first, LPARAM second);
    static LRESULT CALLBACK on_canvas(HWND window, UINT message, WPARAM first, LPARAM second);

    const RouteWindowActions actions_;
    ULONG_PTR gdiplus_ = 0u;
    HWND window_ = nullptr;
    HWND canvas_ = nullptr, hint_ = nullptr, list_name_ = nullptr, list_ = nullptr, disconnect_ = nullptr, from_name_ = nullptr, from_ = nullptr,
         to_name_ = nullptr, to_ = nullptr, connect_ = nullptr, pair_ = nullptr, arrange_ = nullptr;
    HFONT font_ = nullptr;
    HFONT heading_ = nullptr;
    HBRUSH background_ = CreateSolidBrush(kBackground);
    std::unique_ptr<RoutePicture> picture_;
    std::string shown_;
    bool paired_ = false;
    std::wstring problem_; // Until something else happens.
    std::optional<size_t> selected_;
    std::optional<size_t> dragged_; // The port where the line in the hand begins.
    std::optional<Grip> grip_;      // If that line was there before.
    POINT mouse_{};
    int scroll_ = 0;
};

std::unique_ptr<RouteWindow> open_window;

RouteWindow *owner(HWND window, UINT message, LPARAM second) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW *>(second)->lpCreateParams));
    }
    return reinterpret_cast<RouteWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

LRESULT CALLBACK RouteWindow::on_message(HWND window, UINT message, WPARAM first, LPARAM second) {
    RouteWindow *const self = owner(window, message, second);
    if (self == nullptr) {
        return DefWindowProcW(window, message, first, second);
    }
    self->window_ = window;
    if (message == WM_CLOSE) {
        open_window.reset(); // Destroys the window.
        return 0;
    }
    return self->handle(message, first, second);
}

LRESULT CALLBACK RouteWindow::on_canvas(HWND window, UINT message, WPARAM first, LPARAM second) {
    RouteWindow *const self = owner(window, message, second);
    if (self == nullptr || !self->picture_) {
        return DefWindowProcW(window, message, first, second);
    }
    return self->handle_canvas(message, first, second);
}

}

HWND open_route_window(HINSTANCE instance, RouteWindowActions actions, int show) {
    if (!open_window) {
        open_window = std::make_unique<RouteWindow>(instance, std::move(actions), show);
        if (open_window->window() == nullptr) {
            open_window.reset();
            return nullptr;
        }
    } else if (IsIconic(open_window->window())) {
        ShowWindow(open_window->window(), SW_RESTORE);
    }
    if (show != SW_HIDE) {
        SetForegroundWindow(open_window->window());
    }
    return open_window->window();
}

void close_route_window() { open_window.reset(); }

bool route_window_takes(MSG &message) { return open_window && IsDialogMessageW(open_window->window(), &message); }

}
