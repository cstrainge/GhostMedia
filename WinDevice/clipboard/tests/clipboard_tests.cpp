#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "clipboard_contents.h"
#include "windows_clipboard.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace ghostmedia::win;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::cout << "FAIL: " << what << std::endl;
        ++failures;
    }
}

bool eventually(const std::function<bool()> &condition) {
    for (int attempt = 0; attempt < 300; ++attempt) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

UINT named(const wchar_t *name) { return RegisterClipboardFormatW(name); }

bool open_clipboard(HWND window) {
    return eventually([&] { return OpenClipboard(window) != FALSE; });
}

HGLOBAL memory_with(const void *data, size_t size) {
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    std::memcpy(GlobalLock(memory), data, size);
    GlobalUnlock(memory);
    return memory;
}

// Copies like an app that then closes.
void app_copies(const std::map<UINT, Bytes> &contents, HBITMAP bitmap = nullptr) {
    const HWND window = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!open_clipboard(window)) {
        check(false, "an app can copy");
        return;
    }
    EmptyClipboard();
    for (const auto &[format, data] : contents) {
        SetClipboardData(format, memory_with(data.data(), data.size()));
    }
    if (bitmap != nullptr) {
        SetClipboardData(CF_BITMAP, bitmap);
    }
    CloseClipboard();
    DestroyWindow(window);
}

Bytes wide(const std::wstring &text) {
    Bytes result((text.size() + 1u) * sizeof(wchar_t));
    std::memcpy(result.data(), text.c_str(), result.size());
    return result;
}

Bytes app_pastes(UINT format) {
    Bytes result;
    if (open_clipboard(nullptr)) {
        if (const HANDLE data = GetClipboardData(format)) {
            const auto *const bytes = static_cast<const uint8_t *>(GlobalLock(data));
            result.assign(bytes, bytes + GlobalSize(data));
            GlobalUnlock(data);
        }
        CloseClipboard();
    }
    return result;
}

std::wstring app_pastes_text() {
    const Bytes data = app_pastes(CF_UNICODETEXT);
    return data.empty() ? L"(nothing)" : reinterpret_cast<const wchar_t *>(data.data());
}

HBITMAP picture(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
    void *pixels = nullptr;
    const HBITMAP result = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0u);
    for (int index = 0; index < width * height; ++index) {
        static_cast<uint32_t *>(pixels)[index] = static_cast<uint32_t>(index % width * 7 + (index / width * 3 << 8) + (index % 200 << 16));
    }
    return result;
}

// The other computer: a clipboard that is only a variable.
class Other final : public ClipboardHost {
public:
    explicit Other(uint8_t number) : key{number}, group(key) {}
    const ClipboardKey key;
    ClipboardGroup group;
    uint32_t read(uint64_t, uint32_t format, Bytes &data) override {
        const std::lock_guard lock(mutex);
        data = has[format];
        ++reads;
        return 0u;
    }
    void offered(const ClipboardExchange &, uint32_t number, uint32_t kinds, bool) override {
        formats = kinds;
        change = number;
    }
    std::mutex mutex;
    std::map<uint32_t, Bytes> has;
    std::atomic<uint32_t> reads{0u};
    std::atomic<uint32_t> change{0u};
    std::atomic<uint32_t> formats{0u};
};

const ClipboardKey kOurKey{5u};

// Both computers, connected without a network.
class Pair {
public:
    Pair() : clipboard(enabled, kOurKey, [this](const std::string &line) {
        const std::lock_guard lock(other.mutex);
        if (line.find("could not") != std::string::npos || line.find("missed") != std::string::npos) {
            std::cout << "log: " << line << std::endl;
            ++logged;
        }
        leaked = leaked || line.find("secret") != std::string::npos;
    }) { connect(); }
    ~Pair() { disconnect(); }

