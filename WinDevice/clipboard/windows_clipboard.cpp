#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "windows_clipboard.h"

#include "clipboard_contents.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <future>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kClass[] = L"GhostMediaClipboard";
constexpr UINT kOffered = WM_APP + 1u; // An owned Offered.
constexpr UINT kEnded = WM_APP + 2u;   // An owned std::shared_ptr<ClipboardExchange>.
constexpr UINT kQuit = WM_APP + 3u;
constexpr uint32_t kText = 1u << GM_CLIPBOARD_TEXT;
constexpr uint32_t kImage = 1u << GM_CLIPBOARD_PNG;

struct Offered {
    std::shared_ptr<ClipboardExchange> from;
    uint32_t change = 0u;
    uint32_t formats = 0u;
    bool first = false;
};

struct Formats {
    UINT png = RegisterClipboardFormatW(L"PNG");
    // How apps such as password managers ask to be left alone.
    UINT excluded = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    UINT ignored = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    UINT in_history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    UINT in_cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    UINT virtual_files = RegisterClipboardFormatW(L"FileGroupDescriptorW");
};

// Another app may hold the clipboard for a moment.
class OpenedClipboard {
public:
    explicit OpenedClipboard(HWND window) {
        for (int attempt = 0; attempt < 25 && !open_; ++attempt) {
            if (attempt != 0) {
                Sleep(10u);
            }
            open_ = OpenClipboard(window) != FALSE;
        }
    }
    ~OpenedClipboard() {
        if (open_) {
            CloseClipboard();
        }
    }
    OpenedClipboard(const OpenedClipboard &) = delete;
    OpenedClipboard &operator=(const OpenedClipboard &) = delete;
    explicit operator bool() const { return open_; }

private:
    bool open_ = false;
};

Bytes copy_of(HANDLE data) {
    Bytes result;
    if (data != nullptr) {
        if (const void *const memory = GlobalLock(data)) {
            const auto *const bytes = static_cast<const uint8_t *>(memory);
            result.assign(bytes, bytes + GlobalSize(data));
            GlobalUnlock(data);
        }
    }
    return result;
}

// The clipboard owns the memory afterwards.
bool put(UINT format, const void *data, size_t size) {
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (memory == nullptr) {
        return false;
    }
    if (void *const target = GlobalLock(memory)) {
        std::memcpy(target, data, size);
        GlobalUnlock(memory);
        if (SetClipboardData(format, memory) != nullptr) {
            return true;
        }
    }
    GlobalFree(memory);
    return false;
}

bool put_text(const Bytes &text) {
    const std::wstring wide = text_from_network(text);
    return put(CF_UNICODETEXT, wide.c_str(), (wide.size() + 1u) * sizeof(wchar_t));
}

// The program that has the clipboard open now, such as the one that pastes.
std::string asking_program() {
    const HWND window = GetOpenClipboardWindow();
    DWORD id = 0u;
    if (window == nullptr || GetWindowThreadProcessId(window, &id) == 0u) {
        return "a program without a window";
    }
    std::string name = "process " + std::to_string(id);
    if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id)) {
        char path[1024]{};
        DWORD size = sizeof(path);
        if (QueryFullProcessImageNameA(process, 0u, path, &size)) {
            const std::string full(path, size);
            name = full.substr(full.find_last_of('\\') + 1u);
        }
        CloseHandle(process);
    }
    char type[128]{};
    GetClassNameA(window, type, sizeof(type));
    return name + " (" + type + ")";
}

std::string kinds(uint32_t formats) {
    return formats == (kText | kImage) ? "text and an image" : formats == kText ? "text" : formats == kImage ? "an image" : "nothing to share";
}

const char *reason(const ClipboardPaste &paste) {
    switch (paste.refusal) {
    case GM_CLIPBOARD_REFUSED_CHANGED: return "it has changed on the other computer";
    case GM_CLIPBOARD_REFUSED_PERMISSION: return "the other computer does not share its clipboard";
    case GM_CLIPBOARD_REFUSED_TOO_BIG: return "it is too big";
    case GM_CLIPBOARD_REFUSED_UNAVAILABLE: return "the other computer could not read it";
    default: return "it took too long, or the connection ended";
    }
}

}

struct WindowsClipboard::Impl {
    Impl(const ClipboardKey &own, Log sink) : log(std::move(sink)), group(own) {
        std::promise<HWND> ready;
        auto created = ready.get_future();
        thread = std::thread([this, &ready] { run(ready); });
        try {
            window = created.get();
        } catch (...) {
            thread.join();
            throw;
        }
    }
    ~Impl() {
        PostMessageW(window, kQuit, 0u, 0);
        thread.join();
    }

