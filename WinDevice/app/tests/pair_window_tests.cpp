// Uses the pairing window as a user would, without showing it. With a file name it saves a picture.

#include "pair_window.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
using namespace ghostmedia::win;

int failures = 0;

void check(bool good, const char *what) {
    if (!good) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

std::wstring text_of(HWND window, int control) {
    wchar_t text[512]{};
    GetDlgItemTextW(window, control, text, 512);
    return text;
}

// Replaces what is in the box, as pasting does.
void enter(HWND window, const std::wstring &text) {
    SendDlgItemMessageW(window, kPairOtherId, EM_SETSEL, 0u, -1);
    SendDlgItemMessageW(window, kPairOtherId, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
}

bool can_accept(HWND window) { return IsWindowEnabled(GetDlgItem(window, kPairAccept)) != FALSE; }
void press(HWND window, int control) { SendMessageW(window, WM_COMMAND, static_cast<WPARAM>(control), 0); }

bool save_picture(HWND window, const char *path) {
    SetWindowPos(window, nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0u, 0u, PM_REMOVE)) {
        DispatchMessageW(&message);
    }
    RECT area{};
    GetWindowRect(window, &area);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), area.right - area.left, area.bottom - area.top, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *pixels = nullptr;
    const HDC memory = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0u);
    const HGDIOBJ before = SelectObject(memory, bitmap);
    const bool drawn = PrintWindow(window, memory, 0u) != FALSE;
    GdiFlush();
    const DWORD size = static_cast<DWORD>(info.bmiHeader.biWidth * info.bmiHeader.biHeight * 4);
    BITMAPFILEHEADER head{0x4d42, static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) + size, 0, 0,
                          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(&head), sizeof(head));
    file.write(reinterpret_cast<const char *>(&info.bmiHeader), sizeof(info.bmiHeader));
    file.write(static_cast<const char *>(pixels), size);
    SelectObject(memory, before);
    DeleteObject(bitmap);
    DeleteDC(memory);
    return drawn && file.good();
}

}

int main(int count, char **arguments) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto folder = std::filesystem::temp_directory_path() / ("ghostmedia-pair-window-" + std::to_string(GetCurrentProcessId()));
    {
        const PairingStore store(folder / "own");
        const PairingStore other(folder / "other");
        const std::string own_id = encode_peer_id(identity_digest(store.load_or_create_identity().get()));
        const SpkiDigest other_digest = identity_digest(other.load_or_create_identity().get());
        const std::string other_id = encode_peer_id(other_digest);
        const std::wstring wide_other(other_id.begin(), other_id.end());

        HWND window = open_pair_window(GetModuleHandleW(nullptr), store, SW_HIDE);
        check(window != nullptr, "the window opens");
        const std::wstring shown = text_of(window, kPairOwnId);
        std::string plain;
        for (const wchar_t letter : shown) {
            plain += static_cast<char>(letter);
        }
        const auto shown_id = decode_peer_id(plain);
        check(shown_id && encode_peer_id(*shown_id) == own_id, "it shows this PC's ID");
        check(!can_accept(window), "nothing to pair at first");

        enter(window, wide_other.substr(0u, 51u));
        check(!can_accept(window) && !text_of(window, kPairHint).empty(), "an incomplete ID is explained");
        press(window, kPairAccept);
        check(!store.server(), "Enter does nothing with an incomplete ID");
        enter(window, shown);
        check(!can_accept(window), "this PC cannot pair with itself");

        enter(window, L"  " + wide_other.substr(0u, 20u) + L"\r\n" + wide_other.substr(20u) + L"\r\n");
        check(can_accept(window) && !store.server(), "a complete ID waits for the user");
        if (count > 1) {
            check(save_picture(window, arguments[1]), "the picture is saved");
        }
        press(window, kPairAccept);
        check(store.server() && store.server()->digest == other_digest && store.may_connect(other_digest), "Pair saves the pairing");
        check(text_of(window, kPairOtherId).empty() && !can_accept(window), "the box is empty again");
        enter(window, wide_other);
        check(!can_accept(window), "the paired computer is not paired twice");

        press(window, kPairForget);
        check(!store.server(), "Forget removes the pairing");
        check(can_accept(window), "one click pairs it again");
        press(window, IDCANCEL);
        check(!IsWindow(window), "Escape closes the window");
        window = open_pair_window(GetModuleHandleW(nullptr), store, SW_HIDE);
        check(window != nullptr, "it opens a second time");
        close_pair_window();
    }
    std::filesystem::remove_all(folder);
    std::puts(failures == 0 ? "all pairing window tests passed" : "pairing window tests failed");
    return failures == 0 ? 0 : 1;
}