    void connect() {
        ours = std::make_shared<ClipboardExchange>(clipboard, clipboard.group(), other.key);
        theirs = std::make_shared<ClipboardExchange>(other, other.group, kOurKey);
        other.change = 0u;
        stop = false;
        clipboard.begin(ours);
        carrier = std::thread([this] {
            try {
                while (!stop) {
                    const bool busy = carry(*ours, *theirs) | carry(*theirs, *ours);
                    if (!busy) {
                        std::this_thread::sleep_for(1ms);
                    }
                }
            } catch (const std::exception &error) {
                std::cout << "FAIL: the rules were broken: " << error.what() << std::endl;
                broken = true;
            }
        });
    }
    void disconnect() {
        if (carrier.joinable()) {
            stop = true;
            carrier.join();
            ours->end();
            theirs->end();
            clipboard.end(ours);
        }
    }
    static bool carry(ClipboardExchange &from, ClipboardExchange &to) {
        from.work();
        const Bytes wire = from.next(ClipboardExchange::Clock::now());
        if (wire.empty()) {
            return false;
        }
        gm_clipboard_header header{};
        header.struct_size = sizeof(header);
        if (gm_clipboard_decode_header(gm_bytes{wire.data(), GM_CLIPBOARD_HEADER_BYTES}, &header) != GM_OK) {
            throw std::runtime_error("a message cannot be read");
        }
        to.received(header, Bytes(wire.begin() + GM_CLIPBOARD_HEADER_BYTES, wire.end()), ClipboardExchange::Clock::now());
        return true;
    }

    void other_copies(std::map<uint32_t, Bytes> contents) {
        uint32_t kinds = 0u;
        {
            const std::lock_guard lock(other.mutex);
            for (const auto &[format, data] : contents) {
                kinds |= 1u << format;
            }
            other.has = std::move(contents);
        }
        other.group.copied(++copies, kinds);
        theirs->copied_here();
    }
    Bytes other_pastes(uint32_t format) {
        const auto pasted = theirs->paste(other.change, format, ClipboardExchange::Clock::now());
        theirs->wait(pasted);
        return pasted->ok ? pasted->contents : Bytes{};
    }
    // Copies here and waits until the other computer knows.
    bool announced(const std::map<UINT, Bytes> &contents, uint32_t kinds, HBITMAP bitmap = nullptr) {
        const uint32_t before = other.change;
        app_copies(contents, bitmap);
        return eventually([&] { return other.change > before; }) && other.formats == kinds;
    }

    std::atomic<bool> enabled{true};
    std::atomic<uint32_t> logged{0u};
    std::atomic<bool> broken{false};
    std::atomic<bool> leaked{false};
    Other other{9u};
    WindowsClipboard clipboard;
    std::shared_ptr<ClipboardExchange> ours, theirs;
    std::atomic<bool> stop{false};
    std::thread carrier;
    uint64_t copies = 0u;
};

Bytes utf8(const char *text) { return Bytes(text, text + std::strlen(text)); }
bool here(UINT format) { return IsClipboardFormatAvailable(format) != FALSE; }

constexpr uint32_t kText = 1u << GM_CLIPBOARD_TEXT;
constexpr uint32_t kImage = 1u << GM_CLIPBOARD_PNG;

