#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mouse_capture.h"

#include "injector.h"
#include "input_target.h"
#include "lock_screen.h"
#include "monitors.h"

#include <windows.h>

#include <wtsapi32.h>

#include <algorithm>
#include <bitset>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <variant>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kWindowClass[] = L"GhostMedia mouse capture";
constexpr UINT kWork = WM_APP + 1u;
constexpr UINT_PTR kTimer = 1u;
constexpr UINT kTimerMs = 50u;
constexpr UINT kControlledTimerMs = 10u; // For smooth key repeat.
constexpr LONG kClearPixels = 120;
constexpr ULONG_PTR kQuietTag = 0x474D5131u;
constexpr WORD kUnusedKey = 0xE8u; // Windows gives it no meaning.
constexpr LONG kReturnInset = 80;

InputSource::Time now() { return std::chrono::steady_clock::now(); }

bool vertical(uint32_t edge) { return edge == GM_INPUT_EDGE_LEFT || edge == GM_INPUT_EDGE_RIGHT; }

uint32_t position_along(LONG at, uint32_t length) {
    return length < 2u ? 0u : static_cast<uint32_t>(MulDiv(at, 65'535, static_cast<int>(length - 1u)));
}

// Games hide the pointer or confine it to their window.
bool pointer_held(const CURSORINFO &cursor) {
    RECT clip{};
    const RECT whole{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                     GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                     GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    const bool confined = GetClipCursor(&clip) && (clip.left > whole.left || clip.top > whole.top ||
                                                   clip.right < whole.right || clip.bottom < whole.bottom);
    return (cursor.flags & CURSOR_SHOWING) == 0u || confined;
}

// x and y are the movement, which decides between two edges in a corner.
InputSource::Pointer windows_pointer(const Desk &desk, LONG x, LONG y) {
    InputSource::Pointer pointer;
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor)) { // For example on the lock screen's desktop.
        pointer.may_cross = false;
        return pointer;
    }
    pointer.clear = true;
    for (const gm_monitor &screen : desk.own()) {
        const LONG left = cursor.ptScreenPos.x - screen.x;
        const LONG top = cursor.ptScreenPos.y - screen.y;
        const LONG right = static_cast<LONG>(screen.width) - 1 - left;
        const LONG bottom = static_cast<LONG>(screen.height) - 1 - top;
        if (left < 0 || top < 0 || right < 0 || bottom < 0) {
            continue;
        }
        const struct { gm_input_edge edge; LONG distance; } sides[]{
            {GM_INPUT_EDGE_LEFT, left}, {GM_INPUT_EDGE_RIGHT, right}, {GM_INPUT_EDGE_TOP, top}, {GM_INPUT_EDGE_BOTTOM, bottom}};
        for (const auto &side : sides) {
            if (side.distance >= kClearPixels) {
                continue;
            }
            const uint32_t position = vertical(side.edge) ? position_along(top, screen.height) : position_along(left, screen.width);
            const auto to = desk.beyond(screen.id, side.edge, position);
            if (!to) {
                continue;
            }
            pointer.clear = false;
            const bool along_movement = vertical(side.edge) == (std::abs(x) >= std::abs(y));
            if (side.distance == 0 && (!pointer.at_edge || along_movement)) {
                pointer.at_edge = true;
                pointer.edge = side.edge;
                pointer.to = *to;
            }
        }
        break;
    }
    pointer.may_cross = !pointer_held(cursor);
    return pointer;
}

const char *describe_target(uint32_t reason) {
    switch (reason) {
    case 0u: return "it went quiet";
    case GM_INPUT_LEAVE_EDGE: return "it crossed the edge";
    case GM_INPUT_LEAVE_LOCAL_INPUT: return "this PC's own mouse or keyboard was used";
    case GM_INPUT_LEAVE_PERMISSION: return "this PC no longer allows it";
    case GM_INPUT_LEAVE_LOCKED: return "a computer was locked or asked for permission";
    default: return "sharing stopped";
    }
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

    // This PC for the InputTarget. Everything it injects carries kInjectedTag.
    class Host final : public InputTargetHost {
    public:
        explicit Host(Impl &of) : impl(of) {}
        bool allowed() const override { return impl.config.may_be_controlled && impl.config.may_be_controlled(); }
        bool busy() const override { return impl.source.busy(); }
        std::optional<Pointer> pointer() const override {
            if (impl.is_away) {
                return std::nullopt;
            }
            if (impl.is_locked) { // Nothing holds the pointer there, even if it is not shown.
                const auto at = impl.lock_screen.pointer();
                return at ? std::optional(Pointer{at->x, at->y, false}) : std::nullopt;
            }
            CURSORINFO cursor{};
            cursor.cbSize = sizeof(cursor);
            if (!impl.sees_desktop() || !GetCursorInfo(&cursor)) {
                return std::nullopt;
            }
            return Pointer{cursor.ptScreenPos.x, cursor.ptScreenPos.y, pointer_held(cursor)};
        }
        const std::vector<gm_monitor> &monitors() const override { return impl.desk.own(); }
        KeyRepeat key_repeat() const override {
            int delay = 1;     // 0 to 3 are 250 to 1000 ms.
            DWORD speed = 31u; // 0 to 31 are about 2.5 to 30 times a second.
            SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0u, &delay, 0u);
            SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0u, &speed, 0u);
            const double rate = 2.5 + 27.5 * static_cast<double>(std::min(speed, DWORD{31u})) / 31.0;
            return {std::chrono::milliseconds(250 * (std::clamp(delay, 0, 3) + 1)), std::chrono::milliseconds(static_cast<int>(1000.0 / rate))};
        }
        WheelSetting wheel_setting() const override {
            WheelSetting setting;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0u, &setting.lines, 0u);
            SystemParametersInfoW(SPI_GETWHEELSCROLLCHARS, 0u, &setting.characters, 0u);
            return setting;
        }
        void place(int32_t x, int32_t y) override {
            if (!impl.is_locked) {
                SetCursorPos(x, y);
            } else {
                impl.lock_screen.send(LockScreenRequest::place, x, y);
            }
        }
        void move(int32_t x, int32_t y) override {
            if (!impl.is_locked) {
                inject_movement(x, y);
            } else {
                impl.lock_screen.send(LockScreenRequest::move, x, y);
            }
        }
        void wheel(int32_t vertical, int32_t horizontal) override {
            if (!impl.is_locked) {
                inject_wheel(vertical, horizontal);
            } else {
                impl.lock_screen.send(LockScreenRequest::wheel, vertical, horizontal);
            }
        }
        // The guard learns of a press before it happens, and of a release after it.
        void button(uint32_t button, bool down) override {
            if (down && impl.config.guard != nullptr) {
                impl.config.guard->button(button, true);
            }
            if (!impl.is_locked) {
                inject_button(button, down);
            } else {
                impl.lock_screen.send(LockScreenRequest::button, static_cast<int32_t>(button), 0, down);
            }
            if (!down && impl.config.guard != nullptr) {
                impl.config.guard->button(button, false);
            }
        }
        bool key(KeyUsage key, bool down) override {
            if (down && impl.config.guard != nullptr) {
                impl.config.guard->key(key, true);
            }
            const bool known = !impl.is_locked ? inject_key(key, down)
                                               : impl.lock_screen.send(LockScreenRequest::key, static_cast<int32_t>(key.page),
                                                                       static_cast<int32_t>(key.usage), down);
            if ((!down || !known) && impl.config.guard != nullptr) {
                impl.config.guard->key(key, false);
            }
            return known;
        }

    private:
        Impl &impl;
    };
    using Work = std::variant<Connected, gm_input_message, gm_desk_message, gm_desk_place, InputSource::End>;

    Impl(MouseCapture &capture, Config settings)
        : owner(capture), config(std::move(settings)), host(*this), target(!config.is_client, host, [this](const gm_input_message &message) {
              if (is_connected) {
                  config.send(message);
              }
          }) {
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
        // Never shown, but not a message-only window: those are not told about monitors.
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWindowClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, module, nullptr);
        if (window == nullptr) {
            throw std::runtime_error("cannot create the mouse capture window");
        }
        desk.set_own(read_monitors());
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
        guarded([this] {
            target.end(GM_INPUT_LEAVE_ENDING);
            source.release(InputSource::End::stopped, now());
        });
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
        hook_keyboard();
    }

    void hook_keyboard() {
        if (keyboard_hook == nullptr) {
            keyboard_hook = SetWindowsHookExW(WH_KEYBOARD_LL, key_event, GetModuleHandleW(nullptr), 0u);
            if (keyboard_hook == nullptr) {
                say("Windows did not allow the keyboard to be watched");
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
            target.restart(); // Releases everything, and sends nothing.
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
        const bool controlled = target.controlled();
        const auto target_ended = target.take_ended();
        if (controlled != owner.controlled_.exchange(controlled)) {
            SetTimer(window, kTimer, controlled ? kControlledTimerMs : kTimerMs, nullptr);
            if (controlled) {
                say(is_locked ? "the other computer controls this PC, which is locked" : "the other computer controls this PC");
                held_before.reset();
                hook_keyboard(); // Someone who types here takes control back.
            } else {
                say(std::string("the other computer no longer controls this PC: ") + describe_target(target_ended.value_or(0u)));
            }
        }
        if (const auto refusal = source.take_refusal()) {
            const char *const reasons[]{"it has not given permission", "it is locked", "it is busy", "it cannot do it now"};
            say(std::string("the other computer refused the mouse: ") + reasons[*refusal - 1]);
        }
        if (const auto ended = source.take_ended()) {
            say(std::string("the mouse is back: ") + describe(ended->reason));
            if (ended->reason == InputSource::End::edge && config.only_tag == 0u) {
                place(ended->from);
            }
        }
    }

    // Puts the pointer well inside the monitor beside which it left the other computer.
    void place(const gm_desk_arrival &from) const {
        const auto to = desk.home(from.monitor, from.edge, from.position);
        if (!to) {
            return; // It stays where it left.
        }
        for (const gm_monitor &screen : desk.own()) {
            if (screen.id != to->monitor) {
                continue;
            }
            const auto width = static_cast<LONG>(screen.width), height = static_cast<LONG>(screen.height);
            const LONG inset = std::min(kReturnInset, (vertical(to->edge) ? width : height) / 2);
            LONG x = MulDiv(static_cast<int>(to->position), width - 1, 65'535);
            LONG y = MulDiv(static_cast<int>(to->position), height - 1, 65'535);
            switch (to->edge) {
            case GM_INPUT_EDGE_LEFT: x = inset; break;
            case GM_INPUT_EDGE_RIGHT: x = width - 1 - inset; break;
            case GM_INPUT_EDGE_TOP: y = inset; break;
            default: y = height - 1 - inset; break;
            }
            SetCursorPos(screen.x + x, screen.y + y);
        }
    }

    void show_desk() const {
        if (config.desk_changed) {
            config.desk_changed(desk.other(), desk.place());
        }
    }

    void say(const std::string &text) const {
        if (config.log) {
            config.log(text);
        }
    }

    bool ours(uintptr_t tag) const { return config.only_tag == 0u ? tag != kInjectedTag : tag == config.only_tag; }
    // False during Ctrl+Alt+Delete and permission prompts, which are on a desktop of their own.
    bool sees_desktop() {
        if (is_hidden) {
            const HDESK shown = OpenInputDesktop(0u, FALSE, DESKTOP_READOBJECTS);
            is_hidden = shown == nullptr;
            if (shown != nullptr) {
                CloseDesktop(shown);
            }
        }
        return !is_hidden;
    }

    bool may_share() const { return !config.may_share || config.may_share(); }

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
        if (target.controlled()) {
            if (input.header.hDevice != nullptr || config.only_tag != 0u) { // Not from another program.
                guarded([&] { target.local_movement(mouse.lLastX, mouse.lLastY, now()); });
            }
            return;
        }
        if (!may_share()) {
            return;
        }
        guarded([&] {
            const auto where = source.controlling() ? InputSource::Pointer{}
                               : config.pointer     ? config.pointer()
                                                    : windows_pointer(desk, mouse.lLastX, mouse.lLastY);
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
        if (target.controlled() && ((event.flags & LLMHF_INJECTED) == 0u || config.only_tag != 0u)) {
            guarded([&] { target.local_press(); });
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
        if (target.controlled()) {
            if (down && ((event.flags & LLKHF_INJECTED) == 0u || config.only_tag != 0u)) {
                guarded([&] { target.local_press(); });
            }
            return false;
        }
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
                        target.restart();
                        desk.disconnect();
                    } else {
                        // Control and sequence numbers start again with each connection.
                        source.release(InputSource::End::stopped, now());
                        source.restart();
                        target.restart();
                        owner.failed_ = false;
                        is_connected = true;
                        desk.connect();
                    }
                } else if (const auto *message = std::get_if<gm_input_message>(&item)) {
                    if (is_connected) {
                        if (target.takes(*message)) {
                            target.received(*message, now());
                        } else {
                            source.received(*message, now());
                        }
                    }
                } else if (const auto *change = std::get_if<gm_desk_message>(&item)) {
                    if (is_connected) {
                        if (change->kind == GM_INPUT_EXIT) {
                            target.received_exit(*change);
                        } else {
                            desk.received(*change);
                            show_desk();
                        }
                    }
                } else if (const auto *place = std::get_if<gm_desk_place>(&item)) {
                    desk.arrange(*place);
                    show_desk();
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
            current->is_hidden = true; // Until it is found not to be. The target waits a moment.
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
                current->guarded([] {
                    if (current->source.busy() && !current->may_share()) {
                        current->source.release(InputSource::End::stopped, now());
                    }
                    current->source.tick(now());
                    current->target.tick(now());
                });
                if (!current->target.controlled() && !current->source.controlling() && !current->source.holds_keys()) {
                    current->stop_keyboard();
                }
                return 0;
            case WM_WTSSESSION_CHANGE:
                if (first == WTS_SESSION_LOCK || first == WTS_CONSOLE_DISCONNECT || first == WTS_REMOTE_DISCONNECT) {
                    const bool locks = first == WTS_SESSION_LOCK; // The other computer may unlock it.
                    (locks ? current->is_locked : current->is_away) = true;
                    current->guarded([locks] {
                        if (!locks) {
                            current->target.end(GM_INPUT_LEAVE_LOCKED);
                        }
                        current->source.release(InputSource::End::locked, now());
                    });
                } else if (first == WTS_SESSION_UNLOCK) {
                    current->is_locked = false;
                    current->lock_screen.detach();
                } else if (first == WTS_CONSOLE_CONNECT || first == WTS_REMOTE_CONNECT) {
                    current->is_away = false;
                }
                return 0;
            case WM_DISPLAYCHANGE:
                current->guarded([] { current->desk.set_own(read_monitors()); });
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
    Desk desk{config.is_client, config.place,
              [this](const gm_desk_message &message) {
                  if (is_connected) {
                      config.send(message);
                  }
              },
              [](const gm_desk_place &) {}};
    InputSource source{config.is_client,
                       [this](const gm_input_message &message) {
                           if (is_connected) {
                               config.send(message);
                           }
                       },
                       config.tuning};
    LockScreen lock_screen; // Before the target, which may still release keys there.
    Host host;
    InputTarget target;
    bool is_connected = false;
    bool is_locked = false;
    bool is_away = false;   // Another user has the screen.
    bool is_hidden = false; // Perhaps; see sees_desktop.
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
void MouseCapture::received(const std::variant<gm_input_message, gm_desk_message> &item) {
    std::visit([this](const auto &message) { impl_->post(message); }, item);
}
void MouseCapture::arrange(const gm_desk_place &place) { impl_->post(place); }
void MouseCapture::release(InputSource::End reason) { impl_->post(reason); }

}