    void run(std::promise<HWND> &ready) {
        WNDCLASSW type{};
        type.lpfnWndProc = on_message;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = kClass;
        RegisterClassW(&type); // Fails harmlessly the second time.
        const HWND created = CreateWindowExW(0u, kClass, L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, this);
        if (created == nullptr || !AddClipboardFormatListener(created)) {
            if (created != nullptr) {
                DestroyWindow(created);
            }
            ready.set_exception(std::make_exception_ptr(std::runtime_error("cannot watch the clipboard")));
            return;
        }
        self = created;
        sequence = GetClipboardSequenceNumber();
        ready.set_value(created);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0u, 0u) > 0) {
            DispatchMessageW(&message);
        }
    }

    static LRESULT CALLBACK on_message(HWND target, UINT message, WPARAM first, LPARAM second) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(target, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW *>(second)->lpCreateParams));
        }
        auto *const impl = reinterpret_cast<Impl *>(GetWindowLongPtrW(target, GWLP_USERDATA));
        return impl != nullptr && impl->handle(message, first, second) ? 0 : DefWindowProcW(target, message, first, second);
    }

    bool handle(UINT message, WPARAM first, LPARAM second) {
        switch (message) {
        case WM_CLIPBOARDUPDATE: changed(); return true;
        case kOffered: {
            const std::unique_ptr<Offered> offered(reinterpret_cast<Offered *>(second));
            promise(*offered);
            return true;
        }
        case kEnded: {
            const std::unique_ptr<std::shared_ptr<ClipboardExchange>> ended(reinterpret_cast<std::shared_ptr<ClipboardExchange> *>(second));
            withdraw(ended->get());
            return true;
        }
        case WM_RENDERFORMAT: render(static_cast<UINT>(first)); return true;
        case WM_DESTROYCLIPBOARD: // Something else is copied, here or by this class.
            promised = 0u;
            promiser.reset();
            image.clear();
            return true;
        case kQuit:
            withdraw(nullptr);
            RemoveClipboardFormatListener(self);
            DestroyWindow(self);
            return true;
        case WM_DESTROY: PostQuitMessage(0); return true;
        default: return false;
        }
    }

    bool connected(const std::shared_ptr<ClipboardExchange> &exchange) {
        const std::lock_guard lock(mutex);
        return std::find(exchanges.begin(), exchanges.end(), exchange) != exchanges.end();
    }

    // A local app may have copied something.
    void changed() {
        const DWORD now = GetClipboardSequenceNumber();
        uint64_t name = 0u;
        {
            const std::lock_guard lock(mutex);
            if (now == sequence) {
                return;
            }
            sequence = now;
            name = ++copy; // Also for this class's own writes, so that read() never reads those.
            if (GetClipboardOwner() == self || exchanges.empty()) {
                return; // Nobody gets to know what was copied while nobody was connected.
            }
            offered_copy = name;
        }
        const uint32_t found = shareable();
        log("copied here: " + kinds(found));
        group.copied(name, found);
        const std::lock_guard lock(mutex);
        for (const auto &exchange : exchanges) {
            exchange->copied_here();
        }
    }

    // Everything uncertain counts as private.
    uint32_t shareable() const {
        const OpenedClipboard opened(self);
        if (!opened || IsClipboardFormatAvailable(formats.excluded) || IsClipboardFormatAvailable(formats.ignored)) {
            return 0u;
        }
        for (const UINT flag : {formats.in_history, formats.in_cloud}) {
            if (IsClipboardFormatAvailable(flag)) {
                const Bytes value = copy_of(GetClipboardData(flag));
                DWORD allowed = 0u;
                std::memcpy(&allowed, value.data(), std::min(value.size(), sizeof(allowed)));
                if (allowed == 0u) {
                    return 0u;
                }
            }
        }
        // Browsers add a file to a copied picture. The picture is shared, but the file is not, nor its name.
        const bool files = IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(formats.virtual_files);
        return (!files && IsClipboardFormatAvailable(CF_UNICODETEXT) ? kText : 0u) |
               (IsClipboardFormatAvailable(formats.png) || IsClipboardFormatAvailable(CF_BITMAP) ? kImage : 0u);
    }

    void promise(const Offered &offer) {
        changed(); // A local copy that is not announced yet came later, and wins.
        const uint32_t offered = offer.formats;
        if (!connected(offer.from) || (offered != 0u && !offer.from->offers(offer.change))) {
            return;
        }
        if (offer.first && GetClipboardOwner() != self) {
            const std::lock_guard lock(mutex);
            if (offered_copy != copy) {
                return; // It was copied here, and nobody has been offered it.
            }
        }
        log("copied on the other computer: " + kinds(offered));
        const OpenedClipboard opened(self);
        if (!opened) {
            log("the other computer's copy was missed: another app is using the clipboard");
            return;
        }
        if (offered == 0u) {
            if (promised != 0u && GetClipboardOwner() == self) {
                EmptyClipboard();
            }
            return;
        }
        EmptyClipboard();
        // Only this computer's own clipboard: it is not sent on to the user's other devices, and
        // the history does not fetch every image just to keep it.
        const DWORD no = 0u;
        put(formats.in_cloud, &no, sizeof(no));
        if ((offered & kImage) != 0u) {
            put(formats.in_history, &no, sizeof(no));
            SetClipboardData(formats.png, nullptr);
            SetClipboardData(CF_DIB, nullptr);
        }
        if ((offered & kText) != 0u) {
            SetClipboardData(CF_UNICODETEXT, nullptr);
        }
        promised = offer.change;
        promiser = offer.from;
    }

    // An app pastes, and waits for this.
    void render(UINT format) {
        const auto connection = promiser;
        if (!connection || promised == 0u) {
            return;
        }
        try {
            if (format == CF_UNICODETEXT) {
                if (const auto pasted = fetch(*connection, GM_CLIPBOARD_TEXT)) {
                    put_text(pasted->contents);
                }
            } else if (format == formats.png || format == CF_DIB) {
                if (image.empty()) {
                    const auto pasted = fetch(*connection, GM_CLIPBOARD_PNG);
                    if (!pasted) {
                        return;
                    }
                    image = std::move(pasted->contents);
                }
                const Bytes data = format == CF_DIB ? dib_from_png(image) : Bytes{};
                const Bytes &wanted = format == CF_DIB ? data : image;
                put(format, wanted.data(), wanted.size());
            }
        } catch (const std::exception &error) {
            log(std::string("could not paste from the other computer: ") + error.what());
        }
    }

    std::shared_ptr<ClipboardPaste> fetch(ClipboardExchange &connection, uint32_t format) {
        const std::string program = asking_program();
        const auto pasted = connection.paste(promised, format, ClipboardExchange::Clock::now());
        connection.wait(pasted);
        if (!pasted->ok) {
            log(std::string("could not paste from the other computer: ") + reason(*pasted) + "; asked by " + program);
            return nullptr;
        }
        log("pasted from the other computer: " + std::to_string(pasted->contents.size()) + " bytes, asked by " + program);
        return pasted;
    }

    // Nothing can be fetched from there any longer. Text that is already here stays.
    void withdraw(const ClipboardExchange *connection) {
        if (promised == 0u || (connection != nullptr && connection != promiser.get()) || GetClipboardOwner() != self) {
            return;
        }
        const auto text = connection != nullptr ? connection->fetched_text(promised) : std::nullopt;
        const OpenedClipboard opened(self);
        if (opened && GetClipboardOwner() == self) {
            EmptyClipboard();
            if (text) {
                put_text(*text);
            }
        }
        promised = 0u;
        promiser.reset();
    }

    const Log log;
    ClipboardGroup group;
    const Formats formats;
    HWND window = nullptr; // For the other threads.
    std::mutex reading;    // Taken before the other one.
    std::mutex mutex;      // Guards the next four.
    std::vector<std::shared_ptr<ClipboardExchange>> exchanges;
    uint64_t copy = 0u;
    uint64_t offered_copy = 0u; // The last one that the group was told about.
    DWORD sequence = 0u;
    // Only for the window's thread.
    HWND self = nullptr;
    uint32_t promised = 0u;
    std::shared_ptr<ClipboardExchange> promiser; // Whose copy that is.
    Bytes image; // Fetched once for the two formats.
    std::thread thread;
};