void test_text() {
    check(text_to_network(L"a\r\nb\rc\nd\r") == utf8("a\nb\nc\nd\n"), "line ends go out as LF");
    check(text_from_network(utf8("a\nb\n")) == L"a\r\nb\r\n", "and come in as CRLF");
    Pair pair;
    check(pair.announced({{CF_UNICODETEXT, wide(L"one\r\ntwo \u00e9 \U0001F47B")}}, kText), "a copy is announced");
    check(pair.other_pastes(GM_CLIPBOARD_TEXT) == utf8("one\ntwo \xc3\xa9 \xf0\x9f\x91\xbb"), "text goes out");
    const std::wstring large(300'000u, L'x');
    check(pair.announced({{CF_UNICODETEXT, wide(large)}}, kText) && pair.other_pastes(GM_CLIPBOARD_TEXT).size() == large.size(), "long text goes out");

    pair.other_copies({{GM_CLIPBOARD_TEXT, utf8("hello\nMac")}});
    check(eventually([] { return here(named(L"CanUploadToCloudClipboard")); }), "their copy arrives");
    check(app_pastes_text() == L"hello\r\nMac", "text comes in");
    check(!here(named(L"CanIncludeInClipboardHistory")), "text may be kept in the history");
    const uint32_t known = pair.other.change;
    std::this_thread::sleep_for(200ms);
    check(pair.other.change == known, "their own copy is not announced back");

    pair.other_copies({{GM_CLIPBOARD_TEXT, Bytes(200'000u, 'y')}});
    std::this_thread::sleep_for(200ms);
    check(app_pastes_text().size() == 200'000u, "long text comes in when it is pasted");
    check(pair.announced({{CF_UNICODETEXT, wide(L"mine")}}, kText) && app_pastes_text() == L"mine", "a new copy here replaces theirs");
    check(!pair.broken && pair.logged == 0u, "without trouble");
}

void test_private() {
    Pair pair;
    const DWORD no = 0u;
    const Bytes zero(reinterpret_cast<const uint8_t *>(&no), reinterpret_cast<const uint8_t *>(&no) + sizeof(no));
    for (const wchar_t *const name : {L"ExcludeClipboardContentFromMonitorProcessing", L"Clipboard Viewer Ignore",
                                      L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}) {
        check(pair.announced({{CF_UNICODETEXT, wide(L"secret")}, {named(name), zero}}, 0u), "a private copy is announced as empty");
        check(pair.other_pastes(GM_CLIPBOARD_TEXT).empty(), "and cannot be fetched");
    }
    check(!pair.leaked, "the log never has contents");
    check(pair.announced({{CF_UNICODETEXT, wide(L"C:\\file")}, {CF_HDROP, Bytes(64u)}}, 0u), "copied files are not shared");
    check(!pair.broken, "without trouble");
}

void test_images() {
    Pair pair;
    const HBITMAP small_picture = picture(301, 200);
    const Bytes png = png_from_bitmap(small_picture);
    check(pair.announced({}, kImage, small_picture), "a picture is announced");
    check(pair.other_pastes(GM_CLIPBOARD_PNG) == png, "a picture goes out as PNG");
    check(pair.announced({{named(L"PNG"), png}}, kImage) && pair.other_pastes(GM_CLIPBOARD_PNG) == png, "a PNG goes out unchanged");

    for (const UINT file : {static_cast<UINT>(CF_HDROP), named(L"FileGroupDescriptorW")}) {
        check(pair.announced({{CF_UNICODETEXT, wide(L"C:\\picture.png")}, {file, Bytes(64u)}}, kImage, picture(301, 200)),
              "a picture that comes with a file is announced without the name");
        check(pair.other_pastes(GM_CLIPBOARD_PNG) == png, "and goes out");
        check(pair.other_pastes(GM_CLIPBOARD_TEXT).empty(), "but the name does not");
    }

    const uint32_t before = pair.other.reads;
    pair.other_copies({{GM_CLIPBOARD_PNG, png}});
    check(eventually([] { return here(CF_DIB) && here(named(L"PNG")); }), "their picture arrives");
    check(here(named(L"CanIncludeInClipboardHistory")), "the history is told to leave it");
    std::this_thread::sleep_for(200ms);
    check(pair.other.reads == before, "nothing is fetched before it is pasted");
    const Bytes dib = app_pastes(CF_DIB);
    check(dib == dib_from_png(png) && dib.size() == sizeof(BITMAPINFOHEADER) + 301u * 200u * 4u, "as a bitmap");
    // Top left and one below: the bottom row is first.
    const uint32_t first = dib.size() < 200'000u ? 0u : *reinterpret_cast<const uint32_t *>(dib.data() + sizeof(BITMAPINFOHEADER) + 301u * 199u * 4u + 4u);
    check((first & 0xffffffu) == (7u | 1u << 16u), "with the right pixels");
    check(app_pastes(named(L"PNG")) == png && pair.other.reads == before + 1u, "and as PNG, fetched once");

    const HBITMAP screen = picture(3840, 2160);
    const auto began = std::chrono::steady_clock::now();
    const Bytes large = png_from_bitmap(screen);
    const auto encoded = std::chrono::steady_clock::now();
    const Bytes back = dib_from_png(large);
    std::cout << "a 4K picture: " << large.size() / 1024u << " KB, " << (encoded - began) / 1ms << " ms to PNG and "
              << (std::chrono::steady_clock::now() - encoded) / 1ms << " ms back" << std::endl;
    check(!back.empty(), "a 4K picture");
    DeleteObject(screen);
    bool refused = false;
    try {
        (void)dib_from_png(Bytes(png.begin(), png.begin() + 60));
    } catch (const std::exception &) {
        refused = true;
    }
    check(refused, "a damaged PNG is refused");
    check(!pair.broken && pair.logged == 0u, "without trouble");
}

void test_connection_ends() {
    Pair pair;
    pair.other_copies({{GM_CLIPBOARD_TEXT, utf8("stays")}});
    check(eventually([&] { return pair.ours->fetched_text(1u).has_value() && here(CF_UNICODETEXT); }), "small text is fetched at once");
    pair.disconnect();
    check(eventually([] { return !here(named(L"CanUploadToCloudClipboard")); }) && app_pastes_text() == L"stays", "it stays after the connection");
    pair.connect();
    pair.other_copies({{GM_CLIPBOARD_PNG, png_from_bitmap(picture(9, 9))}});
    check(eventually([] { return here(CF_DIB); }), "a picture is promised");
    pair.disconnect();
    check(eventually([] { return CountClipboardFormats() == 0; }), "a promise that cannot be kept is withdrawn");
    app_copies({{CF_UNICODETEXT, wide(L"local")}});
    pair.connect();
    std::this_thread::sleep_for(200ms);
    check(pair.other.change == 0u, "what was copied before is not announced");
    check(app_pastes_text() == L"local", "and is left alone");
    // Windows may tell about a copy only after the connection has begun.
    int announced = 0;
    for (int round = 0; round < 40; ++round) {
        pair.disconnect();
        app_copies({{CF_UNICODETEXT, wide(L"just before")}});
        pair.connect();
        std::this_thread::sleep_for(15ms);
        announced += pair.other.change != 0u ? 1 : 0;
    }
    std::cout << "copied just before a connection: announced " << announced << " of 40 times" << std::endl;
    check(announced == 0, "not even just before");
    check(!pair.broken, "without trouble");
}

// Two other computers share this one's clipboard.
void test_three() {
    Pair pair;
    Other third{2u};
    const auto ours = std::make_shared<ClipboardExchange>(pair.clipboard, pair.clipboard.group(), third.key);
    const auto theirs = std::make_shared<ClipboardExchange>(third, third.group, kOurKey);
    pair.clipboard.begin(ours);
    std::atomic<bool> stop{false};
    std::thread carrier([&] {
        while (!stop) {
            if (!(Pair::carry(*ours, *theirs) | Pair::carry(*theirs, *ours))) {
                std::this_thread::sleep_for(1ms);
            }
        }
    });
    check(pair.announced({{CF_UNICODETEXT, wide(L"for both")}}, kText) && eventually([&] { return third.change == 1u; }), "both get to know a copy");
    const auto pasted = theirs->paste(third.change, GM_CLIPBOARD_TEXT, ClipboardExchange::Clock::now());
    theirs->wait(pasted);
    check(pasted->contents == utf8("for both") && pair.other_pastes(GM_CLIPBOARD_TEXT) == utf8("for both"), "and can paste it");
    third.has[GM_CLIPBOARD_TEXT] = Bytes(100'000u, 't');
    third.group.copied(1u, kText);
    theirs->copied_here();
    check(eventually([] { return here(named(L"CanUploadToCloudClipboard")); }), "a copy of the third arrives");
    pair.disconnect();
    std::this_thread::sleep_for(100ms);
    check(app_pastes_text().size() == 100'000u, "it stays when the other one leaves");
    pair.connect();
    std::this_thread::sleep_for(100ms);
    check(pair.other.change == 0u && app_pastes_text().size() == 100'000u, "it is not passed on, and stays when that one returns");
    pair.other_copies({{GM_CLIPBOARD_TEXT, utf8("newer")}});
    check(eventually([] { return app_pastes_text() == L"newer"; }), "the newest counts");
    stop = true;
    carrier.join();
    ours->end();
    theirs->end();
    pair.clipboard.end(ours);
    std::this_thread::sleep_for(100ms);
    check(app_pastes_text() == L"newer", "also when the third leaves");
    check(!pair.broken && pair.logged == 0u, "without trouble");
}

// Both sides copy and paste in quick turns. Nothing may hang, or mix up two copies.
void test_turns() {
    Pair pair;
    for (int turn = 0; turn < 60; ++turn) {
        const std::wstring text = L"turn " + std::to_wstring(turn);
        const Bytes same = text_to_network(text);
        if (turn % 3 == 0) {
            check(pair.announced({{CF_UNICODETEXT, wide(text)}}, kText) && pair.other_pastes(GM_CLIPBOARD_TEXT) == same, "out");
        } else {
            pair.other_copies({{GM_CLIPBOARD_TEXT, same}});
            check(eventually([&] { return app_pastes_text() == text; }), "in");
        }
    }
    check(!pair.broken, "without trouble");
}

std::wstring station_name() {
    wchar_t name[128]{};
    DWORD size = 0u;
    GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, name, sizeof(name), &size);
    return name;
}

int run_apart() {
    const HWINSTA original = GetProcessWindowStation();
    const HWINSTA station = CreateWindowStationW(nullptr, 0u, GENERIC_ALL, nullptr);
    if (station == nullptr || !SetProcessWindowStation(station)) {
        std::cout << "FAIL: no window station: " << GetLastError() << std::endl;
        return 1;
    }
    std::wstring place = station_name() + L"\\GhostMediaTest";
    const HDESK desktop = CreateDesktopW(L"GhostMediaTest", nullptr, nullptr, 0u, GENERIC_ALL, nullptr);
    SetProcessWindowStation(original);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(path) + L"\" apart";
    STARTUPINFOW start{};
    start.cb = sizeof(start);
    start.lpDesktop = place.data();
    PROCESS_INFORMATION process{};
    if (desktop == nullptr || !CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0u, nullptr, nullptr, &start, &process)) {
        std::cout << "FAIL: cannot start apart: " << GetLastError() << std::endl;
        return 1;
    }
    DWORD result = 1u;
    if (WaitForSingleObject(process.hProcess, 50'000u) != WAIT_OBJECT_0) {
        std::cout << "FAIL: the tests hang" << std::endl;
        TerminateProcess(process.hProcess, 1u);
    } else {
        GetExitCodeProcess(process.hProcess, &result);
    }
    return static_cast<int>(result);
}

}

int main(int count, char **) {
    if (count == 1) {
        return run_apart();
    }
    if (_wcsicmp(station_name().c_str(), L"WinSta0") == 0) {
        std::cout << "FAIL: this would use the user's clipboard" << std::endl;
        return 1;
    }
    test_text();
    test_private();
    test_images();
    test_connection_ends();
    test_three();
    test_turns();
    std::cout << (failures == 0 ? "all clipboard tests passed" : "clipboard tests failed") << std::endl;
    return failures == 0 ? 0 : 1;
}
