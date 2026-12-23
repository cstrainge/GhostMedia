#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mouse_capture.h"

#include <windows.h>

#include <wtsapi32.h>

#include <algorithm>
#include <bitset>
#include <future>
#include <stdexcept>
#include <variant>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kWindowClass[] = L"GhostMedia mouse capture";
constexpr UINT kWork = WM_APP + 1u;
constexpr UINT_PTR kTimer = 1u;
constexpr UINT kTimerMs = 50u;
constexpr LONG kClearPixels = 120;
constexpr ULONG_PTR kQuietTag = 0x474D5131u;
constexpr WORD kUnusedKey = 0xE8u; // Windows gives it no meaning.
constexpr LONG kReturnInset = 80;

InputSource::Time now() { return std::chrono::steady_clock::now(); }

// The monitor that reaches furthest toward the edge, so that nothing lies beyond it.
RECT outermost(gm_input_edge edge) {
    struct Search {
        gm_input_edge edge;
        RECT best{};
        bool found = false;
    } search{edge};
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR, HDC, LPRECT rect, LPARAM context) -> BOOL {
            auto &state = *reinterpret_cast<Search *>(context);
            const bool further = !state.found || (state.edge == GM_INPUT_EDGE_LEFT     ? rect->left < state.best.left
                                                  : state.edge == GM_INPUT_EDGE_RIGHT  ? rect->right > state.best.right
                                                  : state.edge == GM_INPUT_EDGE_TOP    ? rect->top < state.best.top
                                                                                       : rect->bottom > state.best.bottom);
            if (further) {
                state.best = *rect;
                state.found = true;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.best;
}

bool vertical(gm_input_edge edge) { return edge == GM_INPUT_EDGE_LEFT || edge == GM_INPUT_EDGE_RIGHT; }

InputSource::Pointer windows_pointer(gm_input_edge edge) {
    InputSource::Pointer pointer;
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor)) { // For example on the lock screen's desktop.
        pointer.may_cross = false;
        return pointer;
    }
    const RECT screen = outermost(edge);
    const POINT at = cursor.ptScreenPos;
    if (!PtInRect(&screen, at)) {
        pointer.clear = true;
        return pointer;
    }
    const LONG distance = edge == GM_INPUT_EDGE_LEFT    ? at.x - screen.left
                          : edge == GM_INPUT_EDGE_RIGHT ? screen.right - 1 - at.x
                          : edge == GM_INPUT_EDGE_TOP   ? at.y - screen.top
                                                        : screen.bottom - 1 - at.y;
    pointer.at_edge = distance <= 0;
    pointer.clear = distance >= kClearPixels;
    const LONG length = std::max(1L, vertical(edge) ? screen.bottom - screen.top - 1 : screen.right - screen.left - 1);
    const LONG along = vertical(edge) ? at.y - screen.top : at.x - screen.left;
    pointer.position = static_cast<uint16_t>(MulDiv(along, 65'535, length));
    // Games hide the pointer or confine it to their window.
    RECT clip{};
    const RECT whole{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                     GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                     GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    const bool confined = GetClipCursor(&clip) && (clip.left > whole.left || clip.top > whole.top ||
                                                   clip.right < whole.right || clip.bottom < whole.bottom);
    pointer.may_cross = (cursor.flags & CURSOR_SHOWING) != 0u && !confined;
    return pointer;
}

const char *describe(InputSource::End reason) {
    using End = InputSource::End;
    switch (reason) {
    case End::edge: return "it crossed the edge";
    case End::target_input: return "the other computer's own mouse or keyboard was used";
    case End::permission: return "the other computer withdrew permission";
    case End::locked: return "a computer was locked or asked for permission";
    case End::silence: return "the other computer went quiet";
    case End::stopped: return "sharing stopped";
    case End::target_ended: return "the other computer ended it";
    }
    return "unknown";
}

}

struct MouseCapture::Impl {
    struct Connected { bool value; };
    using Work = std::variant<Connected, gm_input_message, InputSource::End>;

    Impl(MouseCapture &capture, Config settings) : owner(capture), config(std::move(settings)) {
        std::promise<void> ready;
        auto started = ready.get_future();
        thread = std::thread([this, &ready] { run(ready); });
        try {
            started.get();
        } catch (...) {
            thread.join();
            throw;
        }
    }

    ~Impl() {
        PostMessageW(window, WM_CLOSE, 0, 0);
        thread.join();
    }

    void post(Work item) {
        {
            std::lock_guard lock(mutex);
            work.push_back(std::move(item));
        }
        PostMessageW(window, kWork, 0, 0);
    }

    void run(std::promise<void> &ready) {
        // Windows asks the hook about every event, so a late answer makes the pointer lag.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        // Pointer and monitor positions must use the same, unscaled pixels.
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        current = this;
        try {
            start();
        } catch (...) {
            stop();
            ready.set_exception(std::current_exception());
            return;
        }
        ready.set_value();
        MSG message;
        while (GetMessageW(&message, nullptr, 0u, 0u) > 0) {
            DispatchMessageW(&message);
        }
        stop();
    }

    void start() {
        const HINSTANCE module = GetModuleHandleW(nullptr);
        WNDCLASSW type{};
        type.lpfnWndProc = window_message;
        type.hInstance = module;
        type.lpszClassName = kWindowClass;
        RegisterClassW(&type); // Fails harmlessly the second time.
        window = CreateWindowW(kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, nullptr);
        if (window == nullptr) {
            throw std::runtime_error("cannot create the mouse capture window");
        }
        const RAWINPUTDEVICE mouse{1u, 2u, RIDEV_INPUTSINK, window};
        if (!RegisterRawInputDevices(&mouse, 1u, sizeof(mouse))) {
            throw std::runtime_error("cannot read the mouse's movement");
        }
        hook = SetWindowsHookExW(WH_MOUSE_LL, mouse_event, module, 0u);
        if (hook == nullptr) {
            throw std::runtime_error("cannot intercept the mouse");
        }
        WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION);
        SetTimer(window, kTimer, kTimerMs, nullptr);
        // Ctrl+Alt+Delete and permission prompts, which no app may watch.
        desktop_hook = SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, nullptr, desktop_switched, 0u,
                                       0u, WINEVENT_OUTOFCONTEXT);
    }

    void stop() {
        guarded([this] { source.release(InputSource::End::stopped, now()); });
        stop_keyboard();
        if (desktop_hook != nullptr) {
            UnhookWinEvent(desktop_hook);
        }
        if (hook != nullptr) {
            UnhookWindowsHookEx(hook);
        }
        if (window != nullptr) {
            const RAWINPUTDEVICE mouse{1u, 2u, RIDEV_REMOVE, nullptr};
            RegisterRawInputDevices(&mouse, 1u, sizeof(mouse));
            WTSUnRegisterSessionNotification(window);
            DestroyWindow(window);
        }
        current = nullptr;
    }

    // Keys that are already down belong to the apps here until they come up.
    void start_keyboard() {
        held_before.reset();
        for (int key = VK_BACK; key < 0xFF; ++key) {
            const bool either_side = key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU;
            held_before[static_cast<size_t>(key)] = !either_side && (GetAsyncKeyState(key) & 0x8000) != 0;
        }
        // Released with nothing pressed in between, the Windows key opens the Start menu and
        // Alt a window's menu. The apps here will not see what is pressed in between.
        if (held_before[VK_LWIN] || held_before[VK_RWIN] || held_before[VK_LMENU] || held_before[VK_RMENU]) {
            INPUT quiet[2]{};
            for (INPUT &input : quiet) {
                input.type = INPUT_KEYBOARD;
                input.ki.wVk = kUnusedKey;
                input.ki.dwExtraInfo = kQuietTag;
            }
            quiet[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(2u, quiet, sizeof(INPUT));
        }
        if (keyboard_hook == nullptr) {
            keyboard_hook = SetWindowsHookExW(WH_KEYBOARD_LL, key_event, GetModuleHandleW(nullptr), 0u);
            if (keyboard_hook == nullptr) {
                say("the keyboard stays here: Windows did not allow it to be shared");
            }
        }
    }

    void stop_keyboard() {
        if (keyboard_hook != nullptr) {
            UnhookWindowsHookEx(keyboard_hook);
            keyboard_hook = nullptr;
        }
    }

    // Runs something that may send or receive, then reports what changed.
    template <typename Action> void guarded(Action action) {
        try {
            action();
        } catch (const std::exception &error) {
            say(std::string("mouse sharing stopped: ") + error.what());
            is_connected = false;
            owner.failed_ = true;
            try {
                source.release(InputSource::End::stopped, now());
            } catch (const std::exception &) {
                // The mouse is home already; only the message was not sent.
            }
        }
        const bool controls = source.controlling();
        if (controls != owner.controlling_.exchange(controls) && controls) {
            say("the mouse is on the other computer");
            start_keyboard();
        }
        if (const auto refusal = source.take_refusal()) {
            const char *const reasons[]{"it has not given permission", "it is locked", "it is busy", "it cannot do it now"};
            say(std::string("the other computer refused the mouse: ") + reasons[*refusal - 1]);
        }
        if (const auto ended = source.take_ended()) {
            say(std::string("the mouse is back: ") + describe(ended->reason));
            if (ended->reason == InputSource::End::edge && config.only_tag == 0u) {
                place(ended->position);
            }
        }
    }

    // Puts the pointer well inside the screen, at the height where it left the other one.
    void place(uint16_t position) const {
        const RECT screen = outermost(config.edge);
        const LONG width = screen.right - screen.left, height = screen.bottom - screen.top;
        const LONG inset = std::min(kReturnInset, (vertical(config.edge) ? width : height) / 2);
        LONG x = screen.left + MulDiv(position, width - 1, 65'535);
        LONG y = screen.top + MulDiv(position, height - 1, 65'535);
        switch (config.edge) {
        case GM_INPUT_EDGE_LEFT: x = screen.left + inset; break;
        case GM_INPUT_EDGE_RIGHT: x = screen.right - 1 - inset; break;
        case GM_INPUT_EDGE_TOP: y = screen.top + inset; break;
        case GM_INPUT_EDGE_BOTTOM: y = screen.bottom - 1 - inset; break;
        }
        SetCursorPos(x, y);
    }

    void say(const std::string &text) const {
        if (config.log) {
            config.log(text);
        }
    }

    bool ours(uintptr_t tag) const { return config.only_tag == 0u || tag == config.only_tag; }

    void raw_input(HRAWINPUT handle) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1) ||
            input.header.dwType != RIM_TYPEMOUSE || !ours(input.data.mouse.ulExtraInformation)) {
            return;
        }
        const RAWMOUSE &mouse = input.data.mouse;
        // Tablets and remote desktops report positions, which have no counts to add up.
        if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0u || (mouse.lLastX == 0 && mouse.lLastY == 0) || !is_connected) {
            return;
        }
        guarded([&] {
            const auto where = source.controlling() ? InputSource::Pointer{}
                               : config.pointer     ? config.pointer()
                                                    : windows_pointer(config.edge);
            source.moved(mouse.lLastX, mouse.lLastY, where, now());
        });
    }

    // Windows calls the hook at once, but queues the movement. Take the queued movement
    // first, so that a click lands where the mouse was.
    void take_queued_movement() {
        MSG message;
        while (PeekMessageW(&message, window, WM_INPUT, WM_INPUT, PM_REMOVE)) {
            DispatchMessageW(&message);
        }
    }

    // Returns true if local apps must not see the event.
    bool intercept(WPARAM kind, const MSLLHOOKSTRUCT &event) {
        if (!ours(event.dwExtraInfo)) {
            return false;
        }
        if (kind == WM_MOUSEMOVE) {
            return source.controlling();
        }
        take_queued_movement();
        bool hide = false;
        guarded([&] {
            const auto detail = static_cast<int16_t>(HIWORD(event.mouseData));
            const uint32_t extra = detail == XBUTTON1 ? 4u : 5u;
            switch (kind) {
            case WM_LBUTTONDOWN: hide = source.button(1u, true, now()); break;
            case WM_LBUTTONUP: hide = source.button(1u, false, now()); break;
            case WM_RBUTTONDOWN: hide = source.button(2u, true, now()); break;
            case WM_RBUTTONUP: hide = source.button(2u, false, now()); break;
            case WM_MBUTTONDOWN: hide = source.button(3u, true, now()); break;
            case WM_MBUTTONUP: hide = source.button(3u, false, now()); break;
            case WM_XBUTTONDOWN: hide = source.button(extra, true, now()); break;
            case WM_XBUTTONUP: hide = source.button(extra, false, now()); break;
            case WM_MOUSEWHEEL: hide = source.wheel(detail, 0); break;
            case WM_MOUSEHWHEEL: hide = source.wheel(0, detail); break;
            default: break;
            }
        });
        return hide;
    }

    bool intercept(const KBDLLHOOKSTRUCT &event) {
        if (event.dwExtraInfo == kQuietTag || !ours(event.dwExtraInfo) || event.vkCode > 0xFFu) {
            return false;
        }
        const bool down = (event.flags & LLKHF_UP) == 0u;
        if (held_before[event.vkCode]) {
            held_before[event.vkCode] = down;
            return down && source.controlling();
        }
        uint32_t scan = event.scanCode;
        bool extended = (event.flags & LLKHF_EXTENDED) != 0u;
        if (scan == 0u) { // From another program, by name only.
            const UINT code = MapVirtualKeyW(event.vkCode, MAPVK_VK_TO_VSC_EX);
            scan = code & 0xFFu;
            extended = (code & 0xFF00u) != 0u;
        }
        KeyUsage key = key_usage(event.vkCode, scan, extended);
        if (key.page == 0u) {
            key.usage = event.vkCode;
        }
        take_queued_movement();
        bool hide = false;
        guarded([&] { hide = source.key(key, down); });
        return hide;
    }

    void do_work() {
        std::vector<Work> items;
        {
            std::lock_guard lock(mutex);
            items.swap(work);
        }
        for (const Work &item : items) {
            guarded([&] {
                if (const auto *connection = std::get_if<Connected>(&item)) {
                    if (!connection->value) {
                        is_connected = false;
                        source.release(InputSource::End::stopped, now());
                    } else {
                        // Control and sequence numbers start again with each connection.
                        source.release(InputSource::End::stopped, now());
                        source.restart();
                        owner.failed_ = false;
                        is_connected = true;
                    }
                } else if (const auto *message = std::get_if<gm_input_message>(&item)) {
                    if (is_connected) {
                        source.received(*message, now());
                    }
                } else {
                    source.release(std::get<InputSource::End>(item), now());
                }
            });
        }
    }

    static LRESULT CALLBACK mouse_event(int code, WPARAM kind, LPARAM detail) {
        if (code == HC_ACTION && current != nullptr &&
            current->intercept(kind, *reinterpret_cast<const MSLLHOOKSTRUCT *>(detail))) {
            return 1;
        }
        return CallNextHookEx(nullptr, code, kind, detail);
    }

    static LRESULT CALLBACK key_event(int code, WPARAM kind, LPARAM detail) {
        if (code == HC_ACTION && current != nullptr && current->intercept(*reinterpret_cast<const KBDLLHOOKSTRUCT *>(detail))) {
            return 1;
        }
        return CallNextHookEx(nullptr, code, kind, detail);
    }

    static void CALLBACK desktop_switched(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
        if (current != nullptr) {
            current->guarded([] {
                current->source.release(InputSource::End::locked, now());
                current->source.forget_keys(); // Their release may have gone to the other desktop.
            });
        }
    }

    static LRESULT CALLBACK window_message(HWND window, UINT message, WPARAM first, LPARAM second) {
        if (current != nullptr) {
            switch (message) {
            case WM_INPUT: current->raw_input(reinterpret_cast<HRAWINPUT>(second)); break;
            case kWork: current->do_work(); return 0;
            case WM_TIMER:
                current->guarded([] { current->source.tick(now()); });
                if (!current->source.controlling() && !current->source.holds_keys()) {
                    current->stop_keyboard();
                }
                return 0;
            case WM_WTSSESSION_CHANGE:
                if (first == WTS_SESSION_LOCK || first == WTS_CONSOLE_DISCONNECT || first == WTS_REMOTE_DISCONNECT) {
                    current->guarded([] { current->source.release(InputSource::End::locked, now()); });
                }
                return 0;
            case WM_CLOSE: PostQuitMessage(0); return 0;
            default: break;
            }
        }
        return DefWindowProcW(window, message, first, second);
    }

    static thread_local Impl *current;

    MouseCapture &owner;
    const Config config;
    InputSource source{config.edge, config.is_client,
                       [this](const gm_input_message &message) {
                           if (is_connected) {
                               config.send(message);
                           }
                       },
                       config.tuning};
    bool is_connected = false;
    HWND window = nullptr;
    HHOOK hook = nullptr;
    HHOOK keyboard_hook = nullptr; // Only during control, and until the keys pressed then are up.
    HWINEVENTHOOK desktop_hook = nullptr;
    std::bitset<256> held_before;
    std::mutex mutex;
    std::vector<Work> work;
    std::thread thread;
};

thread_local MouseCapture::Impl *MouseCapture::Impl::current = nullptr;

MouseCapture::MouseCapture(Config config) : impl_(std::make_unique<Impl>(*this, std::move(config))) {}
MouseCapture::~MouseCapture() = default;
void MouseCapture::connected(bool connected) { impl_->post(Impl::Connected{connected}); }
void MouseCapture::received(const gm_input_message &message) { impl_->post(message); }
void MouseCapture::release(InputSource::End reason) { impl_->post(reason); }

}