WindowsClipboard::WindowsClipboard(const std::atomic<bool> &enabled, const ClipboardKey &own, Log log)
    : enabled_(enabled), impl_(std::make_unique<Impl>(own, std::move(log))) {}

WindowsClipboard::~WindowsClipboard() = default;

ClipboardGroup &WindowsClipboard::group() { return impl_->group; }

void WindowsClipboard::begin(std::shared_ptr<ClipboardExchange> exchange) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->exchanges.empty()) {
        // What was copied before this moment is not shared, even if Windows has yet to tell about it.
        if (const DWORD now = GetClipboardSequenceNumber(); now != impl_->sequence) {
            impl_->sequence = now;
            ++impl_->copy;
        }
        if (impl_->offered_copy != impl_->copy) {
            impl_->group.forget_own();
        }
    }
    impl_->exchanges.push_back(std::move(exchange));
}

void WindowsClipboard::end(const std::shared_ptr<ClipboardExchange> &exchange) {
    {
        const std::lock_guard lock(impl_->mutex);
        if (std::erase(impl_->exchanges, exchange) == 0u) {
            return;
        }
    }
    auto owned = std::make_unique<std::shared_ptr<ClipboardExchange>>(exchange);
    if (PostMessageW(impl_->window, kEnded, 0u, reinterpret_cast<LPARAM>(owned.get()))) {
        (void)owned.release();
    }
}

uint32_t WindowsClipboard::read(uint64_t copy, uint32_t format, std::vector<uint8_t> &contents) {
    if (!enabled_) {
        return GM_CLIPBOARD_REFUSED_PERMISSION;
    }
    const auto is_current = [&] {
        const std::lock_guard lock(impl_->mutex);
        return copy == impl_->copy && GetClipboardSequenceNumber() == impl_->sequence;
    };
    try {
        Bytes png;
        HBITMAP bitmap = nullptr;
        {
            // Opened without a window, the clipboard would not keep two of our own threads apart.
            const std::lock_guard one_reader(impl_->reading);
            const OpenedClipboard opened(nullptr);
            if (!opened) {
                return GM_CLIPBOARD_REFUSED_UNAVAILABLE;
            }
            if (!is_current()) {
                return GM_CLIPBOARD_REFUSED_CHANGED;
            }
            if (format == GM_CLIPBOARD_TEXT) {
                const Bytes data = copy_of(GetClipboardData(CF_UNICODETEXT));
                std::wstring text(data.size() / sizeof(wchar_t), L'\0');
                std::memcpy(text.data(), data.data(), text.size() * sizeof(wchar_t));
                text.resize(std::min(text.size(), text.find(L'\0')));
                contents = text_to_network(text);
            } else {
                png = copy_of(GetClipboardData(impl_->formats.png));
                uint32_t width = 0u, height = 0u;
                if (gm_clipboard_png_size(gm_bytes{png.data(), png.size()}, &width, &height) != GM_OK) {
                    png.clear();
                    if (const HANDLE shared = GetClipboardData(CF_BITMAP)) {
                        bitmap = static_cast<HBITMAP>(CopyImage(shared, IMAGE_BITMAP, 0, 0, 0u));
                    }
                }
            }
            // An app that supplies its data only now has changed the number, not the copy.
            const std::lock_guard lock(impl_->mutex);
            impl_->sequence = GetClipboardSequenceNumber();
        }
        if (format == GM_CLIPBOARD_TEXT) {
            impl_->log("the other computer reads the text copied here: " + std::to_string(contents.size()) + " bytes");
            return 0u;
        }
        // Converting takes long, so other apps get the clipboard back first.
        if (bitmap != nullptr) {
            struct Delete {
                HBITMAP bitmap;
                ~Delete() { DeleteObject(bitmap); }
            } remove{bitmap};
            png = png_from_bitmap(bitmap);
        }
        if (png.empty()) {
            return GM_CLIPBOARD_REFUSED_UNAVAILABLE;
        }
        contents = std::move(png);
        impl_->log("the other computer reads the image copied here: " + std::to_string(contents.size()) + " bytes");
        return 0u;
    } catch (const std::exception &error) {
        impl_->log(std::string("could not read the clipboard: ") + error.what());
        return GM_CLIPBOARD_REFUSED_UNAVAILABLE;
    }
}

void WindowsClipboard::offered(const ClipboardExchange &from, uint32_t change, uint32_t formats, bool first) {
    auto offered = std::make_unique<Offered>(Offered{nullptr, change, formats, first});
    {
        const std::lock_guard lock(impl_->mutex);
        for (const auto &exchange : impl_->exchanges) {
            if (exchange.get() == &from) {
                offered->from = exchange;
            }
        }
    }
    if (offered->from && PostMessageW(impl_->window, kOffered, 0u, reinterpret_cast<LPARAM>(offered.get()))) {
        (void)offered.release();
    }
}

}
